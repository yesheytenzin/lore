/*
 * dwarf_info.c — deterministic minimal DWARF v4 .debug_info/.debug_abbrev/
 * .debug_str and .eh_frame CIE/FDE builder for direct/ARM64 outputs.
 */
#include "dwarf_info.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Growable byte buffer and LEB128 helpers                                */
/* ---------------------------------------------------------------------- */

typedef struct Buf {
    uint8_t *data;
    size_t len;
    size_t cap;
    int oom;
} Buf;

static void buf_free(Buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0u;
    b->cap = 0u;
    b->oom = 0;
}

static int buf_reserve(Buf *b, size_t extra)
{
    if (b->oom) {
        return -1;
    }
    if (extra > SIZE_MAX - b->len) {
        b->oom = 1;
        return -1;
    }
    if (extra <= b->cap - b->len) {
        return 0;
    }
    size_t want = b->cap == 0u ? 256u : b->cap;
    while (want < b->len + extra) {
        if (want > SIZE_MAX / 2u) {
            b->oom = 1;
            return -1;
        }
        want *= 2u;
    }
    uint8_t *grown = (uint8_t *)realloc(b->data, want);
    if (grown == NULL) {
        b->oom = 1;
        return -1;
    }
    b->data = grown;
    b->cap = want;
    return 0;
}

static int buf_put(Buf *b, const void *src, size_t n)
{
    if (n == 0u) {
        return 0;
    }
    if (buf_reserve(b, n) != 0) {
        return -1;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int buf_u8(Buf *b, uint8_t v)
{
    return buf_put(b, &v, 1u);
}

static int buf_u16(Buf *b, uint16_t v)
{
    uint8_t t[2];
    t[0] = (uint8_t)(v & 0xffu);
    t[1] = (uint8_t)((v >> 8) & 0xffu);
    return buf_put(b, t, 2u);
}

static int buf_u32(Buf *b, uint32_t v)
{
    uint8_t t[4];
    t[0] = (uint8_t)(v & 0xffu);
    t[1] = (uint8_t)((v >> 8) & 0xffu);
    t[2] = (uint8_t)((v >> 16) & 0xffu);
    t[3] = (uint8_t)((v >> 24) & 0xffu);
    return buf_put(b, t, 4u);
}

static int buf_u64(Buf *b, uint64_t v)
{
    uint8_t t[8];
    for (size_t i = 0u; i < 8u; i++) {
        t[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    }
    return buf_put(b, t, 8u);
}

static int buf_uleb(Buf *b, uint64_t v)
{
    do {
        uint8_t byte = (uint8_t)(v & 0x7fu);
        v >>= 7;
        if (v != 0u) {
            byte |= 0x80u;
        }
        if (buf_u8(b, byte) != 0) {
            return -1;
        }
    } while (v != 0u);
    return 0;
}

static int buf_sleb(Buf *b, int64_t v)
{
    int more = 1;
    while (more) {
        uint8_t byte = (uint8_t)((uint64_t)v & 0x7fu);
        v >>= 7;
        int sign = (byte & 0x40u) != 0u;
        if ((v == 0 && !sign) || (v == -1 && sign)) {
            more = 0;
        } else {
            byte |= 0x80u;
        }
        if (buf_u8(b, byte) != 0) {
            return -1;
        }
    }
    return 0;
}

static void buf_patch32(Buf *b, size_t off, uint32_t v)
{
    if (b->oom || off > b->len || b->len - off < 4u) {
        b->oom = 1;
        return;
    }
    b->data[off + 0u] = (uint8_t)(v & 0xffu);
    b->data[off + 1u] = (uint8_t)((v >> 8) & 0xffu);
    b->data[off + 2u] = (uint8_t)((v >> 16) & 0xffu);
    b->data[off + 3u] = (uint8_t)((v >> 24) & 0xffu);
}

/* ---------------------------------------------------------------------- */
/* Deterministic sorted/deduplicated .debug_str table                     */
/* ---------------------------------------------------------------------- */

typedef struct StrTable {
    char **items;
    size_t n;
    size_t cap;
    size_t *offs; /* parallel offsets in serialized table */
} StrTable;

static void strtable_free(StrTable *st)
{
    for (size_t i = 0u; i < st->n; i++) {
        free(st->items[i]);
    }
    free(st->items);
    free(st->offs);
    st->items = NULL;
    st->offs = NULL;
    st->n = 0u;
    st->cap = 0u;
}

static char *dup_cstr(const char *s)
{
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1u);
    if (p != NULL) {
        memcpy(p, s, n + 1u);
    }
    return p;
}

static int strtable_add(StrTable *st, const char *s)
{
    if (s == NULL || s[0] == '\0') {
        return 0; /* empty string is encoded at offset 0 */
    }
    for (size_t i = 0u; i < st->n; i++) {
        if (strcmp(st->items[i], s) == 0) {
            return 0;
        }
    }
    if (st->n == st->cap) {
        size_t nc = st->cap == 0u ? 16u : st->cap * 2u;
        char **grown = (char **)realloc(st->items, nc * sizeof(char *));
        if (grown == NULL) {
            return -1;
        }
        st->items = grown;
        st->cap = nc;
    }
    char *copy = dup_cstr(s);
    if (copy == NULL) {
        return -1;
    }
    st->items[st->n++] = copy;
    return 0;
}

static int cstr_cmp(const void *a, const void *b)
{
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

static int strtable_finalize(StrTable *st, Buf *out)
{
    if (buf_u8(out, 0u) != 0) { /* empty string at offset 0 */
        return -1;
    }
    if (st->n > 1u) {
        qsort(st->items, st->n, sizeof(char *), cstr_cmp);
    }
    st->offs = (size_t *)calloc(st->n == 0u ? 1u : st->n,
                                sizeof(size_t));
    if (st->offs == NULL) {
        return -1;
    }
    for (size_t i = 0u; i < st->n; i++) {
        if (out->len > UINT32_MAX) {
            return -1;
        }
        st->offs[i] = out->len;
        size_t n = strlen(st->items[i]) + 1u;
        if (buf_put(out, st->items[i], n) != 0) {
            return -1;
        }
    }
    return out->oom ? -1 : 0;
}

static int strtable_offset(const StrTable *st, const char *s, uint32_t *out)
{
    if (s == NULL || s[0] == '\0') {
        *out = 0u;
        return 0;
    }
    for (size_t i = 0u; i < st->n; i++) {
        if (strcmp(st->items[i], s) == 0) {
            if (st->offs[i] > UINT32_MAX) {
                return -1;
            }
            *out = (uint32_t)st->offs[i];
            return 0;
        }
    }
    return -1;
}

/* ---------------------------------------------------------------------- */
/* Abbreviation table                                                     */
/* ---------------------------------------------------------------------- */

/* DWARF tags/attributes/forms used below. */
#define DW_TAG_COMPILE_UNIT 0x11u
#define DW_TAG_SUBPROGRAM 0x2eu
#define DW_AT_NAME 0x03u
#define DW_AT_STMT_LIST 0x10u
#define DW_AT_LOW_PC 0x11u
#define DW_AT_HIGH_PC 0x12u
#define DW_AT_LANGUAGE 0x13u
#define DW_AT_COMP_DIR 0x1bu
#define DW_AT_PRODUCER 0x25u
#define DW_AT_DECL_FILE 0x3au
#define DW_AT_DECL_LINE 0x3bu
#define DW_AT_FRAME_BASE 0x40u

#define DW_FORM_ADDR 0x01u
#define DW_FORM_DATA8 0x07u
#define DW_FORM_DATA1 0x0bu
#define DW_FORM_STRP 0x0eu
#define DW_FORM_UDATA 0x0fu
#define DW_FORM_SEC_OFFSET 0x17u
#define DW_FORM_EXPRLOC 0x18u

static int add_abbrev_attr(Buf *b, uint32_t at, uint32_t form)
{
    if (buf_uleb(b, at) != 0) {
        return -1;
    }
    return buf_uleb(b, form);
}

static int build_abbrev(Buf *out)
{
    /* Abbrev 1: DW_TAG_compile_unit with children. */
    if (buf_uleb(out, 1u) != 0) return -1;
    if (buf_uleb(out, DW_TAG_COMPILE_UNIT) != 0) return -1;
    if (buf_u8(out, 1u) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_PRODUCER, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_LANGUAGE, DW_FORM_DATA1) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_COMP_DIR, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_LOW_PC, DW_FORM_ADDR) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_HIGH_PC, DW_FORM_DATA8) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_STMT_LIST, DW_FORM_SEC_OFFSET) != 0)
        return -1;
    if (buf_uleb(out, 0u) != 0) return -1;
    if (buf_uleb(out, 0u) != 0) return -1;

    /* Abbrev 2: DW_TAG_subprogram (no children). */
    if (buf_uleb(out, 2u) != 0) return -1;
    if (buf_uleb(out, DW_TAG_SUBPROGRAM) != 0) return -1;
    if (buf_u8(out, 0u) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_LOW_PC, DW_FORM_ADDR) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_HIGH_PC, DW_FORM_DATA8) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_DECL_FILE, DW_FORM_UDATA) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_DECL_LINE, DW_FORM_UDATA) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_FRAME_BASE, DW_FORM_EXPRLOC) != 0)
        return -1;
    if (buf_uleb(out, 0u) != 0) return -1;
    if (buf_uleb(out, 0u) != 0) return -1;

    /* End of abbreviation table. */
    if (buf_u8(out, 0u) != 0) return -1;
    return out->oom ? -1 : 0;
}

/* ---------------------------------------------------------------------- */
/* .debug_info builder                                                    */
/* ---------------------------------------------------------------------- */

static const char *producer_for(DwarfArch arch)
{
    if (arch == DWARF_ARCH_AARCH64) {
        return "Lang direct backend (aarch64)";
    }
    return "Lang direct backend (x86-64)";
}

static int build_info(const DwarfInfoModule *mod, const StrTable *st,
                      Buf *out)
{
    size_t unit_start = out->len;
    if (buf_u32(out, 0u) != 0) return -1; /* unit_length placeholder */
    if (buf_u16(out, 4u) != 0) return -1; /* DWARF version 4 */
    if (buf_u32(out, 0u) != 0) return -1; /* debug_abbrev_offset */
    if (buf_u8(out, 8u) != 0) return -1;  /* address_size */

    const char *source = (mod->source_name != NULL &&
                          mod->source_name[0] != '\0')
                             ? mod->source_name
                             : "input.lore";
    const char *comp_dir = (mod->comp_dir != NULL &&
                            mod->comp_dir[0] != '\0')
                               ? mod->comp_dir
                               : ".";
    const char *producer = producer_for(mod->arch);

    uint32_t off_producer = 0u, off_source = 0u, off_comp = 0u;
    if (strtable_offset(st, producer, &off_producer) != 0 ||
        strtable_offset(st, source, &off_source) != 0 ||
        strtable_offset(st, comp_dir, &off_comp) != 0) {
        return -1;
    }

    /* Compile-unit DIE (abbrev 1). */
    if (buf_uleb(out, 1u) != 0) return -1;
    if (buf_u32(out, off_producer) != 0) return -1;
    if (buf_u8(out, 0x0cu) != 0) return -1; /* DW_LANG_C99 */
    if (buf_u32(out, off_source) != 0) return -1;
    if (buf_u32(out, off_comp) != 0) return -1;
    if (buf_u64(out, mod->text_low) != 0) return -1;
    uint64_t cu_len = mod->text_high > mod->text_low
                          ? mod->text_high - mod->text_low
                          : 0u;
    if (buf_u64(out, cu_len) != 0) return -1;
    if (buf_u32(out, 0u) != 0) return -1; /* stmt_list = .debug_line+0 */

    for (size_t i = 0u; i < mod->n_funcs; i++) {
        const DwarfFuncInfo *f = &mod->funcs[i];
        if (f == NULL || f->high_pc <= f->low_pc) {
            continue;
        }
        const char *name = (f->name != NULL && f->name[0] != '\0')
                               ? f->name
                               : "?";
        uint32_t off_name = 0u;
        if (strtable_offset(st, name, &off_name) != 0) {
            return -1;
        }
        uint32_t decl_file = f->decl_file == 0u ? 1u : f->decl_file;
        uint32_t decl_line = f->decl_line == 0u ? 1u : f->decl_line;
        if (buf_uleb(out, 2u) != 0) return -1;
        if (buf_u32(out, off_name) != 0) return -1;
        if (buf_u64(out, f->low_pc) != 0) return -1;
        if (buf_u64(out, f->high_pc - f->low_pc) != 0) return -1;
        if (buf_uleb(out, decl_file) != 0) return -1;
        if (buf_uleb(out, decl_line) != 0) return -1;
        /* DW_AT_frame_base: DW_OP_call_frame_cfa (1-byte exprloc). */
        if (buf_uleb(out, 1u) != 0) return -1;
        if (buf_u8(out, 0x9cu) != 0) return -1;
    }

    /* End of compile-unit children. */
    if (buf_u8(out, 0u) != 0) return -1;
    if (out->oom) return -1;
    if (out->len - unit_start - 4u > UINT32_MAX) {
        return -1;
    }
    buf_patch32(out, unit_start,
                (uint32_t)(out->len - unit_start - 4u));
    return out->oom ? -1 : 0;
}

/* ---------------------------------------------------------------------- */
/* .eh_frame CIE/FDE builder                                              */
/* ---------------------------------------------------------------------- */

/* DW_CFA opcodes. */
#define DW_CFA_ADVANCE_LOC 0x40u
#define DW_CFA_ADVANCE_LOC1 0x02u
#define DW_CFA_ADVANCE_LOC2 0x03u
#define DW_CFA_ADVANCE_LOC4 0x04u
#define DW_CFA_OFFSET 0x80u
#define DW_CFA_OFFSET_EXTENDED 0x05u
#define DW_CFA_DEF_CFA 0x0cu
#define DW_CFA_DEF_CFA_REGISTER 0x0du
#define DW_CFA_DEF_CFA_OFFSET 0x0eu
#define DW_CFA_NOP 0x00u

static int cfi_advance(Buf *out, uint64_t delta)
{
    if (delta == 0u) {
        return 0;
    }
    if (delta <= 63u) {
        return buf_u8(out, (uint8_t)(DW_CFA_ADVANCE_LOC | (unsigned)delta));
    }
    if (delta <= 0xffu) {
        if (buf_u8(out, DW_CFA_ADVANCE_LOC1) != 0) return -1;
        return buf_u8(out, (uint8_t)delta);
    }
    if (delta <= 0xffffu) {
        if (buf_u8(out, DW_CFA_ADVANCE_LOC2) != 0) return -1;
        return buf_u16(out, (uint16_t)delta);
    }
    if (delta > UINT32_MAX) {
        return -1;
    }
    if (buf_u8(out, DW_CFA_ADVANCE_LOC4) != 0) return -1;
    return buf_u32(out, (uint32_t)delta);
}

static int cfi_def_cfa(Buf *out, uint32_t reg, uint32_t off)
{
    if (buf_u8(out, DW_CFA_DEF_CFA) != 0) return -1;
    if (buf_uleb(out, reg) != 0) return -1;
    return buf_uleb(out, off);
}

static int cfi_def_cfa_offset(Buf *out, uint64_t off)
{
    if (buf_u8(out, DW_CFA_DEF_CFA_OFFSET) != 0) return -1;
    return buf_uleb(out, off);
}

static int cfi_def_cfa_register(Buf *out, uint32_t reg)
{
    if (buf_u8(out, DW_CFA_DEF_CFA_REGISTER) != 0) return -1;
    return buf_uleb(out, reg);
}

static int cfi_offset(Buf *out, uint32_t reg, uint64_t factored)
{
    if (reg < 64u) {
        if (buf_u8(out, (uint8_t)(DW_CFA_OFFSET | (unsigned)reg)) != 0)
            return -1;
    } else {
        if (buf_u8(out, DW_CFA_OFFSET_EXTENDED) != 0) return -1;
        if (buf_uleb(out, reg) != 0) return -1;
    }
    return buf_uleb(out, factored);
}

static int eh_pad_record(Buf *out, size_t start)
{
    while (((out->len - start) % 8u) != 0u) {
        if (buf_u8(out, DW_CFA_NOP) != 0) return -1;
    }
    return 0;
}

static int eh_finish_record(Buf *out, size_t start)
{
    if (eh_pad_record(out, start) != 0) return -1;
    if (out->oom) return -1;
    size_t body = out->len - start - 4u;
    if (body > UINT32_MAX) return -1;
    buf_patch32(out, start, (uint32_t)body);
    return out->oom ? -1 : 0;
}

static int build_eh_frame(const DwarfInfoModule *mod, Buf *out)
{
    int x64 = mod->arch != DWARF_ARCH_AARCH64;
    uint8_t ra_reg = x64 ? 16u : 30u;
    size_t cie_start = out->len;

    /* CIE record. */
    if (buf_u32(out, 0u) != 0) return -1; /* length placeholder */
    if (buf_u32(out, 0u) != 0) return -1; /* CIE_id = 0 */
    if (buf_u8(out, 1u) != 0) return -1;  /* version 1 */
    if (buf_u8(out, 0u) != 0) return -1;  /* augmentation "" */
    if (buf_uleb(out, 1u) != 0) return -1; /* code alignment factor */
    if (buf_sleb(out, -8) != 0) return -1; /* data alignment factor */
    if (buf_u8(out, ra_reg) != 0) return -1;
    if (x64) {
        /* CFA = rsp+8; return address at CFA-8. */
        if (cfi_def_cfa(out, 7u, 8u) != 0) return -1;
        if (cfi_offset(out, 16u, 1u) != 0) return -1;
    } else {
        /* At entry CFA = sp+0; x30 holds the return address in a register. */
        if (cfi_def_cfa(out, 31u, 0u) != 0) return -1;
    }
    if (eh_finish_record(out, cie_start) != 0) return -1;

    for (size_t i = 0u; i < mod->n_funcs; i++) {
        const DwarfFuncInfo *f = &mod->funcs[i];
        if (f == NULL || f->high_pc <= f->low_pc) {
            continue;
        }
        size_t fde_start = out->len;
        if (buf_u32(out, 0u) != 0) return -1; /* length placeholder */
        if (fde_start + 4u - cie_start > UINT32_MAX) return -1;
        if (buf_u32(out, (uint32_t)(fde_start + 4u - cie_start)) != 0)
            return -1;
        if (buf_u64(out, f->low_pc) != 0) return -1;
        if (buf_u64(out, f->high_pc - f->low_pc) != 0) return -1;

        if (x64) {
            /* push %rbp; mov %rsp,%rbp; sub $imm,%rsp (optional). */
            if (cfi_advance(out, 1u) != 0) return -1;
            if (cfi_def_cfa_offset(out, 16u) != 0) return -1;
            if (cfi_offset(out, 6u, 2u) != 0) return -1; /* rbp at CFA-16 */
            if (cfi_advance(out, 3u) != 0) return -1;
            if (cfi_def_cfa_register(out, 6u) != 0) return -1;
        } else {
            /* stp x29,x30,[sp,#-16]!; then optional stack adjustment. */
            if (cfi_advance(out, 4u) != 0) return -1;
            if (cfi_def_cfa_offset(out, 16u) != 0) return -1;
            if (cfi_offset(out, 29u, 2u) != 0) return -1; /* x29 at CFA-16 */
            if (cfi_offset(out, 30u, 1u) != 0) return -1; /* x30 at CFA-8 */
            uint64_t body_delta = 0u;
            if (f->body_pc > f->low_pc + 4u) {
                body_delta = f->body_pc - (f->low_pc + 4u);
                if (body_delta > f->high_pc - f->low_pc) {
                    body_delta = 0u;
                }
            }
            if (body_delta != 0u) {
                if (cfi_advance(out, body_delta) != 0) return -1;
            }
            if (f->frame_size != 0u || body_delta != 0u) {
                if (cfi_def_cfa_offset(out,
                                       16u + (uint64_t)f->frame_size) != 0)
                    return -1;
            }
        }
        if (eh_finish_record(out, fde_start) != 0) return -1;
    }
    return out->oom ? -1 : 0;
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

void dwarf_info_free_buffer(uint8_t *buf)
{
    free(buf);
}

int dwarf_info_build(const DwarfInfoModule *mod,
                     uint8_t **out_info, size_t *out_info_len,
                     uint8_t **out_abbrev, size_t *out_abbrev_len,
                     uint8_t **out_str, size_t *out_str_len,
                     uint8_t **out_eh_frame, size_t *out_eh_frame_len)
{
    if (out_info == NULL || out_info_len == NULL || out_abbrev == NULL ||
        out_abbrev_len == NULL || out_str == NULL || out_str_len == NULL ||
        out_eh_frame == NULL || out_eh_frame_len == NULL) {
        return -1;
    }
    *out_info = NULL;
    *out_info_len = 0u;
    *out_abbrev = NULL;
    *out_abbrev_len = 0u;
    *out_str = NULL;
    *out_str_len = 0u;
    *out_eh_frame = NULL;
    *out_eh_frame_len = 0u;
    if (mod == NULL || (mod->n_funcs > 0u && mod->funcs == NULL)) {
        return -1;
    }
    if (mod->arch != DWARF_ARCH_X86_64 && mod->arch != DWARF_ARCH_AARCH64) {
        return -1;
    }

    StrTable st;
    memset(&st, 0, sizeof(st));
    Buf info, abbrev, str, eh;
    memset(&info, 0, sizeof(info));
    memset(&abbrev, 0, sizeof(abbrev));
    memset(&str, 0, sizeof(str));
    memset(&eh, 0, sizeof(eh));
    int rc = 0;

    if (strtable_add(&st, producer_for(mod->arch)) != 0) rc = -1;
    if (rc == 0 && strtable_add(&st, mod->source_name) != 0) rc = -1;
    if (rc == 0 && strtable_add(&st, mod->comp_dir) != 0) rc = -1;
    for (size_t i = 0u; rc == 0 && i < mod->n_funcs; i++) {
        const DwarfFuncInfo *f = &mod->funcs[i];
        if (f != NULL && f->high_pc > f->low_pc &&
            f->name != NULL && f->name[0] != '\0') {
            if (strtable_add(&st, f->name) != 0) rc = -1;
        }
    }
    if (rc == 0 && strtable_finalize(&st, &str) != 0) rc = -1;
    if (rc == 0 && build_abbrev(&abbrev) != 0) rc = -1;
    if (rc == 0 && build_info(mod, &st, &info) != 0) rc = -1;
    if (rc == 0 && build_eh_frame(mod, &eh) != 0) rc = -1;

    if (rc != 0 || info.oom || abbrev.oom || str.oom || eh.oom) {
        buf_free(&info);
        buf_free(&abbrev);
        buf_free(&str);
        buf_free(&eh);
        strtable_free(&st);
        return -1;
    }

    *out_info = info.data;
    *out_info_len = info.len;
    *out_abbrev = abbrev.data;
    *out_abbrev_len = abbrev.len;
    *out_str = str.data;
    *out_str_len = str.len;
    *out_eh_frame = eh.data;
    *out_eh_frame_len = eh.len;
    strtable_free(&st);
    return 0;
}
