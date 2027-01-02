/*
 * arm64.c — deterministic AArch64 encoder, GAS assembly renderer and
 * ELF64 EM_AARCH64 object/executable writer.  See backend/arm64.h.
 */
#include "backend/arm64.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Internal data structures                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t offset;
    int bound;
} LabelInfo;

typedef struct {
    size_t offset;
    char *text;
} AsmLine;

struct A64Code {
    uint8_t *code;
    size_t code_len;
    size_t code_cap;

    LabelInfo *labels;
    size_t label_count;
    size_t label_cap;

    A64Fixup *fixups;
    size_t fixup_count;
    size_t fixup_cap;

    AsmLine *lines;
    size_t line_count;
    size_t line_cap;
};

static int ensure_code_cap(A64Code *code, size_t need)
{
    if (need <= code->code_cap) {
        return A64_OK;
    }
    size_t cap = code->code_cap ? code->code_cap : 64u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            return A64_ERR_TOO_LARGE;
        }
        cap *= 2u;
    }
    uint8_t *p = (uint8_t *)realloc(code->code, cap);
    if (p == NULL) {
        return A64_ERR_NOMEM;
    }
    code->code = p;
    code->code_cap = cap;
    return A64_OK;
}

static int ensure_label_cap(A64Code *code, size_t need)
{
    if (need <= code->label_cap) {
        return A64_OK;
    }
    size_t cap = code->label_cap ? code->label_cap : 16u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            return A64_ERR_TOO_LARGE;
        }
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof(LabelInfo)) {
        return A64_ERR_TOO_LARGE;
    }
    LabelInfo *p = (LabelInfo *)realloc(code->labels, cap * sizeof(LabelInfo));
    if (p == NULL) {
        return A64_ERR_NOMEM;
    }
    code->labels = p;
    code->label_cap = cap;
    return A64_OK;
}

static int ensure_fixup_cap(A64Code *code, size_t need)
{
    if (need <= code->fixup_cap) {
        return A64_OK;
    }
    size_t cap = code->fixup_cap ? code->fixup_cap : 16u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            return A64_ERR_TOO_LARGE;
        }
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof(A64Fixup)) {
        return A64_ERR_TOO_LARGE;
    }
    A64Fixup *p = (A64Fixup *)realloc(code->fixups, cap * sizeof(A64Fixup));
    if (p == NULL) {
        return A64_ERR_NOMEM;
    }
    code->fixups = p;
    code->fixup_cap = cap;
    return A64_OK;
}

static int ensure_line_cap(A64Code *code, size_t need)
{
    if (need <= code->line_cap) {
        return A64_OK;
    }
    size_t cap = code->line_cap ? code->line_cap : 16u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            return A64_ERR_TOO_LARGE;
        }
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof(AsmLine)) {
        return A64_ERR_TOO_LARGE;
    }
    AsmLine *p = (AsmLine *)realloc(code->lines, cap * sizeof(AsmLine));
    if (p == NULL) {
        return A64_ERR_NOMEM;
    }
    code->lines = p;
    code->line_cap = cap;
    return A64_OK;
}

static char *dup_cstr(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    size_t n = strlen(s) + 1u;
    char *p = (char *)malloc(n);
    if (p != NULL) {
        memcpy(p, s, n);
    }
    return p;
}

A64Code *a64_code_new(void)
{
    return (A64Code *)calloc(1u, sizeof(A64Code));
}

void a64_code_free(A64Code *code)
{
    if (code == NULL) {
        return;
    }
    for (size_t i = 0; i < code->fixup_count; i++) {
        free(code->fixups[i].symbol);
    }
    for (size_t i = 0; i < code->line_count; i++) {
        free(code->lines[i].text);
    }
    free(code->code);
    free(code->labels);
    free(code->fixups);
    free(code->lines);
    free(code);
}

const uint8_t *a64_code_data(const A64Code *code)
{
    static const uint8_t empty = 0u;
    if (code == NULL || code->code == NULL) {
        return &empty;
    }
    return code->code;
}

size_t a64_code_size(const A64Code *code)
{
    return code == NULL ? 0u : code->code_len;
}

const char *a64_reg_name(A64Reg reg)
{
    static const char *const names[31] = {
        "x0",  "x1",  "x2",  "x3",  "x4",  "x5",  "x6",  "x7",
        "x8",  "x9",  "x10", "x11", "x12", "x13", "x14", "x15",
        "x16", "x17", "x18", "x19", "x20", "x21", "x22", "x23",
        "x24", "x25", "x26", "x27", "x28", "x29", "x30"
    };
    unsigned r = (unsigned)reg;
    if (r <= 30u) {
        return names[r];
    }
    if (r == 31u) {
        return "xzr";
    }
    if (r == 32u) {
        return "sp";
    }
    return NULL;
}

const char *a64_dreg_name(A64DReg reg)
{
    static const char *const names[32] = {
        "d0",  "d1",  "d2",  "d3",  "d4",  "d5",  "d6",  "d7",
        "d8",  "d9",  "d10", "d11", "d12", "d13", "d14", "d15",
        "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23",
        "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31"
    };
    unsigned r = (unsigned)reg;
    if (r > 31u) {
        return NULL;
    }
    return names[r];
}

const char *a64_sreg_name(A64SReg reg)
{
    static const char *const names[32] = {
        "s0",  "s1",  "s2",  "s3",  "s4",  "s5",  "s6",  "s7",
        "s8",  "s9",  "s10", "s11", "s12", "s13", "s14", "s15",
        "s16", "s17", "s18", "s19", "s20", "s21", "s22", "s23",
        "s24", "s25", "s26", "s27", "s28", "s29", "s30", "s31"
    };
    unsigned r = (unsigned)reg;
    if (r > 31u) {
        return NULL;
    }
    return names[r];
}

const char *a64_vreg_name(A64VReg reg)
{
    static const char *const names[32] = {
        "v0",  "v1",  "v2",  "v3",  "v4",  "v5",  "v6",  "v7",
        "v8",  "v9",  "v10", "v11", "v12", "v13", "v14", "v15",
        "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
        "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31"
    };
    unsigned r = (unsigned)reg;
    if (r > 31u) {
        return NULL;
    }
    return names[r];
}

const char *a64_cond_name(A64Cond cond)
{
    static const char *const names[16] = {
        "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
        "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"
    };
    unsigned c = (unsigned)cond;
    if (c >= 16u) {
        return NULL;
    }
    return names[c];
}

/* ------------------------------------------------------------------ */
/* Register / immediate validation                                    */
/* ------------------------------------------------------------------ */

static int enc_x(A64Reg reg, unsigned *out)
{
    unsigned r = (unsigned)reg;
    if (r > 31u) {
        return A64_ERR_INVALID;
    }
    *out = r;
    return A64_OK;
}

/* 5-bit scalar FP register fields (d/s share the same register number). */
static int enc_d(A64DReg reg, unsigned *out)
{
    unsigned r = (unsigned)reg;
    if (r > 31u) {
        return A64_ERR_INVALID;
    }
    *out = r;
    return A64_OK;
}

static int enc_s(A64SReg reg, unsigned *out)
{
    unsigned r = (unsigned)reg;
    if (r > 31u) {
        return A64_ERR_INVALID;
    }
    *out = r;
    return A64_OK;
}

/* Encoding for fields that accept SP (31) but not XZR (also 31). */
static int enc_sp(A64Reg reg, unsigned *out)
{
    unsigned r = (unsigned)reg;
    if (r <= 30u) {
        *out = r;
        return A64_OK;
    }
    if (r == 32u) {
        *out = 31u;
        return A64_OK;
    }
    return A64_ERR_INVALID;
}

static int valid_cond(A64Cond cond, unsigned *out)
{
    unsigned c = (unsigned)cond;
    if (c >= 16u) {
        return A64_ERR_INVALID;
    }
    *out = c;
    return A64_OK;
}

static int valid_shift(A64Shift shift, int allow_ror, unsigned *out)
{
    unsigned s = (unsigned)shift;
    if (s > 3u || (!allow_ror && s == 3u)) {
        return A64_ERR_INVALID;
    }
    *out = s;
    return A64_OK;
}

/* ------------------------------------------------------------------ */
/* Formatting and emission                                            */
/* ------------------------------------------------------------------ */

static int emit_insn(A64Code *code, uint32_t word, const char *fmt, ...)
{
    if (code == NULL || fmt == NULL) {
        return A64_ERR_INVALID;
    }
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0u, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return A64_ERR_INVALID;
    }
    size_t text_len = (size_t)n;
    char *text = (char *)malloc(text_len + 1u);
    if (text == NULL) {
        va_end(ap2);
        return A64_ERR_NOMEM;
    }
    int w = vsnprintf(text, text_len + 1u, fmt, ap2);
    va_end(ap2);
    if (w < 0 || (size_t)w != text_len) {
        free(text);
        return A64_ERR_INVALID;
    }
    if (code->code_len > SIZE_MAX - 4u) {
        free(text);
        return A64_ERR_TOO_LARGE;
    }
    size_t old_len = code->code_len;
    int rc = ensure_code_cap(code, old_len + 4u);
    if (rc != A64_OK) {
        free(text);
        return rc;
    }
    rc = ensure_line_cap(code, code->line_count + 1u);
    if (rc != A64_OK) {
        free(text);
        return rc;
    }
    code->code[old_len + 0u] = (uint8_t)(word & 0xffu);
    code->code[old_len + 1u] = (uint8_t)((word >> 8) & 0xffu);
    code->code[old_len + 2u] = (uint8_t)((word >> 16) & 0xffu);
    code->code[old_len + 3u] = (uint8_t)((word >> 24) & 0xffu);
    code->code_len = old_len + 4u;
    code->lines[code->line_count].offset = old_len;
    code->lines[code->line_count].text = text;
    code->line_count++;
    return A64_OK;
}

/* ------------------------------------------------------------------ */
/* Labels and fixups                                                  */
/* ------------------------------------------------------------------ */

int a64_label_new(A64Code *code, A64Label *out_label)
{
    if (code == NULL || out_label == NULL) {
        return A64_ERR_INVALID;
    }
    if (code->label_count >= (size_t)A64_NO_LABEL) {
        return A64_ERR_TOO_LARGE;
    }
    int rc = ensure_label_cap(code, code->label_count + 1u);
    if (rc != A64_OK) {
        return rc;
    }
    A64Label id = (A64Label)code->label_count;
    code->labels[code->label_count].offset = 0u;
    code->labels[code->label_count].bound = 0;
    code->label_count++;
    *out_label = id;
    return A64_OK;
}

int a64_label_bind_at(A64Code *code, A64Label label, size_t offset)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if ((size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    if (code->labels[label].bound) {
        return A64_ERR_BAD_LABEL;
    }
    if (offset > code->code_len) {
        return A64_ERR_RANGE;
    }
    code->labels[label].offset = offset;
    code->labels[label].bound = 1;
    return A64_OK;
}

int a64_label_bind(A64Code *code, A64Label label)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    return a64_label_bind_at(code, label, code->code_len);
}

int a64_label_offset(const A64Code *code, A64Label label, size_t *out_offset)
{
    if (code == NULL || out_offset == NULL) {
        return A64_ERR_INVALID;
    }
    if ((size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    if (!code->labels[label].bound) {
        return A64_ERR_UNBOUND_LABEL;
    }
    *out_offset = code->labels[label].offset;
    return A64_OK;
}

static int fixup_kind_valid(A64FixupKind kind)
{
    unsigned k = (unsigned)kind;
    return k <= (unsigned)A64_FIXUP_MOVW_G3;
}

static int add_fixup(A64Code *code, size_t insn_offset, A64FixupKind kind,
                     A64TargetKind target_kind, A64Label label,
                     const char *symbol, int64_t addend)
{
    if (code == NULL || !fixup_kind_valid(kind)) {
        return A64_ERR_INVALID;
    }
    if (insn_offset > code->code_len || code->code_len - insn_offset < 4u ||
        (insn_offset % 4u) != 0u) {
        return A64_ERR_BAD_FIXUP;
    }
    char *symbol_copy = NULL;
    if (target_kind == A64_TARGET_SYMBOL) {
        if (symbol == NULL || symbol[0] == '\0') {
            return A64_ERR_INVALID;
        }
        symbol_copy = dup_cstr(symbol);
        if (symbol_copy == NULL) {
            return A64_ERR_NOMEM;
        }
    } else if (target_kind == A64_TARGET_LABEL) {
        if ((size_t)label >= code->label_count) {
            return A64_ERR_BAD_LABEL;
        }
    } else {
        return A64_ERR_BAD_FIXUP;
    }
    int rc = ensure_fixup_cap(code, code->fixup_count + 1u);
    if (rc != A64_OK) {
        free(symbol_copy);
        return rc;
    }
    A64Fixup *f = &code->fixups[code->fixup_count];
    f->offset = insn_offset;
    f->kind = kind;
    f->target_kind = target_kind;
    f->label = target_kind == A64_TARGET_LABEL ? label : A64_NO_LABEL;
    f->symbol = symbol_copy;
    f->addend = addend;
    code->fixup_count++;
    return A64_OK;
}

int a64_fixup_label(A64Code *code, size_t insn_offset, A64FixupKind kind,
                    A64Label label, int64_t addend)
{
    return add_fixup(code, insn_offset, kind, A64_TARGET_LABEL, label, NULL,
                     addend);
}

int a64_fixup_symbol(A64Code *code, size_t insn_offset, A64FixupKind kind,
                     const char *symbol, int64_t addend)
{
    return add_fixup(code, insn_offset, kind, A64_TARGET_SYMBOL, A64_NO_LABEL,
                     symbol, addend);
}

size_t a64_fixup_count(const A64Code *code)
{
    return code == NULL ? 0u : code->fixup_count;
}

const A64Fixup *a64_fixup_at(const A64Code *code, size_t index)
{
    if (code == NULL || index >= code->fixup_count) {
        return NULL;
    }
    return &code->fixups[index];
}

/* ------------------------------------------------------------------ */
/* Encoder helpers                                                    */
/* ------------------------------------------------------------------ */

static int logical_imm_ror(uint64_t x, unsigned r, unsigned width,
                           uint64_t *out)
{
    uint64_t mask;
    if (width >= 64u) {
        mask = UINT64_MAX;
    } else {
        mask = (UINT64_C(1) << width) - 1u;
    }
    if (r == 0u) {
        *out = x & mask;
        return A64_OK;
    }
    if (r >= width) {
        return A64_ERR_INVALID;
    }
    uint64_t lo = x >> r;
    uint64_t hi = (x << (width - r)) & mask;
    *out = (lo | hi) & mask;
    return A64_OK;
}

/*
 * Encode a 64-bit logical bitmask immediate into N:immr:imms fields.
 * Chooses the smallest element size that reproduces the pattern and the
 * smallest rotation R (deterministic canonical encoding).
 */
static int encode_logical_imm(uint64_t imm, uint32_t *out_n,
                              uint32_t *out_immr, uint32_t *out_imms)
{
    if (imm == 0u || imm == UINT64_MAX) {
        return A64_ERR_RANGE;
    }
    for (unsigned len = 1u; len <= 6u; len++) {
        unsigned esize = 1u << len;
        uint64_t mask = (esize == 64u)
                            ? UINT64_MAX
                            : ((UINT64_C(1) << esize) - 1u);
        uint64_t elem = imm & mask;
        int repeats = 1;
        for (unsigned bit = esize; bit < 64u; bit += esize) {
            if (((imm >> bit) & mask) != elem) {
                repeats = 0;
                break;
            }
        }
        if (!repeats) {
            continue;
        }
        for (unsigned s = 0u; s < esize; s++) {
            uint64_t welem;
            if (s == 63u) {
                welem = UINT64_MAX;
            } else {
                welem = (UINT64_C(1) << (s + 1u)) - 1u;
            }
            for (unsigned r = 0u; r < esize; r++) {
                uint64_t rot = 0u;
                if (logical_imm_ror(welem, r, esize, &rot) != A64_OK) {
                    continue;
                }
                if (rot != elem) {
                    continue;
                }
                uint32_t n = (len == 6u) ? 1u : 0u;
                uint32_t imms;
                if (len == 6u) {
                    imms = s;
                } else {
                    uint32_t top = ~((UINT32_C(1) << (len + 1u)) - 1u);
                    imms = (top & UINT32_C(0x3f)) | s;
                }
                *out_n = n;
                *out_immr = r;
                *out_imms = imms & UINT32_C(0x3f);
                return A64_OK;
            }
        }
    }
    return A64_ERR_RANGE;
}

static int emit_mov_wide(A64Code *code, uint32_t base, const char *mnemonic,
                         A64Reg rd, uint16_t imm16, unsigned lsl)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if (lsl != 0u && lsl != 16u && lsl != 32u && lsl != 48u) {
        return A64_ERR_RANGE;
    }
    unsigned r;
    int rc = enc_x(rd, &r);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | ((uint32_t)(lsl / 16u) << 21) |
                    ((uint32_t)imm16 << 5) | (uint32_t)r;
    const char *rn = a64_reg_name(rd);
    if (lsl == 0u) {
        return emit_insn(code, word, "%s %s, #0x%x", mnemonic, rn,
                         (unsigned)imm16);
    }
    return emit_insn(code, word, "%s %s, #0x%x, lsl #%u", mnemonic, rn,
                     (unsigned)imm16, lsl);
}

/* ------------------------------------------------------------------ */
/* Moves                                                              */
/* ------------------------------------------------------------------ */

int a64_movz(A64Code *code, A64Reg rd, uint16_t imm16, unsigned lsl)
{
    return emit_mov_wide(code, UINT32_C(0xD2800000), "movz", rd, imm16, lsl);
}

int a64_movn(A64Code *code, A64Reg rd, uint16_t imm16, unsigned lsl)
{
    return emit_mov_wide(code, UINT32_C(0x92800000), "movn", rd, imm16, lsl);
}

int a64_movk(A64Code *code, A64Reg rd, uint16_t imm16, unsigned lsl)
{
    return emit_mov_wide(code, UINT32_C(0xF2800000), "movk", rd, imm16, lsl);
}

int a64_mov_reg(A64Code *code, A64Reg rd, A64Reg rm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, m;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0xAA0003E0) | (m << 16) | d;
    return emit_insn(code, word, "mov %s, %s", a64_reg_name(rd),
                     a64_reg_name(rm));
}

int a64_mov_imm(A64Code *code, A64Reg rd, uint64_t imm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned r;
    int rc = enc_x(rd, &r);
    if (rc != A64_OK) {
        return rc;
    }
    unsigned first = 4u;
    for (unsigned i = 0u; i < 4u; i++) {
        if (((imm >> (16u * i)) & UINT64_C(0xffff)) != 0u) {
            first = i;
            break;
        }
    }
    if (first == 4u) {
        return a64_movz(code, rd, 0u, 0u);
    }
    uint16_t chunk = (uint16_t)((imm >> (16u * first)) & UINT64_C(0xffff));
    rc = a64_movz(code, rd, chunk, 16u * first);
    if (rc != A64_OK) {
        return rc;
    }
    for (unsigned i = first + 1u; i < 4u; i++) {
        chunk = (uint16_t)((imm >> (16u * i)) & UINT64_C(0xffff));
        if (chunk != 0u) {
            rc = a64_movk(code, rd, chunk, 16u * i);
            if (rc != A64_OK) {
                return rc;
            }
        }
    }
    return A64_OK;
}

static int emit_mov_abs_common(A64Code *code, A64Reg rd, A64Label label,
                               const char *symbol)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned r;
    int rc = enc_x(rd, &r);
    if (rc != A64_OK) {
        return rc;
    }
    const char *rn = a64_reg_name(rd);
    uint32_t words[4] = {
        UINT32_C(0xD2800000) | r,                        /* movz, lsl #0  */
        UINT32_C(0xF2A00000) | r,                        /* movk, lsl #16 */
        UINT32_C(0xF2C00000) | r,                        /* movk, lsl #32 */
        UINT32_C(0xF2E00000) | r                         /* movk, lsl #48 */
    };
    static const char *const suffixes[4] = {
        "abs_g0_nc", "abs_g1_nc", "abs_g2_nc", "abs_g3"
    };
    for (unsigned i = 0u; i < 4u; i++) {
        size_t off = code->code_len;
        int erc;
        /* GAS infers the movk shift from the :abs_gN: relocation suffix;
         * an explicit "lsl #N" is rejected by the AArch64 assembler. */
        if (symbol != NULL) {
            const char *mn = (i == 0u) ? "movz" : "movk";
            erc = emit_insn(code, words[i], "%s %s, #:%s:%s", mn, rn,
                            suffixes[i], symbol);
        } else {
            const char *mn = (i == 0u) ? "movz" : "movk";
            erc = emit_insn(code, words[i], "%s %s, #:%s:.L%u", mn, rn,
                            suffixes[i], (unsigned)label);
        }
        if (erc != A64_OK) {
            return erc;
        }
        A64FixupKind kind = (A64FixupKind)((unsigned)A64_FIXUP_MOVW_G0 + i);
        if (symbol != NULL) {
            erc = a64_fixup_symbol(code, off, kind, symbol, 0);
        } else {
            erc = a64_fixup_label(code, off, kind, label, 0);
        }
        if (erc != A64_OK) {
            return erc;
        }
    }
    return A64_OK;
}

int a64_mov_abs_label(A64Code *code, A64Reg rd, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_mov_abs_common(code, rd, label, NULL);
}

int a64_mov_abs_symbol(A64Code *code, A64Reg rd, const char *symbol)
{
    if (symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_mov_abs_common(code, rd, A64_NO_LABEL, symbol);
}

/* ------------------------------------------------------------------ */
/* Add / subtract                                                     */
/* ------------------------------------------------------------------ */

static int emit_addsub_shifted(A64Code *code, int is_sub, A64Reg rd,
                               A64Reg rn, A64Reg rm, A64Shift shift,
                               unsigned amount)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n, m, s;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    rc = valid_shift(shift, 0, &s);
    if (rc != A64_OK) {
        return rc;
    }
    if (amount > 63u) {
        return A64_ERR_RANGE;
    }
    uint32_t base = is_sub ? UINT32_C(0xCB000000) : UINT32_C(0x8B000000);
    uint32_t word = base | (s << 22) | (m << 16) | (amount << 10) |
                    (n << 5) | d;
    const char *mn = is_sub ? "sub" : "add";
    if (s == 0u && amount == 0u) {
        return emit_insn(code, word, "%s %s, %s, %s", mn, a64_reg_name(rd),
                         a64_reg_name(rn), a64_reg_name(rm));
    }
    const char *sh = (s == 0u) ? "lsl" : (s == 1u ? "lsr" : "asr");
    return emit_insn(code, word, "%s %s, %s, %s, %s #%u", mn,
                     a64_reg_name(rd), a64_reg_name(rn), a64_reg_name(rm),
                     sh, amount);
}

static int emit_addsub_imm(A64Code *code, int is_sub, A64Reg rd, A64Reg rn,
                           uint32_t imm12, unsigned lsl)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if (lsl != 0u && lsl != 12u) {
        return A64_ERR_RANGE;
    }
    if (imm12 > 4095u) {
        return A64_ERR_RANGE;
    }
    unsigned d, n;
    int rc = enc_sp(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t base = is_sub ? UINT32_C(0xD1000000) : UINT32_C(0x91000000);
    uint32_t sh = (lsl == 12u) ? UINT32_C(0x00400000) : 0u;
    uint32_t word = base | sh | (imm12 << 10) | (n << 5) | d;
    const char *mn = is_sub ? "sub" : "add";
    if (lsl == 0u) {
        return emit_insn(code, word, "%s %s, %s, #0x%x", mn,
                         a64_reg_name(rd), a64_reg_name(rn), imm12);
    }
    return emit_insn(code, word, "%s %s, %s, #0x%x, lsl #12", mn,
                     a64_reg_name(rd), a64_reg_name(rn), imm12);
}

int a64_add_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_addsub_shifted(code, 0, rd, rn, rm, A64_SHIFT_LSL, 0u);
}

int a64_add_shifted(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm,
                    A64Shift shift, unsigned amount)
{
    return emit_addsub_shifted(code, 0, rd, rn, rm, shift, amount);
}

int a64_add_imm(A64Code *code, A64Reg rd, A64Reg rn, uint32_t imm12,
                unsigned lsl)
{
    return emit_addsub_imm(code, 0, rd, rn, imm12, lsl);
}

int a64_sub_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_addsub_shifted(code, 1, rd, rn, rm, A64_SHIFT_LSL, 0u);
}

int a64_sub_shifted(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm,
                    A64Shift shift, unsigned amount)
{
    return emit_addsub_shifted(code, 1, rd, rn, rm, shift, amount);
}

int a64_sub_imm(A64Code *code, A64Reg rd, A64Reg rn, uint32_t imm12,
                unsigned lsl)
{
    return emit_addsub_imm(code, 1, rd, rn, imm12, lsl);
}

int a64_neg(A64Code *code, A64Reg rd, A64Reg rm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, m;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0xCB0003E0) | (m << 16) | d;
    return emit_insn(code, word, "neg %s, %s", a64_reg_name(rd),
                     a64_reg_name(rm));
}

/* ------------------------------------------------------------------ */
/* Logical operations                                                 */
/* ------------------------------------------------------------------ */

static int emit_logical_reg(A64Code *code, uint32_t base, const char *mn,
                            A64Reg rd, A64Reg rn, A64Reg rm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n, m;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (m << 16) | (n << 5) | d;
    return emit_insn(code, word, "%s %s, %s, %s", mn, a64_reg_name(rd),
                     a64_reg_name(rn), a64_reg_name(rm));
}

int a64_and_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_logical_reg(code, UINT32_C(0x8A000000), "and", rd, rn, rm);
}

int a64_orr_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_logical_reg(code, UINT32_C(0xAA000000), "orr", rd, rn, rm);
}

int a64_eor_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_logical_reg(code, UINT32_C(0xCA000000), "eor", rd, rn, rm);
}

static int emit_logical_imm(A64Code *code, uint32_t base, const char *mn,
                            A64Reg rd, A64Reg rn, uint64_t imm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    /* Logical immediate: Rd encodes Rd/SP, Rn encodes Rn/XZR. */
    unsigned d, n;
    int rc = enc_sp(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t N, immr, imms;
    rc = encode_logical_imm(imm, &N, &immr, &imms);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (N << 22) | (immr << 16) | (imms << 10) |
                    (n << 5) | d;
    return emit_insn(code, word, "%s %s, %s, #0x%" PRIx64, mn,
                     a64_reg_name(rd), a64_reg_name(rn), imm);
}

int a64_and_imm(A64Code *code, A64Reg rd, A64Reg rn, uint64_t imm)
{
    return emit_logical_imm(code, UINT32_C(0x92000000), "and", rd, rn, imm);
}

int a64_orr_imm(A64Code *code, A64Reg rd, A64Reg rn, uint64_t imm)
{
    return emit_logical_imm(code, UINT32_C(0xB2000000), "orr", rd, rn, imm);
}

int a64_eor_imm(A64Code *code, A64Reg rd, A64Reg rn, uint64_t imm)
{
    return emit_logical_imm(code, UINT32_C(0xD2000000), "eor", rd, rn, imm);
}

int a64_not(A64Code *code, A64Reg rd, A64Reg rm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, m;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0xAA2003E0) | (m << 16) | d;
    return emit_insn(code, word, "mvn %s, %s", a64_reg_name(rd),
                     a64_reg_name(rm));
}

/* ------------------------------------------------------------------ */
/* Shifts                                                             */
/* ------------------------------------------------------------------ */

static int emit_shift_imm(A64Code *code, uint32_t base, const char *mn,
                          A64Reg rd, A64Reg rn, unsigned amount)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if (amount > 63u) {
        return A64_ERR_RANGE;
    }
    unsigned d, n;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (amount << 16) | (UINT32_C(63) << 10) |
                    (n << 5) | d;
    return emit_insn(code, word, "%s %s, %s, #%u", mn, a64_reg_name(rd),
                     a64_reg_name(rn), amount);
}

int a64_lsl_imm(A64Code *code, A64Reg rd, A64Reg rn, unsigned amount)
{
    if (amount > 63u) {
        return A64_ERR_RANGE;
    }
    unsigned r = (64u - amount) & 63u;
    uint32_t base = UINT32_C(0xD3400000) | (r << 16);
    uint32_t imms = 63u - amount;
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (imms << 10) | (n << 5) | d;
    return emit_insn(code, word, "lsl %s, %s, #%u", a64_reg_name(rd),
                     a64_reg_name(rn), amount);
}

int a64_lsr_imm(A64Code *code, A64Reg rd, A64Reg rn, unsigned amount)
{
    return emit_shift_imm(code, UINT32_C(0xD3400000), "lsr", rd, rn, amount);
}

int a64_asr_imm(A64Code *code, A64Reg rd, A64Reg rn, unsigned amount)
{
    return emit_shift_imm(code, UINT32_C(0x93400000), "asr", rd, rn, amount);
}

static int emit_shift_reg(A64Code *code, uint32_t base, const char *mn,
                          A64Reg rd, A64Reg rn, A64Reg rm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n, m;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (m << 16) | (n << 5) | d;
    return emit_insn(code, word, "%s %s, %s, %s", mn, a64_reg_name(rd),
                     a64_reg_name(rn), a64_reg_name(rm));
}

int a64_lsl_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_shift_reg(code, UINT32_C(0x9AC02000), "lsl", rd, rn, rm);
}

int a64_lsr_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_shift_reg(code, UINT32_C(0x9AC02400), "lsr", rd, rn, rm);
}

int a64_asr_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_shift_reg(code, UINT32_C(0x9AC02800), "asr", rd, rn, rm);
}

/* ------------------------------------------------------------------ */
/* Multiply / divide                                                  */
/* ------------------------------------------------------------------ */

int a64_mul(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n, m;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x9B007C00) | (m << 16) | (n << 5) | d;
    return emit_insn(code, word, "mul %s, %s, %s", a64_reg_name(rd),
                     a64_reg_name(rn), a64_reg_name(rm));
}

static int emit_div(A64Code *code, uint32_t base, const char *mn, A64Reg rd,
                    A64Reg rn, A64Reg rm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n, m;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (m << 16) | (n << 5) | d;
    return emit_insn(code, word, "%s %s, %s, %s", mn, a64_reg_name(rd),
                     a64_reg_name(rn), a64_reg_name(rm));
}

int a64_sdiv(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_div(code, UINT32_C(0x9AC00C00), "sdiv", rd, rn, rm);
}

int a64_udiv(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm)
{
    return emit_div(code, UINT32_C(0x9AC00800), "udiv", rd, rn, rm);
}

/* ------------------------------------------------------------------ */
/* Compare / conditional set                                          */
/* ------------------------------------------------------------------ */

int a64_cmp_reg(A64Code *code, A64Reg rn, A64Reg rm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned n, m;
    int rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0xEB00001F) | (m << 16) | (n << 5);
    return emit_insn(code, word, "cmp %s, %s", a64_reg_name(rn),
                     a64_reg_name(rm));
}

int a64_cmp_imm(A64Code *code, A64Reg rn, uint32_t imm12, unsigned lsl)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if (lsl != 0u && lsl != 12u) {
        return A64_ERR_RANGE;
    }
    if (imm12 > 4095u) {
        return A64_ERR_RANGE;
    }
    unsigned n;
    int rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t sh = (lsl == 12u) ? UINT32_C(0x00400000) : 0u;
    uint32_t word = UINT32_C(0xF100001F) | sh | (imm12 << 10) | (n << 5);
    if (lsl == 0u) {
        return emit_insn(code, word, "cmp %s, #0x%x", a64_reg_name(rn),
                         imm12);
    }
    return emit_insn(code, word, "cmp %s, #0x%x, lsl #12", a64_reg_name(rn),
                     imm12);
}

int a64_cset(A64Code *code, A64Reg rd, A64Cond cond)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, c;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = valid_cond(cond, &c);
    if (rc != A64_OK) {
        return rc;
    }
    unsigned inv = (c ^ 1u) & 15u;
    uint32_t word = UINT32_C(0x9A800400) | (31u << 16) | (inv << 12) |
                    (31u << 5) | d;
    return emit_insn(code, word, "cset %s, %s", a64_reg_name(rd),
                     a64_cond_name(cond));
}

/* ------------------------------------------------------------------ */
/* Advanced SIMD / NEON packed lanes                                 */
/* ------------------------------------------------------------------ */

static int enc_v(A64VReg reg, unsigned *out)
{
    unsigned r = (unsigned)reg;
    if (r > 31u) {
        return A64_ERR_INVALID;
    }
    *out = r;
    return A64_OK;
}

static int emit_neon_three(A64Code *code, uint32_t base, const char *mn,
                           const char *lanes, A64VReg vd, A64VReg vn,
                           A64VReg vm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n, m;
    int rc = enc_v(vd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_v(vn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_v(vm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (m << 16) | (n << 5) | d;
    return emit_insn(code, word, "%s v%u.%s, v%u.%s, v%u.%s", mn, d,
                     lanes, n, lanes, m, lanes);
}

static int emit_neon_two(A64Code *code, uint32_t base, const char *mn,
                         const char *lanes, A64VReg vd, A64VReg vn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n;
    int rc = enc_v(vd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_v(vn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (n << 5) | d;
    return emit_insn(code, word, "%s v%u.%s, v%u.%s", mn, d, lanes, n,
                     lanes);
}

int a64_neon_fadd_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4E60D400), "fadd", "2d", vd,
                           vn, vm);
}

int a64_neon_fsub_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4EE0D400), "fsub", "2d", vd,
                           vn, vm);
}

int a64_neon_fmul_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x6E60DC00), "fmul", "2d", vd,
                           vn, vm);
}

int a64_neon_fdiv_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x6E60FC00), "fdiv", "2d", vd,
                           vn, vm);
}

int a64_neon_fneg_2d(A64Code *code, A64VReg vd, A64VReg vn)
{
    return emit_neon_two(code, UINT32_C(0x6EE0F800), "fneg", "2d", vd, vn);
}

int a64_neon_add_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4EE08400), "add", "2d", vd, vn,
                           vm);
}

int a64_neon_sub_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x6EE08400), "sub", "2d", vd, vn,
                           vm);
}

int a64_neon_mul_4s(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4EA09C00), "mul", "4s", vd, vn,
                           vm);
}

int a64_neon_neg_2d(A64Code *code, A64VReg vd, A64VReg vn)
{
    return emit_neon_two(code, UINT32_C(0x6EE0B800), "neg", "2d", vd, vn);
}

int a64_neon_and_16b(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4E201C00), "and", "16b", vd, vn,
                           vm);
}

int a64_neon_orr_16b(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4EA01C00), "orr", "16b", vd, vn,
                           vm);
}

int a64_neon_eor_16b(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x6E201C00), "eor", "16b", vd, vn,
                           vm);
}

int a64_neon_not_16b(A64Code *code, A64VReg vd, A64VReg vn)
{
    return emit_neon_two(code, UINT32_C(0x6E205800), "not", "16b", vd, vn);
}

int a64_neon_mov_16b(A64Code *code, A64VReg vd, A64VReg vn)
{
    return emit_neon_three(code, UINT32_C(0x4EA01C00), "orr", "16b", vd, vn,
                           vn);
}

static int emit_neon_shift_imm(A64Code *code, uint32_t base, const char *mn,
                               A64VReg vd, A64VReg vn, unsigned encoded)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if (encoded > 63u) {
        return A64_ERR_RANGE;
    }
    unsigned d, n;
    int rc = enc_v(vd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_v(vn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (encoded << 16) | (n << 5) | d;
    return emit_insn(code, word, "%s v%u.2d, v%u.2d, #%u", mn, d, n, encoded);
}

int a64_neon_shl_2d(A64Code *code, A64VReg vd, A64VReg vn, unsigned shift)
{
    if (shift == 0u || shift > 63u) {
        return A64_ERR_RANGE;
    }
    return emit_neon_shift_imm(code, UINT32_C(0x4F405400), "shl", vd, vn,
                               shift);
}

int a64_neon_sshr_2d(A64Code *code, A64VReg vd, A64VReg vn, unsigned shift)
{
    if (shift == 0u || shift > 63u) {
        return A64_ERR_RANGE;
    }
    return emit_neon_shift_imm(code, UINT32_C(0x4F400400), "sshr", vd, vn,
                               64u - shift);
}

int a64_neon_ushr_2d(A64Code *code, A64VReg vd, A64VReg vn, unsigned shift)
{
    if (shift == 0u || shift > 63u) {
        return A64_ERR_RANGE;
    }
    return emit_neon_shift_imm(code, UINT32_C(0x6F400400), "ushr", vd, vn,
                               64u - shift);
}

int a64_neon_cmeq_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x6EE08C00), "cmeq", "2d", vd, vn,
                           vm);
}

int a64_neon_addp_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4EE0BC00), "addp", "2d", vd, vn,
                           vm);
}

int a64_neon_cmgt_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4EE03400), "cmgt", "2d", vd, vn,
                           vm);
}

int a64_neon_cmlt_zero_2d(A64Code *code, A64VReg vd, A64VReg vn)
{
    return emit_neon_two(code, UINT32_C(0x4EE0A800), "cmlt", "2d", vd, vn);
}

int a64_neon_smull_2d_2s(A64Code *code, A64VReg vd, A64VReg vn,
                         A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x0EA0C000), "smull", "2d", vd, vn,
                           vm);
}

int a64_neon_umull_2d_2s(A64Code *code, A64VReg vd, A64VReg vn,
                         A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x2EA0C000), "umull", "2d", vd, vn,
                           vm);
}

int a64_neon_uzp1_4s(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4E801800), "uzp1", "4s", vd, vn,
                           vm);
}

int a64_neon_uzp2_4s(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm)
{
    return emit_neon_three(code, UINT32_C(0x4E805800), "uzp2", "4s", vd, vn,
                           vm);
}

int a64_neon_movi_zero_2d(A64Code *code, A64VReg vd)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d;
    int rc = enc_v(vd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x6F00E400) | d;
    return emit_insn(code, word, "movi v%u.2d, #0", d);
}

int a64_neon_dup_d0_2d(A64Code *code, A64VReg vd, A64VReg vn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n;
    int rc = enc_v(vd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_v(vn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x4E080400) | (n << 5) | d;
    return emit_insn(code, word, "dup v%u.2d, v%u.d[0]", d, n);
}

int a64_neon_dup_x_2d(A64Code *code, A64VReg vd, A64Reg xn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n;
    int rc = enc_v(vd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(xn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x4E080C00) | (n << 5) | d;
    return emit_insn(code, word, "dup v%u.2d, %s", d, a64_reg_name(xn));
}

int a64_neon_umov_d(A64Code *code, A64Reg xd, A64VReg vn, unsigned index)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if (index > 1u) {
        return A64_ERR_RANGE;
    }
    unsigned d, n;
    int rc = enc_x(xd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_v(vn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x4E083C00) | (index << 20) | (n << 5) | d;
    return emit_insn(code, word, "umov %s, v%u.d[%u]", a64_reg_name(xd), n,
                     index);
}

/* ------------------------------------------------------------------ */
/* Scalar floating point                                             */
/* ------------------------------------------------------------------ */

/* fadd/fsub/fmul/fdiv dd, dn, dm (scalar double-precision 2-source). */
static int emit_fp_arith(A64Code *code, uint32_t base, const char *mn,
                         A64DReg dd, A64DReg dn, A64DReg dm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n, m;
    int rc = enc_d(dd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_d(dn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_d(dm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (m << 16) | (n << 5) | d;
    return emit_insn(code, word, "%s %s, %s, %s", mn, a64_dreg_name(dd),
                     a64_dreg_name(dn), a64_dreg_name(dm));
}

int a64_fadd(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm)
{
    return emit_fp_arith(code, UINT32_C(0x1E602800), "fadd", dd, dn, dm);
}

int a64_fsub(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm)
{
    return emit_fp_arith(code, UINT32_C(0x1E603800), "fsub", dd, dn, dm);
}

int a64_fmul(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm)
{
    return emit_fp_arith(code, UINT32_C(0x1E600800), "fmul", dd, dn, dm);
}

int a64_fdiv(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm)
{
    return emit_fp_arith(code, UINT32_C(0x1E601800), "fdiv", dd, dn, dm);
}

int a64_fneg(A64Code *code, A64DReg dd, A64DReg dn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n;
    int rc = enc_d(dd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_d(dn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x1E614000) | (n << 5) | d;
    return emit_insn(code, word, "fneg %s, %s", a64_dreg_name(dd),
                     a64_dreg_name(dn));
}

int a64_fcmp(A64Code *code, A64DReg dn, A64DReg dm)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned n, m;
    int rc = enc_d(dn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_d(dm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x1E602000) | (m << 16) | (n << 5);
    return emit_insn(code, word, "fcmp %s, %s", a64_dreg_name(dn),
                     a64_dreg_name(dm));
}

int a64_fcmp_zero(A64Code *code, A64DReg dn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned n;
    int rc = enc_d(dn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x1E602008) | (n << 5);
    return emit_insn(code, word, "fcmp %s, #0.0", a64_dreg_name(dn));
}

int a64_fcsel(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm,
              A64Cond cond)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n, m, c;
    int rc = enc_d(dd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_d(dn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_d(dm, &m);
    if (rc != A64_OK) {
        return rc;
    }
    rc = valid_cond(cond, &c);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x1E600C00) | (m << 16) | (c << 12) | (n << 5) | d;
    return emit_insn(code, word, "fcsel %s, %s, %s, %s", a64_dreg_name(dd),
                     a64_dreg_name(dn), a64_dreg_name(dm),
                     a64_cond_name(cond));
}

/* fmov dd, xn / fmov xd, dn: bitwise move between X and D views. */
static int emit_fmov_xd(A64Code *code, uint32_t base, const char *fmt,
                        A64DReg dreg, A64Reg xreg)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, x;
    int rc = enc_d(dreg, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(xreg, &x);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (x << 5) | d;
    return emit_insn(code, word, fmt, a64_dreg_name(dreg), a64_reg_name(xreg));
}

int a64_fmov_d_from_x(A64Code *code, A64DReg dd, A64Reg xn)
{
    return emit_fmov_xd(code, UINT32_C(0x9E670000), "fmov %s, %s", dd, xn);
}

int a64_fmov_x_from_d(A64Code *code, A64Reg xd, A64DReg dn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, x;
    int rc = enc_d(dn, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(xd, &x);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x9E660000) | (d << 5) | x;
    return emit_insn(code, word, "fmov %s, %s", a64_reg_name(xd),
                     a64_dreg_name(dn));
}

/* scvtf/ucvtf dd, xn: 64-bit signed/unsigned integer to double. */
static int emit_cvtf_d_x(A64Code *code, uint32_t base, const char *mn,
                         A64DReg dd, A64Reg xn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, x;
    int rc = enc_d(dd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(xn, &x);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (x << 5) | d;
    return emit_insn(code, word, "%s %s, %s", mn, a64_dreg_name(dd),
                     a64_reg_name(xn));
}

int a64_scvtf_d(A64Code *code, A64DReg dd, A64Reg xn)
{
    return emit_cvtf_d_x(code, UINT32_C(0x9E620000), "scvtf", dd, xn);
}

int a64_ucvtf_d(A64Code *code, A64DReg dd, A64Reg xn)
{
    return emit_cvtf_d_x(code, UINT32_C(0x9E630000), "ucvtf", dd, xn);
}

/* fcvtzs/fcvtzu xd, dn: double to 64-bit integer, round toward zero. */
static int emit_fcvt_x_d(A64Code *code, uint32_t base, const char *mn,
                         A64Reg xd, A64DReg dn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, x;
    int rc = enc_d(dn, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(xd, &x);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = base | (d << 5) | x;
    return emit_insn(code, word, "%s %s, %s", mn, a64_reg_name(xd),
                     a64_dreg_name(dn));
}

int a64_fcvtzs_x(A64Code *code, A64Reg xd, A64DReg dn)
{
    return emit_fcvt_x_d(code, UINT32_C(0x9E780000), "fcvtzs", xd, dn);
}

int a64_fcvtzu_x(A64Code *code, A64Reg xd, A64DReg dn)
{
    return emit_fcvt_x_d(code, UINT32_C(0x9E790000), "fcvtzu", xd, dn);
}

int a64_fcvt_d_from_s(A64Code *code, A64DReg dd, A64SReg sn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n;
    int rc = enc_d(dd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_s(sn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x1E22C000) | (n << 5) | d;
    return emit_insn(code, word, "fcvt %s, %s", a64_dreg_name(dd),
                     a64_sreg_name(sn));
}

int a64_fcvt_s_from_d(A64Code *code, A64SReg sd, A64DReg dn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n;
    int rc = enc_s(sd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_d(dn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x1E624000) | (n << 5) | d;
    return emit_insn(code, word, "fcvt %s, %s", a64_sreg_name(sd),
                     a64_dreg_name(dn));
}

/* ------------------------------------------------------------------ */
/* Memory                                                             */
/* ------------------------------------------------------------------ */

static int emit_ldst_imm(A64Code *code, int is_load, A64Reg rt, A64Reg rn,
                         uint32_t offset_bytes)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if ((offset_bytes % 8u) != 0u || offset_bytes > 32760u) {
        return A64_ERR_RANGE;
    }
    unsigned t, n;
    int rc = enc_x(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t base = is_load ? UINT32_C(0xF9400000) : UINT32_C(0xF9000000);
    uint32_t imm12 = offset_bytes / 8u;
    uint32_t word = base | (imm12 << 10) | (n << 5) | t;
    const char *mn = is_load ? "ldr" : "str";
    if (offset_bytes == 0u) {
        return emit_insn(code, word, "%s %s, [%s]", mn, a64_reg_name(rt),
                         a64_reg_name(rn));
    }
    return emit_insn(code, word, "%s %s, [%s, #%u]", mn, a64_reg_name(rt),
                     a64_reg_name(rn), offset_bytes);
}

int a64_ldr_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_imm(code, 1, rt, rn, offset_bytes);
}

int a64_str_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_imm(code, 0, rt, rn, offset_bytes);
}

/* Narrow load/store with an unsigned offset scaled by `size` (1 or 4). */
static int emit_ldst_narrow(A64Code *code, const char *mn, uint32_t base,
                            uint32_t size, int x_dest, A64Reg rt, A64Reg rn,
                            uint32_t offset_bytes)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if ((offset_bytes % size) != 0u || offset_bytes / size > 4095u) {
        return A64_ERR_RANGE;
    }
    unsigned t, n;
    int rc = enc_x(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    char reg[8];
    if (t == 31u) {
        (void)snprintf(reg, sizeof(reg), "%s", x_dest ? "xzr" : "wzr");
    } else {
        (void)snprintf(reg, sizeof(reg), "%c%u", x_dest ? 'x' : 'w',
                       t & 31u);
    }
    uint32_t word = base | ((offset_bytes / size) << 10) | (n << 5) | t;
    if (offset_bytes == 0u) {
        return emit_insn(code, word, "%s %s, [%s]", mn, reg,
                         a64_reg_name(rn));
    }
    return emit_insn(code, word, "%s %s, [%s, #%u]", mn, reg,
                     a64_reg_name(rn), offset_bytes);
}

int a64_ldrsw_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "ldrsw", UINT32_C(0xB9800000), 4u, 1, rt,
                            rn, offset_bytes);
}

int a64_ldr_w_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "ldr", UINT32_C(0xB9400000), 4u, 0, rt, rn,
                            offset_bytes);
}

int a64_str_w_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "str", UINT32_C(0xB9000000), 4u, 0, rt, rn,
                            offset_bytes);
}

int a64_ldrb_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "ldrb", UINT32_C(0x39400000), 1u, 0, rt, rn,
                            offset_bytes);
}

int a64_ldrsb_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "ldrsb", UINT32_C(0x39800000), 1u, 1, rt, rn,
                            offset_bytes);
}

int a64_strb_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "strb", UINT32_C(0x39000000), 1u, 0, rt, rn,
                            offset_bytes);
}

int a64_ldrh_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "ldrh", UINT32_C(0x79400000), 2u, 0, rt, rn,
                            offset_bytes);
}

int a64_ldrsh_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "ldrsh", UINT32_C(0x79800000), 2u, 1, rt, rn,
                            offset_bytes);
}

int a64_strh_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_narrow(code, "strh", UINT32_C(0x79000000), 2u, 0, rt, rn,
                            offset_bytes);
}

static int emit_ldst_unscaled(A64Code *code, int is_load, const char *mn,
                              uint32_t base, A64Reg rt, A64Reg rn,
                              int32_t offset_bytes)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if (offset_bytes < -256 || offset_bytes > 255) {
        return A64_ERR_RANGE;
    }
    unsigned t, n;
    int rc = enc_x(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    (void)is_load;
    uint32_t imm9 = (uint32_t)offset_bytes & UINT32_C(0x1ff);
    uint32_t word = base | (imm9 << 12) | (n << 5) | t;
    return emit_insn(code, word, "%s %s, [%s, #%d]", mn, a64_reg_name(rt),
                     a64_reg_name(rn), (int)offset_bytes);
}

int a64_ldur(A64Code *code, A64Reg rt, A64Reg rn, int32_t offset_bytes)
{
    return emit_ldst_unscaled(code, 1, "ldur", UINT32_C(0xF8400000), rt, rn,
                              offset_bytes);
}

int a64_stur(A64Code *code, A64Reg rt, A64Reg rn, int32_t offset_bytes)
{
    return emit_ldst_unscaled(code, 0, "stur", UINT32_C(0xF8000000), rt, rn,
                              offset_bytes);
}

/* ldr/str dt, [xn, #offset] (64-bit scalar FP, unsigned offset scaled by 8). */
static int emit_ldst_d_imm(A64Code *code, int is_load, A64DReg rt, A64Reg rn,
                           uint32_t offset_bytes)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if ((offset_bytes % 8u) != 0u || offset_bytes > 32760u) {
        return A64_ERR_RANGE;
    }
    unsigned t, n;
    int rc = enc_d(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t base = is_load ? UINT32_C(0xFD400000) : UINT32_C(0xFD000000);
    uint32_t imm12 = offset_bytes / 8u;
    uint32_t word = base | (imm12 << 10) | (n << 5) | t;
    const char *mn = is_load ? "ldr" : "str";
    if (offset_bytes == 0u) {
        return emit_insn(code, word, "%s %s, [%s]", mn, a64_dreg_name(rt),
                         a64_reg_name(rn));
    }
    return emit_insn(code, word, "%s %s, [%s, #%u]", mn, a64_dreg_name(rt),
                     a64_reg_name(rn), offset_bytes);
}

int a64_ldr_d_imm(A64Code *code, A64DReg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_d_imm(code, 1, rt, rn, offset_bytes);
}

int a64_str_d_imm(A64Code *code, A64DReg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_d_imm(code, 0, rt, rn, offset_bytes);
}

/* ldr/str qt, [xn, #offset] (128-bit vector, unsigned offset scaled by 16). */
static int emit_ldst_q_imm(A64Code *code, int is_load, A64VReg rt, A64Reg rn,
                           uint32_t offset_bytes)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if ((offset_bytes % 16u) != 0u || offset_bytes > 65520u) {
        return A64_ERR_RANGE;
    }
    unsigned t, n;
    int rc = enc_v(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t base = is_load ? UINT32_C(0x3DC00000) : UINT32_C(0x3D800000);
    uint32_t imm12 = offset_bytes / 16u;
    uint32_t word = base | (imm12 << 10) | (n << 5) | t;
    const char *mn = is_load ? "ldr" : "str";
    if (offset_bytes == 0u) {
        return emit_insn(code, word, "%s q%u, [%s]", mn, t,
                         a64_reg_name(rn));
    }
    return emit_insn(code, word, "%s q%u, [%s, #%u]", mn, t,
                     a64_reg_name(rn), offset_bytes);
}

int a64_ldr_q_imm(A64Code *code, A64VReg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_q_imm(code, 1, rt, rn, offset_bytes);
}

int a64_str_q_imm(A64Code *code, A64VReg rt, A64Reg rn, uint32_t offset_bytes)
{
    return emit_ldst_q_imm(code, 0, rt, rn, offset_bytes);
}

/* ldur/stur dt, [xn, #simm9] (64-bit scalar FP, unscaled signed offset). */
static int emit_ldst_d_unscaled(A64Code *code, int is_load, const char *mn,
                                uint32_t base, A64DReg rt, A64Reg rn,
                                int32_t offset_bytes)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if (offset_bytes < -256 || offset_bytes > 255) {
        return A64_ERR_RANGE;
    }
    unsigned t, n;
    int rc = enc_d(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    (void)is_load;
    uint32_t imm9 = (uint32_t)offset_bytes & UINT32_C(0x1ff);
    uint32_t word = base | (imm9 << 12) | (n << 5) | t;
    return emit_insn(code, word, "%s %s, [%s, #%d]", mn, a64_dreg_name(rt),
                     a64_reg_name(rn), (int)offset_bytes);
}

int a64_ldur_d(A64Code *code, A64DReg rt, A64Reg rn, int32_t offset_bytes)
{
    return emit_ldst_d_unscaled(code, 1, "ldur", UINT32_C(0xFC400000), rt,
                                rn, offset_bytes);
}

int a64_stur_d(A64Code *code, A64DReg rt, A64Reg rn, int32_t offset_bytes)
{
    return emit_ldst_d_unscaled(code, 0, "stur", UINT32_C(0xFC000000), rt,
                                rn, offset_bytes);
}

static int emit_ldst_pair(A64Code *code, int is_load, int mode, A64Reg rt,
                          A64Reg rt2, A64Reg rn, int32_t offset_bytes)
{
    /* mode: 0 signed offset, 1 pre-index, 2 post-index */
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    if ((offset_bytes % 8) != 0 || offset_bytes < -512 || offset_bytes > 504) {
        return A64_ERR_RANGE;
    }
    unsigned t, t2, n;
    int rc = enc_x(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_x(rt2, &t2);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t base;
    if (is_load) {
        base = (mode == 0) ? UINT32_C(0xA9400000)
                           : (mode == 1 ? UINT32_C(0xA9C00000)
                                        : UINT32_C(0xA8C00000));
    } else {
        base = (mode == 0) ? UINT32_C(0xA9000000)
                           : (mode == 1 ? UINT32_C(0xA9800000)
                                        : UINT32_C(0xA8800000));
    }
    uint32_t imm7 = (uint32_t)(offset_bytes / 8) & UINT32_C(0x7f);
    uint32_t word = base | (imm7 << 15) | (t2 << 10) | (n << 5) | t;
    const char *mn = is_load ? "ldp" : "stp";
    if (mode == 0) {
        if (offset_bytes == 0) {
            return emit_insn(code, word, "%s %s, %s, [%s]", mn,
                             a64_reg_name(rt), a64_reg_name(rt2),
                             a64_reg_name(rn));
        }
        return emit_insn(code, word, "%s %s, %s, [%s, #%d]", mn,
                         a64_reg_name(rt), a64_reg_name(rt2),
                         a64_reg_name(rn), (int)offset_bytes);
    }
    if (mode == 1) {
        return emit_insn(code, word, "%s %s, %s, [%s, #%d]!", mn,
                         a64_reg_name(rt), a64_reg_name(rt2),
                         a64_reg_name(rn), (int)offset_bytes);
    }
    return emit_insn(code, word, "%s %s, %s, [%s], #%d", mn,
                     a64_reg_name(rt), a64_reg_name(rt2), a64_reg_name(rn),
                     (int)offset_bytes);
}

int a64_ldp(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
            int32_t offset_bytes)
{
    return emit_ldst_pair(code, 1, 0, rt, rt2, rn, offset_bytes);
}

int a64_stp(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
            int32_t offset_bytes)
{
    return emit_ldst_pair(code, 0, 0, rt, rt2, rn, offset_bytes);
}

int a64_ldp_pre(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
                int32_t offset_bytes)
{
    return emit_ldst_pair(code, 1, 1, rt, rt2, rn, offset_bytes);
}

int a64_stp_pre(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
                int32_t offset_bytes)
{
    return emit_ldst_pair(code, 0, 1, rt, rt2, rn, offset_bytes);
}

int a64_ldp_post(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
                 int32_t offset_bytes)
{
    return emit_ldst_pair(code, 1, 2, rt, rt2, rn, offset_bytes);
}

int a64_stp_post(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
                 int32_t offset_bytes)
{
    return emit_ldst_pair(code, 0, 2, rt, rt2, rn, offset_bytes);
}

/* ------------------------------------------------------------------ */
/* PC-relative and load/store low-12 fixups                           */
/* ------------------------------------------------------------------ */

int a64_adrp_label(A64Code *code, A64Reg rd, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    unsigned d;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    size_t off = code->code_len;
    uint32_t word = UINT32_C(0x90000000) | d;
    rc = emit_insn(code, word, "adrp %s, .L%u", a64_reg_name(rd),
                   (unsigned)label);
    if (rc != A64_OK) {
        return rc;
    }
    return a64_fixup_label(code, off, A64_FIXUP_ADRP, label, 0);
}

int a64_adrp_symbol(A64Code *code, A64Reg rd, const char *symbol)
{
    if (code == NULL || symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    unsigned d;
    int rc = enc_x(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    size_t off = code->code_len;
    uint32_t word = UINT32_C(0x90000000) | d;
    rc = emit_insn(code, word, "adrp %s, %s", a64_reg_name(rd), symbol);
    if (rc != A64_OK) {
        return rc;
    }
    return a64_fixup_symbol(code, off, A64_FIXUP_ADRP, symbol, 0);
}

static int emit_add_lo12(A64Code *code, A64Reg rd, A64Reg rn, A64FixupKind kind,
                         A64Label label, const char *symbol)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned d, n;
    int rc = enc_sp(rd, &d);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    size_t off = code->code_len;
    uint32_t word = UINT32_C(0x91000000) | (n << 5) | d;
    if (symbol != NULL) {
        rc = emit_insn(code, word, "add %s, %s, :lo12:%s", a64_reg_name(rd),
                       a64_reg_name(rn), symbol);
    } else {
        rc = emit_insn(code, word, "add %s, %s, :lo12:.L%u", a64_reg_name(rd),
                       a64_reg_name(rn), (unsigned)label);
    }
    if (rc != A64_OK) {
        return rc;
    }
    if (symbol != NULL) {
        return a64_fixup_symbol(code, off, kind, symbol, 0);
    }
    return a64_fixup_label(code, off, kind, label, 0);
}

int a64_add_lo12_label(A64Code *code, A64Reg rd, A64Reg rn, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_add_lo12(code, rd, rn, A64_FIXUP_ADD_LO12, label, NULL);
}

int a64_add_lo12_symbol(A64Code *code, A64Reg rd, A64Reg rn,
                        const char *symbol)
{
    if (code == NULL || symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_add_lo12(code, rd, rn, A64_FIXUP_ADD_LO12, A64_NO_LABEL,
                         symbol);
}

int a64_adrp_add_label(A64Code *code, A64Reg rd, A64Label label)
{
    int rc = a64_adrp_label(code, rd, label);
    if (rc != A64_OK) {
        return rc;
    }
    return a64_add_lo12_label(code, rd, rd, label);
}

int a64_adrp_add_symbol(A64Code *code, A64Reg rd, const char *symbol)
{
    int rc = a64_adrp_symbol(code, rd, symbol);
    if (rc != A64_OK) {
        return rc;
    }
    return a64_add_lo12_symbol(code, rd, rd, symbol);
}

static int emit_ldst_lo12(A64Code *code, int is_load, A64Reg rt, A64Reg rn,
                          A64Label label, const char *symbol)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned t, n;
    int rc = enc_x(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    rc = enc_sp(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    size_t off = code->code_len;
    uint32_t base = is_load ? UINT32_C(0xF9400000) : UINT32_C(0xF9000000);
    uint32_t word = base | (n << 5) | t;
    const char *mn = is_load ? "ldr" : "str";
    if (symbol != NULL) {
        rc = emit_insn(code, word, "%s %s, [%s, :lo12:%s]", mn,
                       a64_reg_name(rt), a64_reg_name(rn), symbol);
    } else {
        rc = emit_insn(code, word, "%s %s, [%s, :lo12:.L%u]", mn,
                       a64_reg_name(rt), a64_reg_name(rn), (unsigned)label);
    }
    if (rc != A64_OK) {
        return rc;
    }
    if (symbol != NULL) {
        return a64_fixup_symbol(code, off, A64_FIXUP_LDST64_LO12, symbol, 0);
    }
    return a64_fixup_label(code, off, A64_FIXUP_LDST64_LO12, label, 0);
}

int a64_ldr_lo12_label(A64Code *code, A64Reg rt, A64Reg rn, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_ldst_lo12(code, 1, rt, rn, label, NULL);
}

int a64_ldr_lo12_symbol(A64Code *code, A64Reg rt, A64Reg rn,
                        const char *symbol)
{
    if (code == NULL || symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_ldst_lo12(code, 1, rt, rn, A64_NO_LABEL, symbol);
}

int a64_str_lo12_label(A64Code *code, A64Reg rt, A64Reg rn, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_ldst_lo12(code, 0, rt, rn, label, NULL);
}

int a64_str_lo12_symbol(A64Code *code, A64Reg rt, A64Reg rn,
                        const char *symbol)
{
    if (code == NULL || symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_ldst_lo12(code, 0, rt, rn, A64_NO_LABEL, symbol);
}

/* ------------------------------------------------------------------ */
/* Branches and control flow                                          */
/* ------------------------------------------------------------------ */

static int emit_branch26(A64Code *code, int is_call, A64Label label,
                         const char *symbol)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    uint32_t base = is_call ? UINT32_C(0x94000000) : UINT32_C(0x14000000);
    A64FixupKind kind = is_call ? A64_FIXUP_BL26 : A64_FIXUP_B26;
    const char *mn = is_call ? "bl" : "b";
    size_t off = code->code_len;
    int rc;
    if (symbol != NULL) {
        rc = emit_insn(code, base, "%s %s", mn, symbol);
    } else {
        rc = emit_insn(code, base, "%s .L%u", mn, (unsigned)label);
    }
    if (rc != A64_OK) {
        return rc;
    }
    if (symbol != NULL) {
        return a64_fixup_symbol(code, off, kind, symbol, 0);
    }
    return a64_fixup_label(code, off, kind, label, 0);
}

int a64_b_label(A64Code *code, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_branch26(code, 0, label, NULL);
}

int a64_b_symbol(A64Code *code, const char *symbol)
{
    if (symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_branch26(code, 0, A64_NO_LABEL, symbol);
}

int a64_bl_label(A64Code *code, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_branch26(code, 1, label, NULL);
}

int a64_bl_symbol(A64Code *code, const char *symbol)
{
    if (symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_branch26(code, 1, A64_NO_LABEL, symbol);
}

static int emit_bcond(A64Code *code, A64Cond cond, A64Label label,
                      const char *symbol)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned c;
    int rc = valid_cond(cond, &c);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0x54000000) | c;
    size_t off = code->code_len;
    if (symbol != NULL) {
        rc = emit_insn(code, word, "b.%s %s", a64_cond_name(cond), symbol);
    } else {
        rc = emit_insn(code, word, "b.%s .L%u", a64_cond_name(cond),
                       (unsigned)label);
    }
    if (rc != A64_OK) {
        return rc;
    }
    if (symbol != NULL) {
        return a64_fixup_symbol(code, off, A64_FIXUP_B19, symbol, 0);
    }
    return a64_fixup_label(code, off, A64_FIXUP_B19, label, 0);
}

int a64_b_cond_label(A64Code *code, A64Cond cond, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_bcond(code, cond, label, NULL);
}

int a64_b_cond_symbol(A64Code *code, A64Cond cond, const char *symbol)
{
    if (symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_bcond(code, cond, A64_NO_LABEL, symbol);
}

static int emit_cb(A64Code *code, int nonzero, A64Reg rt, A64Label label,
                   const char *symbol)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned t;
    int rc = enc_x(rt, &t);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t base = nonzero ? UINT32_C(0xB5000000) : UINT32_C(0xB4000000);
    uint32_t word = base | t;
    const char *mn = nonzero ? "cbnz" : "cbz";
    size_t off = code->code_len;
    if (symbol != NULL) {
        rc = emit_insn(code, word, "%s %s, %s", mn, a64_reg_name(rt), symbol);
    } else {
        rc = emit_insn(code, word, "%s %s, .L%u", mn, a64_reg_name(rt),
                       (unsigned)label);
    }
    if (rc != A64_OK) {
        return rc;
    }
    if (symbol != NULL) {
        return a64_fixup_symbol(code, off, A64_FIXUP_B19, symbol, 0);
    }
    return a64_fixup_label(code, off, A64_FIXUP_B19, label, 0);
}

int a64_cbz_label(A64Code *code, A64Reg rt, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_cb(code, 0, rt, label, NULL);
}

int a64_cbnz_label(A64Code *code, A64Reg rt, A64Label label)
{
    if (code == NULL || (size_t)label >= code->label_count) {
        return A64_ERR_BAD_LABEL;
    }
    return emit_cb(code, 1, rt, label, NULL);
}

int a64_cbz_symbol(A64Code *code, A64Reg rt, const char *symbol)
{
    if (symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_cb(code, 0, rt, A64_NO_LABEL, symbol);
}

int a64_cbnz_symbol(A64Code *code, A64Reg rt, const char *symbol)
{
    if (symbol == NULL || symbol[0] == '\0') {
        return A64_ERR_INVALID;
    }
    return emit_cb(code, 1, rt, A64_NO_LABEL, symbol);
}

int a64_br(A64Code *code, A64Reg rn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned n;
    int rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0xD61F0000) | (n << 5);
    return emit_insn(code, word, "br %s", a64_reg_name(rn));
}

int a64_blr(A64Code *code, A64Reg rn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned n;
    int rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0xD63F0000) | (n << 5);
    return emit_insn(code, word, "blr %s", a64_reg_name(rn));
}

int a64_ret(A64Code *code)
{
    return emit_insn(code, UINT32_C(0xD65F03C0), "ret");
}

int a64_ret_reg(A64Code *code, A64Reg rn)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    unsigned n;
    int rc = enc_x(rn, &n);
    if (rc != A64_OK) {
        return rc;
    }
    uint32_t word = UINT32_C(0xD65F0000) | (n << 5);
    return emit_insn(code, word, "ret %s", a64_reg_name(rn));
}

int a64_svc(A64Code *code, uint16_t imm16)
{
    if (code == NULL) {
        return A64_ERR_INVALID;
    }
    uint32_t word = UINT32_C(0xD4000001) | ((uint32_t)imm16 << 5);
    return emit_insn(code, word, "svc #0x%x", (unsigned)imm16);
}

int a64_nop(A64Code *code)
{
    return emit_insn(code, UINT32_C(0xD503201F), "nop");
}

/* ------------------------------------------------------------------ */
/* Deterministic GAS-style assembly renderer                          */
/* ------------------------------------------------------------------ */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static int sb_reserve(StrBuf *sb, size_t need)
{
    if (need <= sb->cap) {
        return A64_OK;
    }
    size_t cap = sb->cap ? sb->cap : 256u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            return A64_ERR_TOO_LARGE;
        }
        cap *= 2u;
    }
    char *p = (char *)realloc(sb->data, cap);
    if (p == NULL) {
        return A64_ERR_NOMEM;
    }
    sb->data = p;
    sb->cap = cap;
    return A64_OK;
}

static int sb_append(StrBuf *sb, const char *s, size_t n)
{
    if (n == 0u) {
        return A64_OK;
    }
    if (n > SIZE_MAX - sb->len - 1u) {
        return A64_ERR_TOO_LARGE;
    }
    int rc = sb_reserve(sb, sb->len + n + 1u);
    if (rc != A64_OK) {
        return rc;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return A64_OK;
}

static int sb_puts(StrBuf *sb, const char *s)
{
    return sb_append(sb, s, strlen(s));
}

static int sb_put_label(StrBuf *sb, A64Label label)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof tmp, ".L%u:\n", (unsigned)label);
    if (n < 0 || (size_t)n >= sizeof tmp) {
        return A64_ERR_TOO_LARGE;
    }
    return sb_append(sb, tmp, (size_t)n);
}

typedef struct {
    size_t offset;
    A64Label id;
} LabelRef;

char *a64_render_asm(const A64Code *code)
{
    if (code == NULL) {
        return NULL;
    }
    size_t bound_count = 0u;
    for (size_t i = 0u; i < code->label_count; i++) {
        if (code->labels[i].bound) {
            bound_count++;
        }
    }
    LabelRef *refs = NULL;
    if (bound_count > 0u) {
        if (bound_count > SIZE_MAX / sizeof(LabelRef)) {
            return NULL;
        }
        refs = (LabelRef *)malloc(bound_count * sizeof(LabelRef));
        if (refs == NULL) {
            return NULL;
        }
        size_t k = 0u;
        for (size_t i = 0u; i < code->label_count; i++) {
            if (code->labels[i].bound) {
                refs[k].offset = code->labels[i].offset;
                refs[k].id = (A64Label)i;
                k++;
            }
        }
        /* Insertion sort by (offset, label id): stable and deterministic. */
        for (size_t i = 1u; i < bound_count; i++) {
            LabelRef key = refs[i];
            size_t j = i;
            while (j > 0u &&
                   (refs[j - 1u].offset > key.offset ||
                    (refs[j - 1u].offset == key.offset &&
                     refs[j - 1u].id > key.id))) {
                refs[j] = refs[j - 1u];
                j--;
            }
            refs[j] = key;
        }
    }
    StrBuf sb;
    memset(&sb, 0, sizeof sb);
    int rc = sb_puts(&sb, ".text\n");
    size_t next_ref = 0u;
    for (size_t i = 0u; rc == A64_OK && i < code->line_count; i++) {
        size_t off = code->lines[i].offset;
        while (next_ref < bound_count && refs[next_ref].offset <= off) {
            rc = sb_put_label(&sb, refs[next_ref].id);
            next_ref++;
            if (rc != A64_OK) {
                break;
            }
        }
        if (rc != A64_OK) {
            break;
        }
        rc = sb_append(&sb, "\t", 1u);
        if (rc == A64_OK) {
            rc = sb_puts(&sb, code->lines[i].text);
        }
        if (rc == A64_OK) {
            rc = sb_append(&sb, "\n", 1u);
        }
    }
    while (rc == A64_OK && next_ref < bound_count) {
        rc = sb_put_label(&sb, refs[next_ref].id);
        next_ref++;
    }
    free(refs);
    if (rc != A64_OK) {
        free(sb.data);
        return NULL;
    }
    if (sb.data == NULL) {
        sb.data = dup_cstr(".text\n");
    }
    return sb.data;
}

void a64_asm_free(char *text)
{
    free(text);
}

/* ------------------------------------------------------------------ */
/* ELF output buffer                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} OutBuf;

static int out_reserve(OutBuf *b, size_t need)
{
    if (need <= b->cap) {
        return A64_OK;
    }
    size_t cap = b->cap ? b->cap : 256u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            return A64_ERR_TOO_LARGE;
        }
        cap *= 2u;
    }
    uint8_t *p = (uint8_t *)realloc(b->data, cap);
    if (p == NULL) {
        return A64_ERR_NOMEM;
    }
    b->data = p;
    b->cap = cap;
    return A64_OK;
}

static int out_put(OutBuf *b, const void *src, size_t n)
{
    if (n == 0u) {
        return A64_OK;
    }
    if (n > SIZE_MAX - b->len) {
        return A64_ERR_TOO_LARGE;
    }
    int rc = out_reserve(b, b->len + n);
    if (rc != A64_OK) {
        return rc;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return A64_OK;
}

static int out_put_zero(OutBuf *b, size_t n)
{
    if (n == 0u) {
        return A64_OK;
    }
    if (n > SIZE_MAX - b->len) {
        return A64_ERR_TOO_LARGE;
    }
    int rc = out_reserve(b, b->len + n);
    if (rc != A64_OK) {
        return rc;
    }
    memset(b->data + b->len, 0, n);
    b->len += n;
    return A64_OK;
}

static int out_pad_to(OutBuf *b, size_t offset)
{
    if (offset < b->len) {
        return A64_ERR_TOO_LARGE;
    }
    return out_put_zero(b, offset - b->len);
}

static int out_put_u8(OutBuf *b, uint8_t v)
{
    return out_put(b, &v, 1u);
}

static int out_put_u16(OutBuf *b, uint16_t v)
{
    uint8_t bytes[2];
    bytes[0] = (uint8_t)(v & UINT16_C(0xff));
    bytes[1] = (uint8_t)((v >> 8) & UINT16_C(0xff));
    return out_put(b, bytes, sizeof bytes);
}

static int out_put_u32(OutBuf *b, uint32_t v)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)(v & UINT32_C(0xff));
    bytes[1] = (uint8_t)((v >> 8) & UINT32_C(0xff));
    bytes[2] = (uint8_t)((v >> 16) & UINT32_C(0xff));
    bytes[3] = (uint8_t)((v >> 24) & UINT32_C(0xff));
    return out_put(b, bytes, sizeof bytes);
}

static int out_put_u64(OutBuf *b, uint64_t v)
{
    uint8_t bytes[8];
    for (unsigned i = 0u; i < 8u; i++) {
        bytes[i] = (uint8_t)((v >> (8u * i)) & UINT64_C(0xff));
    }
    return out_put(b, bytes, sizeof bytes);
}

static uint32_t load_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & UINT32_C(0xff));
    p[1] = (uint8_t)((v >> 8) & UINT32_C(0xff));
    p[2] = (uint8_t)((v >> 16) & UINT32_C(0xff));
    p[3] = (uint8_t)((v >> 24) & UINT32_C(0xff));
}

static int align_up_size(size_t value, size_t align, size_t *out)
{
    if (align == 0u || (align & (align - 1u)) != 0u) {
        return A64_ERR_INVALID;
    }
    size_t rem = value % align;
    if (rem == 0u) {
        *out = value;
        return A64_OK;
    }
    size_t add = align - rem;
    if (value > SIZE_MAX - add) {
        return A64_ERR_TOO_LARGE;
    }
    *out = value + add;
    return A64_OK;
}

/* ------------------------------------------------------------------ */
/* Fixup application and ELF relocation mapping                       */
/* ------------------------------------------------------------------ */

static int apply_fixup(uint8_t *text, size_t text_len, size_t offset,
                       A64FixupKind kind, uint64_t target, uint64_t pc,
                       int64_t addend)
{
    if (offset > text_len || text_len - offset < 4u || (offset % 4u) != 0u) {
        return A64_ERR_BAD_FIXUP;
    }
    if (!fixup_kind_valid(kind)) {
        return A64_ERR_BAD_FIXUP;
    }
    uint32_t word = load_u32_le(text + offset);
    uint64_t value = target + (uint64_t)addend;
    switch (kind) {
    case A64_FIXUP_B26:
    case A64_FIXUP_BL26: {
        int64_t disp = (int64_t)(value - pc);
        if ((disp % 4) != 0) {
            return A64_ERR_RANGE;
        }
        int64_t words = disp / 4;
        if (words < -INT64_C(33554432) || words > INT64_C(33554431)) {
            return A64_ERR_RANGE;
        }
        uint32_t imm = (uint32_t)words & UINT32_C(0x03ffffff);
        word = (word & ~UINT32_C(0x03ffffff)) | imm;
        break;
    }
    case A64_FIXUP_B19: {
        int64_t disp = (int64_t)(value - pc);
        if ((disp % 4) != 0) {
            return A64_ERR_RANGE;
        }
        int64_t words = disp / 4;
        if (words < -INT64_C(262144) || words > INT64_C(262143)) {
            return A64_ERR_RANGE;
        }
        uint32_t imm = ((uint32_t)words & UINT32_C(0x7ffff)) << 5;
        word = (word & ~UINT32_C(0x00ffffe0)) | imm;
        break;
    }
    case A64_FIXUP_ADRP: {
        uint64_t target_page = value & ~UINT64_C(0xfff);
        uint64_t pc_page = pc & ~UINT64_C(0xfff);
        int64_t delta = (int64_t)target_page - (int64_t)pc_page;
        int64_t pages = delta / INT64_C(4096);
        if (pages < -INT64_C(1048576) || pages > INT64_C(1048575)) {
            return A64_ERR_RANGE;
        }
        uint32_t u = (uint32_t)pages & UINT32_C(0x1fffff);
        uint32_t immlo = (u & UINT32_C(3)) << 29;
        uint32_t immhi = ((u >> 2) & UINT32_C(0x7ffff)) << 5;
        word = (word & ~UINT32_C(0x60ffffe0)) | immlo | immhi;
        break;
    }
    case A64_FIXUP_ADD_LO12: {
        uint32_t imm12 = (uint32_t)(value & UINT64_C(0xfff)) << 10;
        word = (word & ~UINT32_C(0x003ffc00)) | imm12;
        break;
    }
    case A64_FIXUP_LDST64_LO12: {
        if ((value & UINT64_C(7)) != 0u) {
            return A64_ERR_RANGE;
        }
        uint32_t imm12 = (uint32_t)((value >> 3) & UINT64_C(0x1ff)) << 10;
        word = (word & ~UINT32_C(0x003ffc00)) | imm12;
        break;
    }
    case A64_FIXUP_MOVW_G0:
    case A64_FIXUP_MOVW_G1:
    case A64_FIXUP_MOVW_G2:
    case A64_FIXUP_MOVW_G3: {
        unsigned group = (unsigned)kind - (unsigned)A64_FIXUP_MOVW_G0;
        uint32_t imm16 =
            (uint32_t)((value >> (16u * group)) & UINT64_C(0xffff));
        word = (word & ~UINT32_C(0x001fffe0)) | (imm16 << 5);
        break;
    }
    default:
        return A64_ERR_BAD_FIXUP;
    }
    store_u32_le(text + offset, word);
    return A64_OK;
}

static int reloc_type_for_fixup(A64FixupKind kind, uint32_t *out)
{
    switch (kind) {
    case A64_FIXUP_B26:
        *out = 282u; /* R_AARCH64_JUMP26 */
        return A64_OK;
    case A64_FIXUP_BL26:
        *out = 283u; /* R_AARCH64_CALL26 */
        return A64_OK;
    case A64_FIXUP_B19:
        *out = 280u; /* R_AARCH64_CONDBR19 */
        return A64_OK;
    case A64_FIXUP_ADRP:
        *out = 275u; /* R_AARCH64_ADR_PREL_PG_HI21 */
        return A64_OK;
    case A64_FIXUP_ADD_LO12:
        *out = 277u; /* R_AARCH64_ADD_ABS_LO12_NC */
        return A64_OK;
    case A64_FIXUP_LDST64_LO12:
        *out = 286u; /* R_AARCH64_LDST64_ABS_LO12_NC */
        return A64_OK;
    case A64_FIXUP_MOVW_G0:
        *out = 264u; /* R_AARCH64_MOVW_UABS_G0_NC */
        return A64_OK;
    case A64_FIXUP_MOVW_G1:
        *out = 266u; /* R_AARCH64_MOVW_UABS_G1_NC */
        return A64_OK;
    case A64_FIXUP_MOVW_G2:
        *out = 268u; /* R_AARCH64_MOVW_UABS_G2_NC */
        return A64_OK;
    case A64_FIXUP_MOVW_G3:
        *out = 269u; /* R_AARCH64_MOVW_UABS_G3 */
        return A64_OK;
    default:
        return A64_ERR_BAD_FIXUP;
    }
}

/* ------------------------------------------------------------------ */
/* Symbol validation and lookup                                       */
/* ------------------------------------------------------------------ */

static int validate_symbols(const A64Symbol *symbols, size_t count,
                            size_t text_len, size_t data_len, size_t bss_size)
{
    if (count > 0u && symbols == NULL) {
        return A64_ERR_INVALID;
    }
    for (size_t i = 0u; i < count; i++) {
        const A64Symbol *s = &symbols[i];
        if (s->name == NULL || s->name[0] == '\0') {
            return A64_ERR_BAD_SYMBOL;
        }
        if ((unsigned)s->binding > (unsigned)A64_BIND_WEAK ||
            (unsigned)s->type > (unsigned)A64_TYPE_FUNC) {
            return A64_ERR_BAD_SYMBOL;
        }
        if (s->section == A64_SEC_TEXT) {
            if (s->value > (uint64_t)text_len ||
                s->size > (uint64_t)text_len - s->value) {
                return A64_ERR_BAD_SYMBOL;
            }
        } else if (s->section == A64_SEC_DATA) {
            if (s->value > (uint64_t)data_len ||
                s->size > (uint64_t)data_len - s->value) {
                return A64_ERR_BAD_SYMBOL;
            }
        } else if (s->section == A64_SEC_BSS) {
            if (s->value > (uint64_t)bss_size ||
                s->size > (uint64_t)bss_size - s->value) {
                return A64_ERR_BAD_SYMBOL;
            }
        } else if (s->section == A64_SEC_UNDEF) {
            if (s->value != 0u) {
                return A64_ERR_BAD_SYMBOL;
            }
        } else if (s->section != A64_SEC_ABS) {
            return A64_ERR_BAD_SYMBOL;
        }
        for (size_t j = 0u; j < i; j++) {
            if (strcmp(symbols[j].name, s->name) == 0) {
                return A64_ERR_BAD_SYMBOL;
            }
        }
    }
    return A64_OK;
}

static int find_symbol(const A64Symbol *symbols, size_t count,
                       const char *name, size_t *out_index)
{
    for (size_t i = 0u; i < count; i++) {
        if (strcmp(symbols[i].name, name) == 0) {
            *out_index = i;
            return A64_OK;
        }
    }
    return A64_ERR_BAD_SYMBOL;
}

/* ------------------------------------------------------------------ */
/* ELF64 header/section helpers                                       */
/* ------------------------------------------------------------------ */

static int put_ehdr(OutBuf *b, uint16_t e_type, uint64_t e_entry,
                    uint64_t e_phoff, uint64_t e_shoff, uint16_t e_phentsize,
                    uint16_t e_phnum, uint16_t e_shentsize, uint16_t e_shnum,
                    uint16_t e_shstrndx)
{
    static const uint8_t ident[16] = {
        0x7fu, 'E', 'L', 'F', 2u, 1u, 1u, 0u,
        0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    int rc = out_put(b, ident, sizeof ident);
    if (rc == A64_OK) rc = out_put_u16(b, e_type);
    if (rc == A64_OK) rc = out_put_u16(b, 183u); /* EM_AARCH64 */
    if (rc == A64_OK) rc = out_put_u32(b, 1u);   /* EV_CURRENT */
    if (rc == A64_OK) rc = out_put_u64(b, e_entry);
    if (rc == A64_OK) rc = out_put_u64(b, e_phoff);
    if (rc == A64_OK) rc = out_put_u64(b, e_shoff);
    if (rc == A64_OK) rc = out_put_u32(b, 0u); /* e_flags */
    if (rc == A64_OK) rc = out_put_u16(b, 64u); /* e_ehsize */
    if (rc == A64_OK) rc = out_put_u16(b, e_phentsize);
    if (rc == A64_OK) rc = out_put_u16(b, e_phnum);
    if (rc == A64_OK) rc = out_put_u16(b, e_shentsize);
    if (rc == A64_OK) rc = out_put_u16(b, e_shnum);
    if (rc == A64_OK) rc = out_put_u16(b, e_shstrndx);
    return rc;
}

static int put_phdr(OutBuf *b, uint32_t p_type, uint32_t p_flags,
                    uint64_t p_offset, uint64_t p_vaddr, uint64_t p_filesz,
                    uint64_t p_memsz, uint64_t p_align)
{
    int rc = out_put_u32(b, p_type);
    if (rc == A64_OK) rc = out_put_u32(b, p_flags);
    if (rc == A64_OK) rc = out_put_u64(b, p_offset);
    if (rc == A64_OK) rc = out_put_u64(b, p_vaddr);
    if (rc == A64_OK) rc = out_put_u64(b, p_vaddr); /* p_paddr */
    if (rc == A64_OK) rc = out_put_u64(b, p_filesz);
    if (rc == A64_OK) rc = out_put_u64(b, p_memsz);
    if (rc == A64_OK) rc = out_put_u64(b, p_align);
    return rc;
}

static int put_shdr_addr(OutBuf *b, uint32_t name, uint32_t type,
                         uint64_t flags, uint64_t addr, uint64_t offset,
                         uint64_t size, uint32_t link, uint32_t info,
                         uint64_t align, uint64_t entsize)
{
    int rc = out_put_u32(b, name);
    if (rc == A64_OK) rc = out_put_u32(b, type);
    if (rc == A64_OK) rc = out_put_u64(b, flags);
    if (rc == A64_OK) rc = out_put_u64(b, addr);
    if (rc == A64_OK) rc = out_put_u64(b, offset);
    if (rc == A64_OK) rc = out_put_u64(b, size);
    if (rc == A64_OK) rc = out_put_u32(b, link);
    if (rc == A64_OK) rc = out_put_u32(b, info);
    if (rc == A64_OK) rc = out_put_u64(b, align);
    if (rc == A64_OK) rc = out_put_u64(b, entsize);
    return rc;
}

static int put_shdr(OutBuf *b, uint32_t name, uint32_t type, uint64_t flags,
                    uint64_t offset, uint64_t size, uint32_t link,
                    uint32_t info, uint64_t align, uint64_t entsize)
{
    return put_shdr_addr(b, name, type, flags, 0u, offset, size, link, info,
                         align, entsize);
}

/* ------------------------------------------------------------------ */
/* Relocatable ELF64 object writer                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t offset;
    size_t sec; /* target output section (ELF section index) */
    uint32_t type;
    uint32_t sym;
    int64_t addend;
    size_t seq;
} RelocEntry;

static int reloc_cmp(const void *a, const void *b)
{
    const RelocEntry *ra = (const RelocEntry *)a;
    const RelocEntry *rb = (const RelocEntry *)b;
    if (ra->sec < rb->sec) {
        return -1;
    }
    if (ra->sec > rb->sec) {
        return 1;
    }
    if (ra->offset < rb->offset) {
        return -1;
    }
    if (ra->offset > rb->offset) {
        return 1;
    }
    if (ra->seq < rb->seq) {
        return -1;
    }
    if (ra->seq > rb->seq) {
        return 1;
    }
    return 0;
}

typedef struct {
    uint32_t name;
    uint8_t info;
    uint8_t other;
    uint16_t shndx;
    uint64_t value;
    uint64_t size;
} SymRec;

static int add_strtab(OutBuf *b, const char *s, uint32_t *out_off)
{
    *out_off = (uint32_t)b->len;
    return out_put(b, s, strlen(s) + 1u);
}

static int add_rela_strtab(OutBuf *b, const char *target, uint32_t *out_off)
{
    size_t n = strlen(target);
    if (n > SIZE_MAX - 8u) {
        return A64_ERR_TOO_LARGE;
    }
    char *buf = (char *)malloc(n + 8u);
    if (buf == NULL) {
        return A64_ERR_NOMEM;
    }
    if (target[0] == '.') {
        (void)snprintf(buf, n + 8u, ".rela%s", target);
    } else {
        (void)snprintf(buf, n + 8u, ".rela.%s", target);
    }
    int rc = add_strtab(b, buf, out_off);
    free(buf);
    return rc;
}

typedef struct {
    const char *name;
    size_t start;
    size_t end;
    uint64_t align;
    uint32_t elf_sec;
    size_t file_off;
    size_t rela_off;
    size_t rela_count;
    uint32_t sh_name;
    uint32_t rela_sh_name;
    int emit_rela;
} ObjTextSec;

typedef struct {
    const char *name;
    int writable;
    size_t off;
    size_t size;
    uint64_t align;
    uint32_t elf_sec;
    size_t file_off;
    size_t rela_off;
    size_t rela_count;
    uint32_t sh_name;
    uint32_t rela_sh_name;
    int emit_rela;
} ObjDataSec;

static int obj_align_valid(uint64_t align)
{
    if (align == 0u || align > (UINT64_C(1) << 24)) {
        return 0;
    }
    return (align & (align - 1u)) == 0u;
}

static int obj_text_sec_for_off(const ObjTextSec *ts, size_t n, size_t off,
                                size_t *out)
{
    for (size_t i = 0u; i < n; i++) {
        if (off >= ts[i].start && off < ts[i].end) {
            *out = i;
            return A64_OK;
        }
    }
    /* Empty or end-boundary label: pick the section ending at off. */
    for (size_t i = 0u; i < n; i++) {
        if (off == ts[i].end) {
            *out = i;
            return A64_OK;
        }
    }
    return A64_ERR_BAD_FIXUP;
}

static int obj_data_sec_for_range(const ObjDataSec *ds, size_t n,
                                  size_t off, size_t size, size_t *out)
{
    for (size_t i = 0u; i < n; i++) {
        if (off >= ds[i].off && off <= ds[i].off + ds[i].size &&
            size <= ds[i].off + ds[i].size - off) {
            if (size == 0u && off == ds[i].off + ds[i].size &&
                i + 1u < n && ds[i + 1u].off == off) {
                continue;
            }
            *out = i;
            return A64_OK;
        }
    }
    return A64_ERR_BAD_SYMBOL;
}

int a64_emit_object(const A64ObjectSpec *spec, uint8_t **out_buf,
                    size_t *out_len)
{
    if (out_buf == NULL || out_len == NULL) {
        return A64_ERR_INVALID;
    }
    *out_buf = NULL;
    *out_len = 0u;
    if (spec == NULL || spec->code == NULL) {
        return A64_ERR_INVALID;
    }
    if (spec->data_len > 0u && spec->data == NULL) {
        return A64_ERR_INVALID;
    }
    if (spec->debug_line_len > 0u && spec->debug_line == NULL) {
        return A64_ERR_INVALID;
    }
    if ((spec->debug_info_len > 0u && spec->debug_info == NULL) ||
        (spec->debug_abbrev_len > 0u && spec->debug_abbrev == NULL) ||
        (spec->debug_str_len > 0u && spec->debug_str == NULL) ||
        (spec->eh_frame_len > 0u && spec->eh_frame == NULL)) {
        return A64_ERR_INVALID;
    }
    if ((spec->text_section_count > 0u && spec->text_sections == NULL) ||
        (spec->data_section_count > 0u && spec->data_sections == NULL)) {
        return A64_ERR_INVALID;
    }
    const A64Code *code = spec->code;
    size_t text_len = code->code_len;
    int rc = validate_symbols(spec->symbols, spec->symbol_count, text_len,
                              spec->data_len, spec->bss_size);
    if (rc != A64_OK) {
        return rc;
    }
    if (spec->data_reloc_count > 0u && spec->data_relocs == NULL) {
        return A64_ERR_INVALID;
    }
    for (size_t i = 0u; i < spec->data_reloc_count; i++) {
        const A64DataReloc *dr = &spec->data_relocs[i];
        if (dr->offset > (uint64_t)spec->data_len ||
            (uint64_t)spec->data_len - dr->offset < 8u ||
            dr->symbol_index >= spec->symbol_count) {
            return A64_ERR_BAD_FIXUP;
        }
    }

    int split_mode = (spec->text_section_count > 0u ||
                      spec->data_section_count > 0u);
    size_t nT = 0u;
    ObjTextSec *tsec = NULL;
    if (spec->text_section_count > 0u) {
        nT = spec->text_section_count;
        if (nT > SIZE_MAX / sizeof(ObjTextSec)) {
            return A64_ERR_TOO_LARGE;
        }
        tsec = (ObjTextSec *)calloc(nT, sizeof(ObjTextSec));
        if (tsec == NULL) {
            return A64_ERR_NOMEM;
        }
        for (size_t i = 0u; i < nT; i++) {
            const A64TextSection *in = &spec->text_sections[i];
            uint64_t al = in->align == 0u ? 4u : in->align;
            if (in->name == NULL || in->name[0] == '\0' ||
                in->start > in->end || in->end > text_len ||
                !obj_align_valid(al) ||
                (i > 0u && in->start < tsec[i - 1u].end)) {
                free(tsec);
                return A64_ERR_INVALID;
            }
            tsec[i].name = in->name;
            tsec[i].start = in->start;
            tsec[i].end = in->end;
            tsec[i].align = al;
            tsec[i].elf_sec = (uint32_t)(1u + i);
        }
    } else {
        nT = 1u;
        tsec = (ObjTextSec *)calloc(1u, sizeof(ObjTextSec));
        if (tsec == NULL) {
            return A64_ERR_NOMEM;
        }
        tsec[0].name = ".text";
        tsec[0].start = 0u;
        tsec[0].end = text_len;
        tsec[0].align = 4u;
        tsec[0].elf_sec = 1u;
    }
    size_t nD = 0u;
    ObjDataSec *dsec = NULL;
    if (spec->data_section_count > 0u) {
        nD = spec->data_section_count;
        if (nD > SIZE_MAX / sizeof(ObjDataSec)) {
            free(tsec);
            return A64_ERR_TOO_LARGE;
        }
        dsec = (ObjDataSec *)calloc(nD, sizeof(ObjDataSec));
        if (dsec == NULL) {
            free(tsec);
            return A64_ERR_NOMEM;
        }
        for (size_t i = 0u; i < nD; i++) {
            const A64DataSection *in = &spec->data_sections[i];
            uint64_t al = in->align == 0u ? 8u : in->align;
            size_t end = in->offset + in->size;
            if (in->name == NULL || in->name[0] == '\0' ||
                end < in->offset || end > spec->data_len ||
                !obj_align_valid(al) ||
                (i > 0u && in->offset <
                               dsec[i - 1u].off + dsec[i - 1u].size)) {
                free(dsec);
                free(tsec);
                return A64_ERR_INVALID;
            }
            dsec[i].name = in->name;
            dsec[i].writable = in->writable != 0;
            dsec[i].off = in->offset;
            dsec[i].size = in->size;
            dsec[i].align = al;
            dsec[i].elf_sec = (uint32_t)(1u + nT + i);
        }
    } else {
        nD = 1u;
        dsec = (ObjDataSec *)calloc(1u, sizeof(ObjDataSec));
        if (dsec == NULL) {
            free(tsec);
            return A64_ERR_NOMEM;
        }
        dsec[0].name = ".data";
        dsec[0].writable = 1;
        dsec[0].off = 0u;
        dsec[0].size = spec->data_len;
        dsec[0].align = 8u;
        dsec[0].elf_sec = (uint32_t)(1u + nT);
    }
    size_t nAlloc = nT + nD + 1u;
    uint32_t bss_sec = (uint32_t)(1u + nT + nD);
    if (nAlloc > UINT16_MAX) {
        free(dsec);
        free(tsec);
        return A64_ERR_TOO_LARGE;
    }
    /* Allocated section names must be unique (plus .bss). */
    for (size_t i = 0u; i < nT; i++) {
        for (size_t j = i + 1u; j < nT; j++) {
            if (strcmp(tsec[i].name, tsec[j].name) == 0) {
                free(dsec);
                free(tsec);
                return A64_ERR_INVALID;
            }
        }
        for (size_t j = 0u; j < nD; j++) {
            if (strcmp(tsec[i].name, dsec[j].name) == 0) {
                free(dsec);
                free(tsec);
                return A64_ERR_INVALID;
            }
        }
        if (strcmp(tsec[i].name, ".bss") == 0) {
            free(dsec);
            free(tsec);
            return A64_ERR_INVALID;
        }
    }
    for (size_t i = 0u; i < nD; i++) {
        for (size_t j = i + 1u; j < nD; j++) {
            if (strcmp(dsec[i].name, dsec[j].name) == 0) {
                free(dsec);
                free(tsec);
                return A64_ERR_INVALID;
            }
        }
        if (strcmp(dsec[i].name, ".bss") == 0) {
            free(dsec);
            free(tsec);
            return A64_ERR_INVALID;
        }
    }

    uint8_t *text_copy = NULL;
    if (text_len > 0u) {
        text_copy = (uint8_t *)malloc(text_len);
        if (text_copy == NULL) {
            free(dsec);
            free(tsec);
            return A64_ERR_NOMEM;
        }
        memcpy(text_copy, code->code, text_len);
    }

    /* Optional metadata sections in deterministic order. */
    const char *meta_src_name[5] = {".debug_line", ".debug_info",
                                    ".debug_abbrev", ".debug_str",
                                    ".eh_frame"};
    const uint8_t *meta_src_data[5] = {spec->debug_line, spec->debug_info,
                                       spec->debug_abbrev, spec->debug_str,
                                       spec->eh_frame};
    size_t meta_src_len[5] = {spec->debug_line_len, spec->debug_info_len,
                              spec->debug_abbrev_len, spec->debug_str_len,
                              spec->eh_frame_len};
    size_t meta_src_align[5] = {1u, 1u, 1u, 1u, 8u};
    const A64MetaReloc *meta_src_relocs[5] = {
        spec->debug_line_relocs, spec->debug_info_relocs, NULL, NULL,
        spec->eh_frame_relocs
    };
    size_t meta_src_rcount[5] = {
        spec->debug_line_reloc_count, spec->debug_info_reloc_count, 0u, 0u,
        spec->eh_frame_reloc_count
    };
    const char *meta_name[5];
    const uint8_t *meta_data[5];
    size_t meta_len[5];
    size_t meta_align[5];
    size_t meta_off[5];
    uint32_t meta_shname[5];
    uint32_t meta_rela_shname[5];
    const A64MetaReloc *meta_relocs[5];
    size_t meta_rcount[5];
    size_t meta_rela_off[5];
    size_t meta_slot_to_idx[5] = { SIZE_MAX, SIZE_MAX, SIZE_MAX, SIZE_MAX, SIZE_MAX };
    size_t meta_count = 0u;
    size_t nMetaRela = 0u;
    for (size_t i = 0u; i < 5u; i++) {
        if (meta_src_len[i] == 0u) {
            if (meta_src_rcount[i] != 0u) {
                free(text_copy);
                free(dsec);
                free(tsec);
                return A64_ERR_INVALID;
            }
            continue;
        }
        if (meta_src_data[i] == NULL ||
            (meta_src_rcount[i] > 0u && meta_src_relocs[i] == NULL)) {
            free(text_copy);
            free(dsec);
            free(tsec);
            return A64_ERR_INVALID;
        }
        meta_slot_to_idx[i] = meta_count;
        meta_name[meta_count] = meta_src_name[i];
        meta_data[meta_count] = meta_src_data[i];
        meta_len[meta_count] = meta_src_len[i];
        meta_align[meta_count] = meta_src_align[i];
        meta_off[meta_count] = 0u;
        meta_shname[meta_count] = 0u;
        meta_rela_shname[meta_count] = 0u;
        meta_relocs[meta_count] = meta_src_relocs[i];
        meta_rcount[meta_count] = meta_src_rcount[i];
        meta_rela_off[meta_count] = 0u;
        if (meta_src_rcount[i] > 0u) {
            nMetaRela++;
        }
        meta_count++;
    }
    size_t nMetaSyms = nMetaRela > 0u ? meta_count : 0u;

    size_t total_syms = 1u + nAlloc + nMetaSyms + spec->symbol_count;
    size_t local_count = 0u;
    for (size_t i = 0u; i < spec->symbol_count; i++) {
        if (spec->symbols[i].binding == A64_BIND_LOCAL) {
            local_count++;
        }
    }
    if (total_syms > UINT16_MAX) {
        free(text_copy);
        free(dsec);
        free(tsec);
        return A64_ERR_TOO_LARGE;
    }
    uint32_t first_global = (uint32_t)(1u + nAlloc + nMetaSyms + local_count);
    size_t *elf_index = NULL;
    if (spec->symbol_count > 0u) {
        if (spec->symbol_count > SIZE_MAX / sizeof(size_t)) {
            free(text_copy);
            free(dsec);
            free(tsec);
            return A64_ERR_TOO_LARGE;
        }
        elf_index = (size_t *)malloc(spec->symbol_count * sizeof(size_t));
        if (elf_index == NULL) {
            free(text_copy);
            free(dsec);
            free(tsec);
            return A64_ERR_NOMEM;
        }
        size_t next_local = 1u + nAlloc + nMetaSyms;
        size_t next_global = (size_t)first_global;
        for (size_t i = 0u; i < spec->symbol_count; i++) {
            if (spec->symbols[i].binding == A64_BIND_LOCAL) {
                elf_index[i] = next_local++;
            } else {
                elf_index[i] = next_global++;
            }
        }
    }

    size_t max_relocs = code->fixup_count + spec->data_reloc_count;
    RelocEntry *relocs = NULL;
    if (max_relocs > 0u) {
        if (max_relocs > SIZE_MAX / sizeof(RelocEntry)) {
            rc = A64_ERR_TOO_LARGE;
            goto obj_fail_early;
        }
        relocs = (RelocEntry *)calloc(max_relocs, sizeof(RelocEntry));
        if (relocs == NULL) {
            rc = A64_ERR_NOMEM;
            goto obj_fail_early;
        }
    }
    size_t reloc_count = 0u;
    for (size_t i = 0u; i < code->fixup_count; i++) {
        const A64Fixup *f = &code->fixups[i];
        if (f->offset > text_len || text_len - f->offset < 4u ||
            (f->offset % 4u) != 0u || !fixup_kind_valid(f->kind)) {
            rc = A64_ERR_BAD_FIXUP;
            goto obj_fail_early;
        }
        size_t src = 0u;
        rc = obj_text_sec_for_off(tsec, nT, f->offset, &src);
        if (rc != A64_OK) {
            goto obj_fail_early;
        }
        int is_branch = (f->kind == A64_FIXUP_B26 ||
                         f->kind == A64_FIXUP_BL26 ||
                         f->kind == A64_FIXUP_B19);
        uint32_t sym_index = 0u;
        int64_t addend = f->addend;
        if (f->target_kind == A64_TARGET_LABEL) {
            if ((size_t)f->label >= code->label_count ||
                !code->labels[f->label].bound) {
                rc = A64_ERR_UNBOUND_LABEL;
                goto obj_fail_early;
            }
            size_t lab_off = code->labels[f->label].offset;
            size_t dst = 0u;
            rc = obj_text_sec_for_off(tsec, nT, lab_off, &dst);
            if (rc != A64_OK) {
                goto obj_fail_early;
            }
            if (is_branch && src == dst) {
                rc = apply_fixup(text_copy, text_len, f->offset, f->kind,
                                 (uint64_t)lab_off, (uint64_t)f->offset,
                                 addend);
                if (rc != A64_OK) {
                    goto obj_fail_early;
                }
                continue;
            }
            sym_index = tsec[dst].elf_sec;
            addend += (int64_t)(lab_off - tsec[dst].start);
        } else if (f->target_kind == A64_TARGET_SYMBOL) {
            size_t user_index = 0u;
            rc = find_symbol(spec->symbols, spec->symbol_count, f->symbol,
                             &user_index);
            if (rc != A64_OK) {
                goto obj_fail_early;
            }
            sym_index = (uint32_t)elf_index[user_index];
        } else {
            rc = A64_ERR_BAD_FIXUP;
            goto obj_fail_early;
        }
        uint32_t rtype = 0u;
        rc = reloc_type_for_fixup(f->kind, &rtype);
        if (rc != A64_OK) {
            goto obj_fail_early;
        }
        relocs[reloc_count].sec = tsec[src].elf_sec;
        relocs[reloc_count].offset = f->offset - tsec[src].start;
        relocs[reloc_count].type = rtype;
        relocs[reloc_count].sym = sym_index;
        relocs[reloc_count].addend = addend;
        relocs[reloc_count].seq = i;
        reloc_count++;
    }
    for (size_t i = 0u; i < spec->data_reloc_count; i++) {
        const A64DataReloc *dr = &spec->data_relocs[i];
        size_t d = 0u;
        rc = obj_data_sec_for_range(dsec, nD, (size_t)dr->offset, 8u, &d);
        if (rc != A64_OK) {
            rc = A64_ERR_BAD_FIXUP;
            goto obj_fail_early;
        }
        relocs[reloc_count].sec = dsec[d].elf_sec;
        relocs[reloc_count].offset = (size_t)dr->offset - dsec[d].off;
        relocs[reloc_count].type = 257u; /* R_AARCH64_ABS64 */
        relocs[reloc_count].sym = (uint32_t)elf_index[dr->symbol_index];
        relocs[reloc_count].addend = dr->addend;
        relocs[reloc_count].seq = i;
        reloc_count++;
    }
    if (reloc_count > 1u) {
        qsort(relocs, reloc_count, sizeof(RelocEntry), reloc_cmp);
    }
    /* Bucket counts per allocated output section and decide which `.rela.*`
     * sections are emitted.  Legacy single-section mode always emits
     * `.rela.text` (even when empty) for backwards compatibility. */
    for (size_t i = 0u; i < reloc_count; i++) {
        uint32_t sec = (uint32_t)relocs[i].sec;
        if (sec >= 1u && sec <= (uint32_t)nT) {
            tsec[sec - 1u].rela_count++;
        } else if (sec > (uint32_t)nT && sec <= (uint32_t)(nT + nD)) {
            dsec[sec - (uint32_t)nT - 1u].rela_count++;
        } else {
            rc = A64_ERR_BAD_FIXUP;
            goto obj_fail_early;
        }
    }
    size_t nRelaText = 0u, nRelaData = 0u;
    for (size_t i = 0u; i < nT; i++) {
        tsec[i].emit_rela =
            (tsec[i].rela_count > 0u) || (!split_mode && i == 0u);
        if (tsec[i].emit_rela) {
            nRelaText++;
        }
    }
    for (size_t i = 0u; i < nD; i++) {
        dsec[i].emit_rela = dsec[i].rela_count > 0u;
        if (dsec[i].emit_rela) {
            nRelaData++;
        }
    }

    OutBuf strtab;
    OutBuf shstrtab;
    OutBuf symtab;
    OutBuf rela;
    OutBuf file;
    memset(&strtab, 0, sizeof strtab);
    memset(&shstrtab, 0, sizeof shstrtab);
    memset(&symtab, 0, sizeof symtab);
    memset(&rela, 0, sizeof rela);
    memset(&file, 0, sizeof file);
    SymRec *syms = (SymRec *)calloc(total_syms, sizeof(SymRec));
    if (syms == NULL) {
        rc = A64_ERR_NOMEM;
        goto obj_fail_early;
    }

    /* Build string table and symbol table records. */
    rc = out_put_u8(&strtab, 0u);
    if (rc != A64_OK) {
        goto obj_cleanup;
    }
    for (size_t s = 1u; s <= nAlloc; s++) {
        syms[s].info = (uint8_t)((unsigned)A64_BIND_LOCAL << 4) | 3u;
        syms[s].shndx = (uint16_t)s;
    }
    for (size_t m = 0u; m < nMetaSyms; m++) {
        size_t s = 1u + nAlloc + m;
        syms[s].info = (uint8_t)((unsigned)A64_BIND_LOCAL << 4) | 3u;
        syms[s].shndx = (uint16_t)(1u + nAlloc + 3u + nRelaText + 1u + m);
    }
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0u; i < spec->symbol_count; i++) {
            const A64Symbol *us = &spec->symbols[i];
            int is_local = (us->binding == A64_BIND_LOCAL);
            if ((pass == 0) != (is_local != 0)) {
                continue;
            }
            size_t idx = elf_index[i];
            uint32_t name_off = 0u;
            rc = add_strtab(&strtab, us->name, &name_off);
            if (rc != A64_OK) {
                goto obj_cleanup;
            }
            syms[idx].name = name_off;
            syms[idx].info = (uint8_t)(((unsigned)us->binding << 4) |
                                       (unsigned)us->type);
            syms[idx].other = 0u;
            uint64_t value = us->value;
            uint16_t shndx = 0u;
            switch (us->section) {
            case A64_SEC_TEXT: {
                size_t ti = 0u;
                rc = obj_text_sec_for_off(tsec, nT, (size_t)us->value, &ti);
                if (rc != A64_OK ||
                    us->size > (uint64_t)(tsec[ti].end - tsec[ti].start) ||
                    (size_t)us->value < tsec[ti].start) {
                    rc = A64_ERR_BAD_SYMBOL;
                    goto obj_cleanup;
                }
                value = (uint64_t)((size_t)us->value - tsec[ti].start);
                shndx = (uint16_t)tsec[ti].elf_sec;
                break;
            }
            case A64_SEC_DATA: {
                size_t di = 0u;
                rc = obj_data_sec_for_range(dsec, nD, (size_t)us->value,
                                            (size_t)us->size, &di);
                if (rc != A64_OK) {
                    rc = A64_ERR_BAD_SYMBOL;
                    goto obj_cleanup;
                }
                value = (uint64_t)((size_t)us->value - dsec[di].off);
                shndx = (uint16_t)dsec[di].elf_sec;
                break;
            }
            case A64_SEC_BSS:
                shndx = (uint16_t)bss_sec;
                break;
            case A64_SEC_ABS:
                shndx = 0xfff1u;
                break;
            case A64_SEC_UNDEF:
                shndx = 0u;
                value = 0u;
                break;
            default:
                rc = A64_ERR_BAD_SYMBOL;
                goto obj_cleanup;
            }
            syms[idx].shndx = shndx;
            syms[idx].value = value;
            syms[idx].size = us->size;
        }
    }
    for (size_t i = 0u; i < total_syms; i++) {
        rc = out_put_u32(&symtab, syms[i].name);
        if (rc == A64_OK) rc = out_put_u8(&symtab, syms[i].info);
        if (rc == A64_OK) rc = out_put_u8(&symtab, syms[i].other);
        if (rc == A64_OK) rc = out_put_u16(&symtab, syms[i].shndx);
        if (rc == A64_OK) rc = out_put_u64(&symtab, syms[i].value);
        if (rc == A64_OK) rc = out_put_u64(&symtab, syms[i].size);
        if (rc != A64_OK) {
            goto obj_cleanup;
        }
    }

    /* Build relocation records in layout order: all text sections, then all
     * data sections (relocs are sorted by target section index). */
    for (size_t i = 0u; i < reloc_count; i++) {
        uint64_t info = ((uint64_t)relocs[i].sym << 32) |
                        (uint64_t)relocs[i].type;
        rc = out_put_u64(&rela, (uint64_t)relocs[i].offset);
        if (rc == A64_OK) rc = out_put_u64(&rela, info);
        if (rc == A64_OK) rc = out_put_u64(&rela, (uint64_t)relocs[i].addend);
        if (rc != A64_OK) {
            goto obj_cleanup;
        }
    }

    /* Build metadata relocation records (if any). */
    OutBuf meta_rela_buf = {NULL, 0u, 0u};
    for (size_t mi = 0u; rc == A64_OK && mi < meta_count; mi++) {
        if (meta_rcount[mi] == 0u || meta_relocs[mi] == NULL) {
            continue;
        }
        for (size_t k = 0u; rc == A64_OK && k < meta_rcount[mi]; k++) {
            const A64MetaReloc *mr = &meta_relocs[mi][k];
            if ((mr->size != 4u && mr->size != 8u) ||
                mr->offset > meta_len[mi] ||
                (size_t)mr->size > meta_len[mi] - mr->offset) {
                rc = A64_ERR_INVALID;
                break;
            }
            uint32_t sym = 0u;
            uint64_t addend = mr->addend;
            if (mr->target == 0u) {
                size_t ti = 0u;
                if (obj_text_sec_for_off(tsec, nT, (size_t)mr->addend,
                                         &ti) == A64_OK) {
                    sym = tsec[ti].elf_sec;
                    addend = mr->addend - (uint64_t)tsec[ti].start;
                } else if (nT > 0u && mr->addend == (uint64_t)text_len) {
                    sym = tsec[nT - 1u].elf_sec;
                    addend = (uint64_t)(tsec[nT - 1u].end -
                                        tsec[nT - 1u].start);
                } else {
                    rc = A64_ERR_BAD_FIXUP;
                    break;
                }
            } else if (mr->target == 1u && meta_slot_to_idx[2] != SIZE_MAX) {
                sym = (uint32_t)(1u + nAlloc + meta_slot_to_idx[2]);
            } else if (mr->target == 2u && meta_slot_to_idx[3] != SIZE_MAX) {
                sym = (uint32_t)(1u + nAlloc + meta_slot_to_idx[3]);
            } else if (mr->target == 3u && meta_slot_to_idx[0] != SIZE_MAX) {
                sym = (uint32_t)(1u + nAlloc + meta_slot_to_idx[0]);
            } else {
                rc = A64_ERR_BAD_FIXUP;
                break;
            }
            uint32_t rtype = mr->size == 4u ? 258u /* R_AARCH64_ABS32 */
                                            : 257u /* R_AARCH64_ABS64 */;
            uint64_t info = ((uint64_t)sym << 32) | (uint64_t)rtype;
            rc = out_put_u64(&meta_rela_buf, (uint64_t)mr->offset);
            if (rc == A64_OK) rc = out_put_u64(&meta_rela_buf, info);
            if (rc == A64_OK) rc = out_put_u64(&meta_rela_buf, addend);
        }
    }
    if (rc != A64_OK) {
        free(meta_rela_buf.data);
        goto obj_cleanup;
    }

    /* Build section header string table. */
    uint32_t sh_name_bss = 0u;
    uint32_t sh_name_symtab = 0u, sh_name_strtab = 0u;
    uint32_t sh_name_shstrtab = 0u;
    uint32_t sh_name_note = 0u;
    rc = out_put_u8(&shstrtab, 0u);
    for (size_t i = 0u; rc == A64_OK && i < nT; i++) {
        rc = add_strtab(&shstrtab, tsec[i].name, &tsec[i].sh_name);
    }
    for (size_t i = 0u; rc == A64_OK && i < nD; i++) {
        rc = add_strtab(&shstrtab, dsec[i].name, &dsec[i].sh_name);
    }
    if (rc == A64_OK) rc = add_strtab(&shstrtab, ".bss", &sh_name_bss);
    if (rc == A64_OK) rc = add_strtab(&shstrtab, ".symtab", &sh_name_symtab);
    if (rc == A64_OK) rc = add_strtab(&shstrtab, ".strtab", &sh_name_strtab);
    if (rc == A64_OK)
        rc = add_strtab(&shstrtab, ".shstrtab", &sh_name_shstrtab);
    for (size_t i = 0u; rc == A64_OK && i < nT; i++) {
        if (tsec[i].emit_rela) {
            rc = add_rela_strtab(&shstrtab, tsec[i].name,
                                 &tsec[i].rela_sh_name);
        }
    }
    for (size_t i = 0u; rc == A64_OK && i < nD; i++) {
        if (dsec[i].emit_rela) {
            rc = add_rela_strtab(&shstrtab, dsec[i].name,
                                 &dsec[i].rela_sh_name);
        }
    }
    if (rc == A64_OK)
        rc = add_strtab(&shstrtab, ".note.GNU-stack", &sh_name_note);
    for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
        rc = add_strtab(&shstrtab, meta_name[i], &meta_shname[i]);
        if (rc == A64_OK && meta_rcount[i] > 0u) {
            rc = add_rela_strtab(&shstrtab, meta_name[i],
                                 &meta_rela_shname[i]);
        }
    }
    if (rc != A64_OK) {
        free(meta_rela_buf.data);
        goto obj_cleanup;
    }

    /* Lay out the file. */
    size_t cur = 64u;
    for (size_t i = 0u; i < nT && rc == A64_OK; i++) {
        rc = align_up_size(cur, (size_t)tsec[i].align, &cur);
        tsec[i].file_off = cur;
        size_t sz = tsec[i].end - tsec[i].start;
        if (sz > SIZE_MAX - cur) {
            rc = A64_ERR_TOO_LARGE;
            break;
        }
        cur += sz;
    }
    for (size_t i = 0u; i < nD && rc == A64_OK; i++) {
        rc = align_up_size(cur, (size_t)dsec[i].align, &cur);
        dsec[i].file_off = cur;
        if (dsec[i].size > SIZE_MAX - cur) {
            rc = A64_ERR_TOO_LARGE;
            break;
        }
        cur += dsec[i].size;
    }
    size_t bss_off = 0u, symtab_off = 0u, strtab_off = 0u;
    size_t shstrtab_off = 0u, rela_off = 0u, note_off = 0u, shoff = 0u;
    if (rc == A64_OK) rc = align_up_size(cur, 8u, &bss_off);
    if (rc == A64_OK) rc = align_up_size(bss_off, 8u, &symtab_off);
    size_t sym_size = total_syms * 24u;
    if (rc == A64_OK && sym_size > SIZE_MAX - symtab_off) {
        rc = A64_ERR_TOO_LARGE;
    }
    if (rc == A64_OK) {
        strtab_off = symtab_off + sym_size;
        if (strtab.len > SIZE_MAX - strtab_off) {
            rc = A64_ERR_TOO_LARGE;
        }
    }
    if (rc == A64_OK) {
        shstrtab_off = strtab_off + strtab.len;
        if (shstrtab.len > SIZE_MAX - shstrtab_off) {
            rc = A64_ERR_TOO_LARGE;
        }
    }
    if (rc == A64_OK) {
        size_t end = shstrtab_off + shstrtab.len;
        rc = align_up_size(end, 8u, &rela_off);
    }
    if (rc == A64_OK && rela.len > SIZE_MAX - rela_off) {
        rc = A64_ERR_TOO_LARGE;
    }
    size_t rela_cur = rela_off;
    for (size_t i = 0u; i < nT && rc == A64_OK; i++) {
        if (!tsec[i].emit_rela) {
            continue;
        }
        tsec[i].rela_off = rela_cur;
        size_t sz = tsec[i].rela_count * 24u;
        if (sz > SIZE_MAX - rela_cur) {
            rc = A64_ERR_TOO_LARGE;
            break;
        }
        rela_cur += sz;
    }
    for (size_t i = 0u; i < nD && rc == A64_OK; i++) {
        if (!dsec[i].emit_rela) {
            continue;
        }
        dsec[i].rela_off = rela_cur;
        size_t sz = dsec[i].rela_count * 24u;
        if (sz > SIZE_MAX - rela_cur) {
            rc = A64_ERR_TOO_LARGE;
            break;
        }
        rela_cur += sz;
    }
    if (rc == A64_OK && rela_cur != rela_off + rela.len) {
        rc = A64_ERR_BAD_FIXUP;
    }
    size_t sec_end = rela_cur;
    for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
        size_t al = meta_align[i];
        if (al > 1u) {
            size_t rem = sec_end % al;
            if (rem != 0u) {
                size_t pad = al - rem;
                if (pad > SIZE_MAX - sec_end) {
                    rc = A64_ERR_TOO_LARGE;
                    break;
                }
                sec_end += pad;
            }
        }
        meta_off[i] = sec_end;
        if (meta_len[i] > SIZE_MAX - sec_end) {
            rc = A64_ERR_TOO_LARGE;
            break;
        }
        sec_end += meta_len[i];
    }
    if (rc == A64_OK && meta_rela_buf.len > 0u) {
        rc = align_up_size(sec_end, 8u, &sec_end);
        size_t mrcur = sec_end;
        for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
            if (meta_rcount[i] == 0u) {
                continue;
            }
            meta_rela_off[i] = mrcur;
            if (meta_rcount[i] > SIZE_MAX / 24u) {
                rc = A64_ERR_TOO_LARGE;
                break;
            }
            size_t sz = meta_rcount[i] * 24u;
            if (sz > SIZE_MAX - mrcur) {
                rc = A64_ERR_TOO_LARGE;
                break;
            }
            mrcur += sz;
        }
        sec_end = mrcur;
    }
    if (rc == A64_OK) {
        note_off = sec_end;
        rc = align_up_size(sec_end, 8u, &shoff);
    }
    size_t nshdr = 1u + nAlloc + 3u + nRelaText + 1u + meta_count +
                   nRelaData + nMetaRela;
    if (rc == A64_OK && (nshdr > UINT16_MAX || shoff > SIZE_MAX - nshdr * 64u)) {
        rc = A64_ERR_TOO_LARGE;
    }
    if (rc != A64_OK) {
        free(meta_rela_buf.data);
        goto obj_cleanup;
    }

    rc = put_ehdr(&file, 1u, 0u, 0u, (uint64_t)shoff, 0u, 0u, 64u,
                  (uint16_t)nshdr, (uint16_t)(nAlloc + 3u));
    for (size_t i = 0u; i < nT && rc == A64_OK; i++) {
        rc = out_pad_to(&file, tsec[i].file_off);
        size_t sz = tsec[i].end - tsec[i].start;
        if (rc == A64_OK && sz > 0u) {
            rc = out_put(&file, text_copy + tsec[i].start, sz);
        }
    }
    for (size_t i = 0u; i < nD && rc == A64_OK; i++) {
        rc = out_pad_to(&file, dsec[i].file_off);
        if (rc == A64_OK && dsec[i].size > 0u) {
            rc = out_put(&file, spec->data + dsec[i].off, dsec[i].size);
        }
    }
    if (rc == A64_OK) rc = out_pad_to(&file, symtab_off);
    if (rc == A64_OK) rc = out_put(&file, symtab.data, symtab.len);
    if (rc == A64_OK) rc = out_put(&file, strtab.data, strtab.len);
    if (rc == A64_OK) rc = out_put(&file, shstrtab.data, shstrtab.len);
    if (rc == A64_OK) rc = out_pad_to(&file, rela_off);
    if (rc == A64_OK) rc = out_put(&file, rela.data, rela.len);
    for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
        rc = out_pad_to(&file, meta_off[i]);
        if (rc == A64_OK)
            rc = out_put(&file, meta_data[i], meta_len[i]);
    }
    if (rc == A64_OK && meta_rela_buf.len > 0u) {
        size_t first_mroff = 0u;
        for (size_t i = 0u; i < meta_count; i++) {
            if (meta_rcount[i] > 0u) {
                first_mroff = meta_rela_off[i];
                break;
            }
        }
        rc = out_pad_to(&file, first_mroff);
        if (rc == A64_OK) {
            rc = out_put(&file, meta_rela_buf.data, meta_rela_buf.len);
        }
    }
    if (rc == A64_OK) rc = out_pad_to(&file, shoff);

    /* Section headers: null, alloc sections, .symtab/.strtab/.shstrtab,
     * text .rela.*, .note.GNU-stack, metadata, data .rela.*. */
    if (rc == A64_OK)
        rc = put_shdr(&file, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u);
    for (size_t i = 0u; i < nT && rc == A64_OK; i++) {
        size_t sz = tsec[i].end - tsec[i].start;
        rc = put_shdr(&file, tsec[i].sh_name, 1u, UINT64_C(0x6),
                      tsec[i].file_off, (uint64_t)sz, 0u, 0u,
                      tsec[i].align, 0u);
    }
    for (size_t i = 0u; i < nD && rc == A64_OK; i++) {
        rc = put_shdr(&file, dsec[i].sh_name, 1u,
                      dsec[i].writable ? UINT64_C(0x3) : UINT64_C(0x2),
                      dsec[i].file_off, (uint64_t)dsec[i].size, 0u, 0u,
                      dsec[i].align, 0u);
    }
    if (rc == A64_OK)
        rc = put_shdr(&file, sh_name_bss, 8u, UINT64_C(0x3), bss_off,
                      spec->bss_size, 0u, 0u, 8u, 0u);
    if (rc == A64_OK)
        rc = put_shdr(&file, sh_name_symtab, 2u, 0u, symtab_off, sym_size,
                      (uint32_t)(nAlloc + 2u), first_global, 8u, 24u);
    if (rc == A64_OK)
        rc = put_shdr(&file, sh_name_strtab, 3u, 0u, strtab_off, strtab.len,
                      0u, 0u, 1u, 0u);
    if (rc == A64_OK)
        rc = put_shdr(&file, sh_name_shstrtab, 3u, 0u, shstrtab_off,
                      shstrtab.len, 0u, 0u, 1u, 0u);
    for (size_t i = 0u; i < nT && rc == A64_OK; i++) {
        if (!tsec[i].emit_rela) {
            continue;
        }
        rc = put_shdr(&file, tsec[i].rela_sh_name, 4u, UINT64_C(0x40),
                      tsec[i].rela_off,
                      (uint64_t)tsec[i].rela_count * 24u,
                      (uint32_t)(nAlloc + 1u), tsec[i].elf_sec, 8u, 24u);
    }
    if (rc == A64_OK)
        rc = put_shdr(&file, sh_name_note, 1u, 0u, note_off, 0u, 0u, 0u, 1u,
                      0u);
    for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
        rc = put_shdr(&file, meta_shname[i], 1u, 0u, meta_off[i],
                      meta_len[i], 0u, 0u, meta_align[i], 0u);
    }
    for (size_t i = 0u; i < nD && rc == A64_OK; i++) {
        if (!dsec[i].emit_rela) {
            continue;
        }
        rc = put_shdr(&file, dsec[i].rela_sh_name, 4u, UINT64_C(0x40),
                      dsec[i].rela_off,
                      (uint64_t)dsec[i].rela_count * 24u,
                      (uint32_t)(nAlloc + 1u), dsec[i].elf_sec, 8u, 24u);
    }
    for (size_t i = 0u; i < meta_count && rc == A64_OK; i++) {
        if (meta_rcount[i] == 0u) {
            continue;
        }
        uint32_t meta_sec = (uint32_t)(1u + nAlloc + 3u + nRelaText + 1u + i);
        rc = put_shdr(&file, meta_rela_shname[i], 4u, UINT64_C(0x40),
                      meta_rela_off[i],
                      (uint64_t)meta_rcount[i] * 24u,
                      (uint32_t)(nAlloc + 1u), meta_sec, 8u, 24u);
    }
    free(meta_rela_buf.data);
    if (rc != A64_OK) {
        goto obj_cleanup;
    }

    free(syms);
    free(relocs);
    free(elf_index);
    free(text_copy);
    free(dsec);
    free(tsec);
    free(strtab.data);
    free(shstrtab.data);
    free(symtab.data);
    free(rela.data);
    *out_buf = file.data;
    *out_len = file.len;
    return A64_OK;

obj_cleanup:
    free(file.data);
    free(strtab.data);
    free(shstrtab.data);
    free(symtab.data);
    free(rela.data);
    free(syms);
obj_fail_early:
    free(relocs);
    free(elf_index);
    free(text_copy);
    free(dsec);
    free(tsec);
    return rc;
}

size_t a64_executable_code_offset(size_t data_len, size_t bss_size,
                                  int data_writable)
{
    int data_in_rw = data_writable && data_len > 0u;
    int has_rw = data_in_rw || bss_size > 0u;
    return 64u + (size_t)(has_rw ? 2u : 1u) * 56u;
}

/* ------------------------------------------------------------------ */
/* .eh_frame_hdr builder for executable metadata                      */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t low;
    uint64_t fde_addr;
} ArmEhHdrEnt;

static uint32_t arm_eh_read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t arm_eh_read_u64(const uint8_t *p)
{
    uint64_t v = 0u;
    for (size_t i = 0u; i < 8u; i++) {
        v |= (uint64_t)p[i] << (8u * i);
    }
    return v;
}

static int arm_eh_ent_cmp(const void *a, const void *b)
{
    const ArmEhHdrEnt *ea = (const ArmEhHdrEnt *)a;
    const ArmEhHdrEnt *eb = (const ArmEhHdrEnt *)b;
    if (ea->low < eb->low) {
        return -1;
    }
    if (ea->low > eb->low) {
        return 1;
    }
    if (ea->fde_addr < eb->fde_addr) {
        return -1;
    }
    if (ea->fde_addr > eb->fde_addr) {
        return 1;
    }
    return 0;
}

static int arm_eh_collect(const uint8_t *eh, size_t eh_len,
                          ArmEhHdrEnt **out_entries, size_t *out_count)
{
    *out_entries = NULL;
    *out_count = 0u;
    if (eh == NULL || eh_len == 0u) {
        return A64_ERR_INVALID;
    }
    ArmEhHdrEnt *entries = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    uint64_t *cies = NULL;
    size_t n_cies = 0u;
    size_t cap_cies = 0u;
    int malformed = 0;
    size_t off = 0u;
    while (off + 4u <= eh_len && !malformed) {
        uint32_t length = arm_eh_read_u32(eh + off);
        if (length == 0u) {
            break;
        }
        if ((size_t)length > eh_len - off - 4u || length < 4u) {
            malformed = 1;
            break;
        }
        uint32_t cie_id = arm_eh_read_u32(eh + off + 4u);
        if (cie_id == 0u) {
            if (length < 9u || eh[off + 8u] != 1u || eh[off + 9u] != 0u) {
                malformed = 1;
                break;
            }
            if (n_cies == cap_cies) {
                size_t nc = cap_cies == 0u ? 4u : cap_cies * 2u;
                uint64_t *grown =
                    (uint64_t *)realloc(cies, nc * sizeof(uint64_t));
                if (grown == NULL) {
                    malformed = 1;
                    break;
                }
                cies = grown;
                cap_cies = nc;
            }
            cies[n_cies++] = (uint64_t)off;
        } else {
            if (length < 20u || cie_id > off + 4u) {
                malformed = 1;
                break;
            }
            uint64_t cie_off = (uint64_t)(off + 4u) - (uint64_t)cie_id;
            int found = 0;
            for (size_t c = 0u; c < n_cies; c++) {
                if (cies[c] == cie_off) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                malformed = 1;
                break;
            }
            uint64_t low = arm_eh_read_u64(eh + off + 8u);
            uint64_t range = arm_eh_read_u64(eh + off + 16u);
            if (range > 0u) {
                if (count == cap) {
                    size_t nc = cap == 0u ? 8u : cap * 2u;
                    ArmEhHdrEnt *grown = (ArmEhHdrEnt *)realloc(
                        entries, nc * sizeof(ArmEhHdrEnt));
                    if (grown == NULL) {
                        malformed = 1;
                        break;
                    }
                    entries = grown;
                    cap = nc;
                }
                entries[count].low = low;
                entries[count].fde_addr = (uint64_t)off;
                count++;
            }
        }
        off += 4u + (size_t)length;
    }
    free(cies);
    if (malformed || count > UINT32_MAX) {
        free(entries);
        return A64_ERR_INVALID;
    }
    if (count > 1u) {
        qsort(entries, count, sizeof(ArmEhHdrEnt), arm_eh_ent_cmp);
    }
    *out_entries = entries;
    *out_count = count;
    return A64_OK;
}

static int arm_eh_delta_s32(uint64_t target, uint64_t base, uint32_t *out)
{
    int64_t delta = (int64_t)(target - base);
    if (delta < INT32_MIN || delta > INT32_MAX) {
        return A64_ERR_RANGE;
    }
    *out = (uint32_t)(int32_t)delta;
    return A64_OK;
}

static int arm_eh_hdr_build(const uint8_t *eh, size_t eh_len,
                            uint64_t eh_vaddr, uint64_t hdr_vaddr,
                            uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0u;
    ArmEhHdrEnt *entries = NULL;
    size_t count = 0u;
    int rc = arm_eh_collect(eh, eh_len, &entries, &count);
    if (rc != A64_OK) {
        return rc;
    }
    OutBuf b;
    memset(&b, 0, sizeof b);
    rc = out_put_u8(&b, 1u);            /* version */
    if (rc == A64_OK) rc = out_put_u8(&b, 0x1bu); /* pcrel|sdata4 */
    if (rc == A64_OK) rc = out_put_u8(&b, 0x03u); /* udata4 */
    if (rc == A64_OK) rc = out_put_u8(&b, 0x3bu); /* datarel|sdata4 */
    uint32_t rel_ptr = 0u;
    if (rc == A64_OK) {
        rc = arm_eh_delta_s32(eh_vaddr, hdr_vaddr + 4u, &rel_ptr);
    }
    if (rc == A64_OK) rc = out_put_u32(&b, rel_ptr);
    if (rc == A64_OK) rc = out_put_u32(&b, (uint32_t)count);
    for (size_t i = 0u; rc == A64_OK && i < count; i++) {
        uint32_t low_rel = 0u, fde_rel = 0u;
        rc = arm_eh_delta_s32(entries[i].low, hdr_vaddr, &low_rel);
        if (rc == A64_OK) {
            rc = arm_eh_delta_s32((uint64_t)entries[i].fde_addr + eh_vaddr,
                                  hdr_vaddr, &fde_rel);
        }
        if (rc == A64_OK) rc = out_put_u32(&b, low_rel);
        if (rc == A64_OK) rc = out_put_u32(&b, fde_rel);
    }
    free(entries);
    if (rc != A64_OK || b.len != 12u + 8u * count) {
        free(b.data);
        return rc != A64_OK ? rc : A64_ERR_TOO_LARGE;
    }
    *out_buf = b.data;
    *out_len = b.len;
    return A64_OK;
}

/* Compute only the .eh_frame_hdr byte length (12 + 8*FDE count). */
static int arm_eh_hdr_length(const uint8_t *eh, size_t eh_len,
                             size_t *out_len)
{
    *out_len = 0u;
    ArmEhHdrEnt *entries = NULL;
    size_t count = 0u;
    int rc = arm_eh_collect(eh, eh_len, &entries, &count);
    free(entries);
    if (rc != A64_OK) {
        return rc;
    }
    if (count > (SIZE_MAX - 12u) / 8u) {
        return A64_ERR_TOO_LARGE;
    }
    *out_len = 12u + 8u * count;
    return A64_OK;
}

int a64_emit_executable(const A64ExecSpec *spec, uint8_t **out_buf,
                        size_t *out_len)
{
    if (out_buf == NULL || out_len == NULL) {
        return A64_ERR_INVALID;
    }
    *out_buf = NULL;
    *out_len = 0u;
    if (spec == NULL || spec->code == NULL) {
        return A64_ERR_INVALID;
    }
    if (spec->data_len > 0u && spec->data == NULL) {
        return A64_ERR_INVALID;
    }
    if (spec->debug_line_len > 0u && spec->debug_line == NULL) {
        return A64_ERR_INVALID;
    }
    if ((spec->debug_info_len > 0u && spec->debug_info == NULL) ||
        (spec->debug_abbrev_len > 0u && spec->debug_abbrev == NULL) ||
        (spec->debug_str_len > 0u && spec->debug_str == NULL) ||
        (spec->eh_frame_len > 0u && spec->eh_frame == NULL)) {
        return A64_ERR_INVALID;
    }
    const A64Code *code = spec->code;
    size_t code_len = code->code_len;
    if (code_len == 0u || (spec->entry % 4u) != 0u ||
        spec->entry >= (uint64_t)code_len) {
        return A64_ERR_INVALID;
    }
    int rc = validate_symbols(spec->symbols, spec->symbol_count, code_len,
                              spec->data_len, spec->bss_size);
    if (rc != A64_OK) {
        return rc;
    }
    if (spec->data_reloc_count > 0u && spec->data_relocs == NULL) {
        return A64_ERR_INVALID;
    }
    for (size_t i = 0u; i < spec->data_reloc_count; i++) {
        const A64DataReloc *dr = &spec->data_relocs[i];
        if (dr->offset > (uint64_t)spec->data_len ||
            (uint64_t)spec->data_len - dr->offset < 8u ||
            dr->symbol_index >= spec->symbol_count) {
            return A64_ERR_BAD_FIXUP;
        }
    }

    uint8_t *text_copy = (uint8_t *)malloc(code_len);
    if (text_copy == NULL) {
        return A64_ERR_NOMEM;
    }
    memcpy(text_copy, code->code, code_len);

    uint64_t base = A64_EXEC_BASE_VADDR;
    int data_in_rw = spec->data_writable && spec->data_len > 0u;
    int has_rw = data_in_rw || spec->bss_size > 0u;
    uint16_t phnum = has_rw ? 2u : 1u;
    size_t code_off = a64_executable_code_offset(spec->data_len,
                                                 spec->bss_size,
                                                 spec->data_writable);
    if (code_len > SIZE_MAX - code_off) {
        free(text_copy);
        return A64_ERR_TOO_LARGE;
    }
    size_t rx_end = code_off + code_len;
    int data_in_rx = !data_in_rw && spec->data_len > 0u;
    size_t data_off = 0u;
    if (data_in_rx) {
        if (spec->data_len > SIZE_MAX - rx_end) {
            free(text_copy);
            return A64_ERR_TOO_LARGE;
        }
        data_off = rx_end;
        rx_end += spec->data_len;
    }
    size_t rw_off = 0u;
    uint64_t rw_vaddr = 0u;
    uint64_t rw_filesz = 0u;
    uint64_t rw_memsz = 0u;
    size_t total_file = rx_end;
    if (has_rw) {
        rc = align_up_size(rx_end, 0x1000u, &rw_off);
        if (rc != A64_OK) {
            free(text_copy);
            return rc;
        }
        if ((uint64_t)rw_off > UINT64_MAX - base) {
            free(text_copy);
            return A64_ERR_TOO_LARGE;
        }
        rw_vaddr = base + (uint64_t)rw_off;
        if (data_in_rw) {
            rw_filesz = (uint64_t)spec->data_len;
            if (spec->bss_size > SIZE_MAX - spec->data_len) {
                free(text_copy);
                return A64_ERR_TOO_LARGE;
            }
            rw_memsz = (uint64_t)(spec->data_len + spec->bss_size);
        } else {
            rw_filesz = 0u;
            rw_memsz = (uint64_t)spec->bss_size;
        }
        if (rw_off > SIZE_MAX - (data_in_rw ? spec->data_len : 0u)) {
            free(text_copy);
            return A64_ERR_TOO_LARGE;
        }
        total_file = rw_off + (data_in_rw ? spec->data_len : 0u);
    }
    uint64_t text_vaddr = base + (uint64_t)code_off;
    uint64_t data_vaddr = 0u;
    if (spec->data_len > 0u) {
        data_vaddr = data_in_rw ? rw_vaddr
                                : base + (uint64_t)data_off;
    }
    uint64_t bss_vaddr = 0u;
    if (spec->bss_size > 0u) {
        bss_vaddr = rw_vaddr +
                    (data_in_rw ? (uint64_t)spec->data_len : 0u);
    }

    uint8_t *data_copy = NULL;
    const uint8_t *data_ptr = spec->data;
    if (spec->data_reloc_count > 0u) {
        data_copy = (uint8_t *)malloc(spec->data_len == 0u ? 1u
                                                           : spec->data_len);
        if (data_copy == NULL) {
            free(text_copy);
            return A64_ERR_NOMEM;
        }
        if (spec->data_len > 0u) {
            memcpy(data_copy, spec->data, spec->data_len);
        }
        for (size_t i = 0u; i < spec->data_reloc_count; i++) {
            const A64DataReloc *dr = &spec->data_relocs[i];
            const A64Symbol *s = &spec->symbols[dr->symbol_index];
            uint64_t target = 0u;
            switch (s->section) {
            case A64_SEC_TEXT:
                target = text_vaddr + s->value;
                break;
            case A64_SEC_DATA:
                if (spec->data_len == 0u) {
                    rc = A64_ERR_BAD_SYMBOL;
                    break;
                }
                target = data_vaddr + s->value;
                break;
            case A64_SEC_BSS:
                if (spec->bss_size == 0u) {
                    rc = A64_ERR_BAD_SYMBOL;
                    break;
                }
                target = bss_vaddr + s->value;
                break;
            case A64_SEC_ABS:
                target = s->value;
                break;
            default:
                rc = A64_ERR_BAD_SYMBOL;
                break;
            }
            if (rc != A64_OK) {
                goto exec_fail;
            }
            uint64_t val = target + (uint64_t)dr->addend;
            uint8_t *dp = data_copy + (size_t)dr->offset;
            for (size_t k = 0u; k < 8u; k++) {
                dp[k] = (uint8_t)((val >> (8u * k)) & 0xffu);
            }
        }
        data_ptr = data_copy;
    }

    for (size_t i = 0u; i < code->fixup_count; i++) {
        const A64Fixup *f = &code->fixups[i];
        if (f->offset > code_len || code_len - f->offset < 4u ||
            (f->offset % 4u) != 0u || !fixup_kind_valid(f->kind)) {
            rc = A64_ERR_BAD_FIXUP;
            goto exec_fail;
        }
        uint64_t target = 0u;
        if (f->target_kind == A64_TARGET_LABEL) {
            if ((size_t)f->label >= code->label_count ||
                !code->labels[f->label].bound) {
                rc = A64_ERR_UNBOUND_LABEL;
                goto exec_fail;
            }
            target = text_vaddr + (uint64_t)code->labels[f->label].offset;
        } else if (f->target_kind == A64_TARGET_SYMBOL) {
            size_t idx = 0u;
            rc = find_symbol(spec->symbols, spec->symbol_count, f->symbol,
                             &idx);
            if (rc != A64_OK) {
                goto exec_fail;
            }
            const A64Symbol *s = &spec->symbols[idx];
            switch (s->section) {
            case A64_SEC_TEXT:
                target = text_vaddr + s->value;
                break;
            case A64_SEC_DATA:
                if (spec->data_len == 0u) {
                    rc = A64_ERR_BAD_SYMBOL;
                    goto exec_fail;
                }
                target = data_vaddr + s->value;
                break;
            case A64_SEC_BSS:
                if (spec->bss_size == 0u) {
                    rc = A64_ERR_BAD_SYMBOL;
                    goto exec_fail;
                }
                target = bss_vaddr + s->value;
                break;
            case A64_SEC_ABS:
                target = s->value;
                break;
            default:
                rc = A64_ERR_BAD_SYMBOL;
                goto exec_fail;
            }
        } else {
            rc = A64_ERR_BAD_FIXUP;
            goto exec_fail;
        }
        rc = apply_fixup(text_copy, code_len, f->offset, f->kind, target,
                         text_vaddr + (uint64_t)f->offset, f->addend);
        if (rc != A64_OK) {
            goto exec_fail;
        }
    }

    /* Optional section metadata (only when at least one debug/eht metadata
     * section is supplied; the bare freestanding image keeps the minimal
     * header-only layout). */
    const char *meta_src_name[5] = {".debug_line", ".debug_info",
                                    ".debug_abbrev", ".debug_str",
                                    ".eh_frame"};
    const uint8_t *meta_src_data[5] = {spec->debug_line, spec->debug_info,
                                       spec->debug_abbrev, spec->debug_str,
                                       spec->eh_frame};
    size_t meta_src_len[5] = {spec->debug_line_len, spec->debug_info_len,
                              spec->debug_abbrev_len, spec->debug_str_len,
                              spec->eh_frame_len};
    size_t meta_src_align[5] = {1u, 1u, 1u, 1u, 8u};
    const char *meta_name[6];
    const uint8_t *meta_data[6];
    size_t meta_len[6];
    size_t meta_align[6];
    size_t meta_off[6];
    uint32_t meta_shname[6];
    size_t meta_count = 0u;
    for (size_t i = 0u; i < 5u; i++) {
        if (meta_src_len[i] == 0u) {
            continue;
        }
        meta_name[meta_count] = meta_src_name[i];
        meta_data[meta_count] = meta_src_data[i];
        meta_len[meta_count] = meta_src_len[i];
        meta_align[meta_count] = meta_src_align[i];
        meta_off[meta_count] = 0u;
        meta_shname[meta_count] = 0u;
        meta_count++;
    }
    size_t eh_meta_idx = SIZE_MAX;
    for (size_t i = 0u; i < meta_count; i++) {
        if (strcmp(meta_name[i], ".eh_frame") == 0) {
            eh_meta_idx = i;
        }
    }
    size_t eh_hdr_idx = SIZE_MAX;
    if (eh_meta_idx != SIZE_MAX) {
        size_t hdr_len = 0u;
        rc = arm_eh_hdr_length(meta_data[eh_meta_idx], meta_len[eh_meta_idx],
                               &hdr_len);
        if (rc != A64_OK) {
            free(text_copy);
            return rc;
        }
        meta_name[meta_count] = ".eh_frame_hdr";
        meta_data[meta_count] = NULL;
        meta_len[meta_count] = hdr_len;
        meta_align[meta_count] = 8u;
        meta_off[meta_count] = 0u;
        meta_shname[meta_count] = 0u;
        eh_hdr_idx = meta_count;
        meta_count++;
    }
    uint8_t *eh_hdr_bytes = NULL;
    int have_meta = meta_count > 0u;
    OutBuf shstr;
    OutBuf shdrs;
    memset(&shstr, 0, sizeof shstr);
    memset(&shdrs, 0, sizeof shdrs);
    size_t const nshdr = 6u + meta_count;
    uint32_t n_text = 0u, n_rodata = 0u, n_data = 0u, n_bss = 0u;
    uint32_t n_shstr = 0u;
    size_t shstr_off = 0u, shoff = 0u;
    size_t final_len = total_file;
    int place_in_gap = 0;
    if (have_meta) {
        rc = out_put_u8(&shstr, 0u);
        if (rc == A64_OK) rc = add_strtab(&shstr, ".text", &n_text);
        if (rc == A64_OK) rc = add_strtab(&shstr, ".rodata", &n_rodata);
        if (rc == A64_OK) rc = add_strtab(&shstr, ".data", &n_data);
        if (rc == A64_OK) rc = add_strtab(&shstr, ".bss", &n_bss);
        for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
            rc = add_strtab(&shstr, meta_name[i], &meta_shname[i]);
        }
        if (rc == A64_OK)
            rc = add_strtab(&shstr, ".shstrtab", &n_shstr);
        if (rc != A64_OK) {
            free(shstr.data);
            free(text_copy);
            return rc;
        }
        /* Try the unused file gap between the RX payload and the
         * page-aligned RW segment first so small executables keep their
         * 4 KiB budget; otherwise append metadata after the payload. */
        size_t cur = rx_end;
        int fit = has_rw && rw_off > rx_end;
        if (fit) {
            for (size_t i = 0u; i < meta_count; i++) {
                size_t al = meta_align[i];
                size_t rem = cur % al;
                if (rem != 0u) {
                    size_t pad = al - rem;
                    if (pad > SIZE_MAX - cur) {
                        fit = 0;
                        break;
                    }
                    cur += pad;
                }
                meta_off[i] = cur;
                if (meta_len[i] > SIZE_MAX - cur) {
                    fit = 0;
                    break;
                }
                cur += meta_len[i];
            }
            if (fit) {
                shstr_off = cur;
                if (shstr.len > SIZE_MAX - cur) {
                    fit = 0;
                } else {
                    cur += shstr.len;
                    size_t al = 0u;
                    if (align_up_size(cur, 8u, &al) != A64_OK ||
                        al > rw_off || rw_off - al < nshdr * 64u) {
                        fit = 0;
                    } else {
                        shoff = al;
                        final_len = total_file;
                    }
                }
            }
        }
        if (fit) {
            place_in_gap = 1;
        } else {
            cur = total_file;
            for (size_t i = 0u; i < meta_count; i++) {
                size_t al = meta_align[i];
                size_t rem = cur % al;
                if (rem != 0u) {
                    size_t pad = al - rem;
                    if (pad > SIZE_MAX - cur) {
                        free(shstr.data);
                        free(text_copy);
                        return A64_ERR_TOO_LARGE;
                    }
                    cur += pad;
                }
                meta_off[i] = cur;
                if (meta_len[i] > SIZE_MAX - cur) {
                    free(shstr.data);
                    free(text_copy);
                    return A64_ERR_TOO_LARGE;
                }
                cur += meta_len[i];
            }
            shstr_off = cur;
            if (shstr.len > SIZE_MAX - cur) {
                free(shstr.data);
                free(text_copy);
                return A64_ERR_TOO_LARGE;
            }
            cur += shstr.len;
            size_t al = 0u;
            if (align_up_size(cur, 8u, &al) != A64_OK ||
                al > SIZE_MAX - nshdr * 64u) {
                free(shstr.data);
                free(text_copy);
                return A64_ERR_TOO_LARGE;
            }
            shoff = al;
            final_len = shoff + nshdr * 64u;
        }
        if (eh_hdr_idx != SIZE_MAX) {
            uint64_t eh_vaddr = base + (uint64_t)meta_off[eh_meta_idx];
            uint64_t hdr_vaddr = base + (uint64_t)meta_off[eh_hdr_idx];
            size_t built_len = 0u;
            rc = arm_eh_hdr_build(meta_data[eh_meta_idx],
                                  meta_len[eh_meta_idx], eh_vaddr,
                                  hdr_vaddr, &eh_hdr_bytes, &built_len);
            if (rc != A64_OK) {
                free(shstr.data);
                free(text_copy);
                return rc;
            }
            if (built_len != meta_len[eh_hdr_idx]) {
                free(eh_hdr_bytes);
                free(shstr.data);
                free(text_copy);
                return A64_ERR_TOO_LARGE;
            }
            meta_data[eh_hdr_idx] = eh_hdr_bytes;
        }
        size_t bss_off = has_rw
                             ? rw_off + (data_in_rw ? spec->data_len : 0u)
                             : 0u;
        rc = put_shdr_addr(&shdrs, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u);
        if (rc == A64_OK)
            rc = put_shdr_addr(&shdrs, n_text, 1u, UINT64_C(0x6), text_vaddr,
                               code_off, code_len, 0u, 0u, 4u, 0u);
        if (rc == A64_OK)
            rc = put_shdr_addr(&shdrs, n_rodata, 1u, UINT64_C(0x2),
                               data_in_rx ? data_vaddr : 0u,
                               data_in_rx ? data_off : 0u,
                               data_in_rx ? spec->data_len : 0u,
                               0u, 0u, 8u, 0u);
        if (rc == A64_OK)
            rc = put_shdr_addr(&shdrs, n_data, 1u, UINT64_C(0x3),
                               data_in_rw ? data_vaddr : 0u,
                               data_in_rw ? rw_off : 0u,
                               data_in_rw ? spec->data_len : 0u,
                               0u, 0u, 8u, 0u);
        if (rc == A64_OK)
            rc = put_shdr_addr(&shdrs, n_bss, 8u, UINT64_C(0x3), bss_vaddr,
                               bss_off, spec->bss_size, 0u, 0u, 8u, 0u);
        for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
            uint64_t maddr = (i == eh_meta_idx || i == eh_hdr_idx)
                                 ? base + (uint64_t)meta_off[i]
                                 : 0u;
            rc = put_shdr_addr(&shdrs, meta_shname[i], 1u, 0u, maddr,
                               meta_off[i], meta_len[i], 0u, 0u,
                               meta_align[i], 0u);
        }
        if (rc == A64_OK)
            rc = put_shdr_addr(&shdrs, n_shstr, 3u, 0u, 0u, shstr_off,
                               shstr.len, 0u, 0u, 1u, 0u);
        if (rc != A64_OK) {
            free(eh_hdr_bytes);
            free(shstr.data);
            free(shdrs.data);
            free(text_copy);
            return rc;
        }
    }

    OutBuf file;
    memset(&file, 0, sizeof file);
    rc = put_ehdr(&file, 2u, text_vaddr + spec->entry, 64u,
                  have_meta ? (uint64_t)shoff : 0u, 56u, phnum,
                  have_meta ? 64u : 0u, have_meta ? (uint16_t)nshdr : 0u,
                  have_meta ? (uint16_t)(5u + meta_count) : 0u);
    if (rc == A64_OK) {
        rc = put_phdr(&file, 1u, 5u, 0u, base, (uint64_t)rx_end,
                      (uint64_t)rx_end, 0x1000u);
    }
    if (rc == A64_OK && has_rw) {
        rc = put_phdr(&file, 1u, 6u, (uint64_t)rw_off, rw_vaddr, rw_filesz,
                      rw_memsz, 0x1000u);
    }
    if (rc == A64_OK) rc = out_put(&file, text_copy, code_len);
    if (rc == A64_OK && data_in_rx)
        rc = out_put(&file, data_ptr, spec->data_len);
    if (rc == A64_OK && have_meta && place_in_gap) {
        for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
            rc = out_pad_to(&file, meta_off[i]);
            if (rc == A64_OK)
                rc = out_put(&file, meta_data[i], meta_len[i]);
        }
        if (rc == A64_OK) rc = out_pad_to(&file, shstr_off);
        if (rc == A64_OK)
            rc = out_put(&file, shstr.data, shstr.len);
        if (rc == A64_OK) rc = out_pad_to(&file, shoff);
        if (rc == A64_OK) rc = out_put(&file, shdrs.data, shdrs.len);
    }
    if (rc == A64_OK && has_rw) rc = out_pad_to(&file, rw_off);
    if (rc == A64_OK && data_in_rw)
        rc = out_put(&file, data_ptr, spec->data_len);
    if (rc == A64_OK && have_meta && !place_in_gap) {
        for (size_t i = 0u; rc == A64_OK && i < meta_count; i++) {
            rc = out_pad_to(&file, meta_off[i]);
            if (rc == A64_OK)
                rc = out_put(&file, meta_data[i], meta_len[i]);
        }
        if (rc == A64_OK) rc = out_pad_to(&file, shstr_off);
        if (rc == A64_OK)
            rc = out_put(&file, shstr.data, shstr.len);
        if (rc == A64_OK) rc = out_pad_to(&file, shoff);
        if (rc == A64_OK) rc = out_put(&file, shdrs.data, shdrs.len);
    }
    free(shstr.data);
    free(shdrs.data);
    free(eh_hdr_bytes);
    if (rc != A64_OK || file.len != final_len) {
        if (rc == A64_OK) {
            rc = A64_ERR_TOO_LARGE;
        }
        free(file.data);
        free(text_copy);
        return rc;
    }
    free(data_copy);
    free(text_copy);
    *out_buf = file.data;
    *out_len = file.len;
    return A64_OK;

exec_fail:
    free(data_copy);
    free(text_copy);
    return rc;
}

void a64_buf_free(uint8_t *buf)
{
    free(buf);
}
