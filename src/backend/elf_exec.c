/*
 * elf_exec.c — deterministic ELF64 x86-64 executable emitter and built-in
 * static linker.
 *
 * See backend/elf_exec.h for the public contract.  This file deliberately
 * depends only on the C standard library and emits every byte itself; there
 * is no host tool invocation and no timestamp/build-id/random data.
 */
#include "backend/elf_exec.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ELF_HDR_SIZE 64u
#define ELF_PHDR_SIZE 56u
#define ELF_SHDR_SIZE 64u
#define ELF_SYM_SIZE 24u
#define ELF_RELA_SIZE 24u
#define ELF_PAGE_SIZE 0x1000u

#define ET_REL 1u
#define ET_EXEC 2u
#define EM_X86_64 62u

#define PT_LOAD 1u
#define PF_X 1u
#define PF_W 2u
#define PF_R 4u

#define SHT_NULL 0u
#define SHT_PROGBITS 1u
#define SHT_SYMTAB 2u
#define SHT_STRTAB 3u
#define SHT_RELA 4u
#define SHT_NOBITS 8u
#define SHT_REL 9u

#define SHF_WRITE 0x1u
#define SHF_ALLOC 0x2u
#define SHF_EXECINSTR 0x4u
#define SHF_INFO_LINK 0x40u

#define SHN_UNDEF 0u
#define SHN_ABS 0xfff1u
#define SHN_COMMON 0xfff2u
#define SHN_XINDEX 0xffffu

#define STB_LOCAL 0u
#define STB_GLOBAL 1u
#define STB_WEAK 2u
#define STB_GNU_UNIQUE 10u

#define STT_NOTYPE 0u
#define STT_OBJECT 1u
#define STT_FUNC 2u
#define STT_SECTION 3u

/* x86-64 relocation types understood by the static linker. */
#define R_X86_64_NONE 0u
#define R_X86_64_64 1u
#define R_X86_64_PC32 2u
#define R_X86_64_PLT32 4u
#define R_X86_64_GOTPCREL 9u
#define R_X86_64_32 10u
#define R_X86_64_32S 11u
#define R_X86_64_PC64 24u
#define R_X86_64_GOTPCRELX 41u
#define R_X86_64_REX_GOTPCRELX 42u

/* Section group indices used by the linker. */
enum {
    GRP_TEXT = 0,
    GRP_RODATA = 1,
    GRP_DATA = 2,
    GRP_BSS = 3,
    GRP_COUNT = 4
};

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buf;

typedef struct {
    uint64_t base;
    uint64_t startup_len;
    int writable;
    unsigned phnum;
    uint64_t header_size;
    uint64_t text_off;
    uint64_t text_sec_vaddr;
    uint64_t text_vaddr;
    uint64_t rodata_off;
    uint64_t rodata_vaddr;
    uint64_t rx_end;
    uint64_t data_off;
    uint64_t data_vaddr;
    uint64_t bss_vaddr;
    uint64_t rw_filesz;
    uint64_t rw_memsz;
    uint64_t load_file_end;
    uint64_t bss_align;
    uint64_t bss_align_eff;
} ExecLayout;

/* --------------------------------------------------------------------- */
/* Small byte buffer and encoding helpers                                 */
/* --------------------------------------------------------------------- */

static int buf_reserve(Buf *b, size_t extra)
{
    if (extra > SIZE_MAX - b->len) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    size_t need = b->len + extra;
    if (need <= b->cap) {
        return ELF_EXEC_OK;
    }
    size_t cap = b->cap == 0u ? 256u : b->cap;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    uint8_t *p = (uint8_t *)realloc(b->data, cap);
    if (p == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    b->data = p;
    b->cap = cap;
    return ELF_EXEC_OK;
}

static int buf_put(Buf *b, const void *src, size_t n)
{
    int rc = buf_reserve(b, n);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (n > 0u) {
        memcpy(b->data + b->len, src, n);
        b->len += n;
    }
    return ELF_EXEC_OK;
}

static int buf_u8(Buf *b, uint8_t v)
{
    return buf_put(b, &v, 1u);
}

static int buf_u16(Buf *b, uint16_t v)
{
    uint8_t p[2];
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    return buf_put(b, p, 2u);
}

static int buf_u32(Buf *b, uint32_t v)
{
    uint8_t p[4];
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
    return buf_put(b, p, 4u);
}

static int buf_u64(Buf *b, uint64_t v)
{
    uint8_t p[8];
    for (unsigned i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((v >> (i * 8u)) & 0xffu);
    }
    return buf_put(b, p, 8u);
}

static int buf_zeros(Buf *b, size_t n)
{
    int rc = buf_reserve(b, n);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (n > 0u) {
        memset(b->data + b->len, 0, n);
        b->len += n;
    }
    return ELF_EXEC_OK;
}

static int buf_pad_to(Buf *b, uint64_t off)
{
    if (off < (uint64_t)b->len) {
        return ELF_EXEC_ERR_INVALID;
    }
    uint64_t delta = off - (uint64_t)b->len;
    if (delta > (uint64_t)SIZE_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    return buf_zeros(b, (size_t)delta);
}

static void buf_free(Buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0u;
    b->cap = 0u;
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const uint8_t *p)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < 8u; i++) {
        v |= (uint64_t)p[i] << (i * 8u);
    }
    return v;
}

static int64_t rd_i64(const uint8_t *p)
{
    uint64_t u = rd_u64(p);
    int64_t v;
    memcpy(&v, &u, sizeof v);
    return v;
}

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void wr_u64(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((v >> (i * 8u)) & 0xffu);
    }
}

static int append_uleb(Buf *b, uint64_t v)
{
    do {
        uint8_t byte = (uint8_t)(v & 0x7fu);
        v >>= 7;
        if (v != 0u) {
            byte = (uint8_t)(byte | 0x80u);
        }
        int rc = buf_u8(b, byte);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    } while (v != 0u);
    return ELF_EXEC_OK;
}

static int append_sleb(Buf *b, int64_t value)
{
    int64_t v = value;
    for (;;) {
        uint8_t byte = (uint8_t)((uint64_t)v & 0x7fu);
        v >>= 7;
        int sign = (int)(byte & 0x40u) != 0;
        int done = (v == 0 && !sign) || (v == -1 && sign);
        if (!done) {
            byte = (uint8_t)(byte | 0x80u);
        }
        int rc = buf_u8(b, byte);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (done) {
            break;
        }
    }
    return ELF_EXEC_OK;
}

static int align_up_u64(uint64_t v, uint64_t a, uint64_t *out)
{
    if (a == 0u) {
        a = 1u;
    }
    uint64_t rem = v % a;
    if (rem == 0u) {
        *out = v;
        return ELF_EXEC_OK;
    }
    if (v > UINT64_MAX - (a - rem)) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *out = v + (a - rem);
    return ELF_EXEC_OK;
}

static int add_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (a > UINT64_MAX - b) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *out = a + b;
    return ELF_EXEC_OK;
}

static int is_power_of_two(uint64_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

static int u64_to_u32(uint64_t v, uint32_t *out)
{
    if (v > (uint64_t)UINT32_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *out = (uint32_t)v;
    return ELF_EXEC_OK;
}

/* --------------------------------------------------------------------- */
/* Shared executable layout                                               */
/* --------------------------------------------------------------------- */

static int compute_layout(uint64_t base, size_t startup_len, size_t text_size,
                          size_t rodata_size, size_t data_size,
                          size_t bss_size, size_t bss_align,
                          ExecLayout *lay)
{
    memset(lay, 0, sizeof *lay);
    if (base == 0u) {
        base = (uint64_t)ELF_EXEC_DEFAULT_BASE;
    }
    if (base % (uint64_t)ELF_PAGE_SIZE != 0u || base == 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    uint64_t bss_align_eff = bss_align == 0u ? 16u : (uint64_t)bss_align;
    if (!is_power_of_two(bss_align_eff)) {
        return ELF_EXEC_ERR_INVALID;
    }
    lay->base = base;
    lay->startup_len = (uint64_t)startup_len;
    lay->bss_align = (uint64_t)bss_align;
    lay->bss_align_eff = bss_align_eff;
    lay->writable = (data_size > 0u || bss_size > 0u) ? 1 : 0;
    lay->phnum = lay->writable ? 2u : 1u;
    lay->header_size = (uint64_t)ELF_HDR_SIZE +
                       (uint64_t)lay->phnum * (uint64_t)ELF_PHDR_SIZE;

    int rc = align_up_u64(lay->header_size, 16u, &lay->text_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = add_u64(base, lay->text_off, &lay->text_sec_vaddr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = add_u64(lay->text_sec_vaddr, lay->startup_len, &lay->text_vaddr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    uint64_t text_end = 0;
    rc = add_u64(lay->text_off, lay->startup_len, &text_end);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = add_u64(text_end, (uint64_t)text_size, &text_end);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = align_up_u64(text_end, 8u, &lay->rodata_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = add_u64(base, lay->rodata_off, &lay->rodata_vaddr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = add_u64(lay->rodata_off, (uint64_t)rodata_size, &lay->rx_end);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (lay->writable) {
        rc = align_up_u64(lay->rx_end, (uint64_t)ELF_PAGE_SIZE,
                          &lay->data_off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        rc = add_u64(base, lay->data_off, &lay->data_vaddr);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        uint64_t data_end = 0;
        rc = add_u64(lay->data_vaddr, (uint64_t)data_size, &data_end);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        rc = align_up_u64(data_end, bss_align_eff, &lay->bss_vaddr);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        uint64_t rw_memsz = 0;
        rc = add_u64(lay->bss_vaddr - lay->data_vaddr, (uint64_t)bss_size,
                     &rw_memsz);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        lay->rw_filesz = (uint64_t)data_size;
        lay->rw_memsz = rw_memsz;
        rc = add_u64(lay->data_off, (uint64_t)data_size,
                     &lay->load_file_end);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    } else {
        lay->data_off = lay->rx_end;
        rc = add_u64(base, lay->rx_end, &lay->data_vaddr);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        lay->bss_vaddr = lay->data_vaddr;
        lay->rw_filesz = 0u;
        lay->rw_memsz = 0u;
        lay->load_file_end = lay->rx_end;
    }
    /* Keep the image comfortably inside canonical user space so signed
     * 32-bit relocation arithmetic is well-defined. */
    uint64_t end_addr = 0;
    rc = add_u64(lay->data_vaddr, lay->rw_memsz > 0u ? lay->rw_memsz :
                                                       lay->rw_filesz,
                 &end_addr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (end_addr > 0x00007fffffffffffULL) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    return ELF_EXEC_OK;
}

/* --------------------------------------------------------------------- */
/* Symbol table helpers shared by emitter and linker                      */
/* --------------------------------------------------------------------- */

typedef struct {
    const char *name;
    uint8_t bind;
    uint8_t type;
    uint8_t other;
    uint16_t shndx;
    uint64_t value;
    uint64_t size;
} OutSym;

typedef struct {
    OutSym *syms;
    size_t count;
    size_t cap;
} OutSymVec;

static void outsym_free(OutSymVec *v)
{
    free(v->syms);
    v->syms = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static int outsym_push(OutSymVec *v, OutSym s)
{
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 16u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof(OutSym)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        OutSym *p = (OutSym *)realloc(v->syms, ncap * sizeof(OutSym));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        v->syms = p;
        v->cap = ncap;
    }
    v->syms[v->count++] = s;
    return ELF_EXEC_OK;
}

/* Serialize a symbol vector into .symtab/.strtab.  Syms must already have
 * locals before globals; first_global is the index of the first global
 * symbol. */
static int serialize_symtab(const OutSymVec *v, size_t first_global,
                            Buf *symtab, Buf *strtab)
{
    Buf st = { NULL, 0u, 0u };
    Buf str = { NULL, 0u, 0u };
    int rc = buf_u8(&str, 0u);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    uint32_t *name_off = NULL;
    if (v->count > 0u) {
        name_off = (uint32_t *)calloc(v->count, sizeof *name_off);
        if (name_off == NULL) {
            buf_free(&str);
            return ELF_EXEC_ERR_NOMEM;
        }
    }
    for (size_t i = 0; i < v->count; i++) {
        const OutSym *s = &v->syms[i];
        if (s->name != NULL && s->name[0] != '\0') {
            size_t n = strlen(s->name) + 1u;
            if (str.len > (size_t)UINT32_MAX) {
                free(name_off);
                buf_free(&str);
                return ELF_EXEC_ERR_TOO_LARGE;
            }
            name_off[i] = (uint32_t)str.len;
            rc = buf_put(&str, s->name, n);
            if (rc != ELF_EXEC_OK) {
                free(name_off);
                buf_free(&str);
                return rc;
            }
        }
    }
    for (size_t i = 0; i < v->count; i++) {
        const OutSym *s = &v->syms[i];
        uint8_t info = (uint8_t)((s->bind << 4) | (s->type & 0x0fu));
        rc = buf_u32(&st, name_off[i]);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&st, info);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&st, s->other);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u16(&st, s->shndx);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&st, s->value);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&st, s->size);
        }
        if (rc != ELF_EXEC_OK) {
            break;
        }
    }
    free(name_off);
    if (rc != ELF_EXEC_OK) {
        buf_free(&st);
        buf_free(&str);
        return rc;
    }
    (void)first_global;
    *symtab = st;
    *strtab = str;
    return ELF_EXEC_OK;
}

/* --------------------------------------------------------------------- */
/* Debug line (.debug_line, DWARF v4)                                     */
/* --------------------------------------------------------------------- */

typedef struct {
    uint32_t offset;
    uint32_t line;
    uint32_t column;
    size_t order;
} LineRow;

static int line_row_cmp(const void *pa, const void *pb)
{
    const LineRow *a = (const LineRow *)pa;
    const LineRow *b = (const LineRow *)pb;
    if (a->offset < b->offset) {
        return -1;
    }
    if (a->offset > b->offset) {
        return 1;
    }
    if (a->order < b->order) {
        return -1;
    }
    if (a->order > b->order) {
        return 1;
    }
    return 0;
}

static int build_debug_line(const ElfExecImage *image, const ExecLayout *lay,
                            Buf *out)
{
    static const uint8_t std_lens[12] = {
        0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1
    };
    LineRow *rows = NULL;
    if (image->line_count > 0u) {
        rows = (LineRow *)calloc(image->line_count, sizeof *rows);
        if (rows == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        for (size_t i = 0; i < image->line_count; i++) {
            rows[i].offset = image->lines[i].offset;
            rows[i].line = image->lines[i].line == 0u
                               ? 1u
                               : image->lines[i].line;
            rows[i].column = image->lines[i].column;
            rows[i].order = i;
        }
        qsort(rows, image->line_count, sizeof *rows, line_row_cmp);
    }
    const char *file = image->debug_file;
    if (file == NULL || file[0] == '\0') {
        file = "<unknown>";
    }

    Buf body = { NULL, 0u, 0u };
    int rc = buf_u16(&body, 4u); /* DWARF version */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&body, 0u); /* header_length placeholder */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 1u); /* minimum_instruction_length */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 1u); /* maximum_operations_per_instruction */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 1u); /* default_is_stmt */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, (uint8_t)(int8_t)-5); /* line_base */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 14u); /* line_range */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 13u); /* opcode_base */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(&body, std_lens, sizeof std_lens);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 0u); /* include_directories terminator */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(&body, file, strlen(file) + 1u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 0u); /* directory index */
    }
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 0u); /* mtime (deterministic) */
    }
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 0u); /* file size (deterministic) */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 0u); /* file_names terminator */
    }
    if (rc != ELF_EXEC_OK) {
        free(rows);
        buf_free(&body);
        return rc;
    }
    uint64_t header_len = (uint64_t)body.len - 6u;
    uint32_t header_len32;
    rc = u64_to_u32(header_len, &header_len32);
    if (rc != ELF_EXEC_OK) {
        free(rows);
        buf_free(&body);
        return rc;
    }
    wr_u32(body.data + 2u, header_len32);

    uint64_t first_addr = lay->text_vaddr;
    if (image->line_count > 0u) {
        first_addr += (uint64_t)rows[0].offset;
    }
    /* DW_LNE_set_address */
    rc = buf_u8(&body, 0u);
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 9u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 2u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&body, first_addr);
    }
    uint64_t cur_addr = first_addr;
    uint32_t cur_line = 1u;
    uint32_t cur_col = 0u;
    for (size_t i = 0; rc == ELF_EXEC_OK && i < image->line_count; i++) {
        uint64_t addr = lay->text_vaddr + (uint64_t)rows[i].offset;
        if (addr > cur_addr) {
            rc = buf_u8(&body, 2u); /* DW_LNS_advance_pc */
            if (rc == ELF_EXEC_OK) {
                rc = append_uleb(&body, addr - cur_addr);
            }
            cur_addr = addr;
        }
        if (rc == ELF_EXEC_OK && rows[i].line != cur_line) {
            int64_t delta = (int64_t)rows[i].line - (int64_t)cur_line;
            rc = buf_u8(&body, 3u); /* DW_LNS_advance_line */
            if (rc == ELF_EXEC_OK) {
                rc = append_sleb(&body, delta);
            }
            cur_line = rows[i].line;
        }
        if (rc == ELF_EXEC_OK && rows[i].column != cur_col) {
            rc = buf_u8(&body, 5u); /* DW_LNS_set_column */
            if (rc == ELF_EXEC_OK) {
                rc = append_uleb(&body, (uint64_t)rows[i].column);
            }
            cur_col = rows[i].column;
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&body, 1u); /* DW_LNS_copy */
        }
    }
    if (rc == ELF_EXEC_OK) {
        /* DW_LNE_end_sequence */
        rc = buf_u8(&body, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 1u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 1u);
    }
    free(rows);
    if (rc != ELF_EXEC_OK) {
        buf_free(&body);
        return rc;
    }
    uint32_t unit_len32;
    rc = u64_to_u32((uint64_t)body.len, &unit_len32);
    if (rc != ELF_EXEC_OK) {
        buf_free(&body);
        return rc;
    }
    rc = buf_u32(out, unit_len32);
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(out, body.data, body.len);
    }
    buf_free(&body);
    return rc;
}

/* --------------------------------------------------------------------- */
/* Section header table helpers                                           */
/* --------------------------------------------------------------------- */

typedef struct {
    uint32_t name;
    uint32_t type;
    uint64_t flags;
    uint64_t addr;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t addralign;
    uint64_t entsize;
} Shdr;

static int buf_shdr(Buf *b, const Shdr *sh)
{
    int rc = buf_u32(b, sh->name);
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(b, sh->type);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->flags);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->addr);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->offset);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(b, sh->link);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(b, sh->info);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->addralign);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->entsize);
    }
    return rc;
}

static int shstr_add(Buf *b, const char *s, uint32_t *off_out)
{
    if (b->len > (size_t)UINT32_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *off_out = (uint32_t)b->len;
    return buf_put(b, s, strlen(s) + 1u);
}

/* --------------------------------------------------------------------- */
/* Direct executable emitter                                              */
/* --------------------------------------------------------------------- */

/* Generated _start:
 *   31 ed             xor ebp, ebp
 *   5f                pop rdi             ; argc
 *   48 89 e6          mov rsi, rsp        ; argv
 *   48 83 e4 f0       and rsp, -16        ; 16-byte stack alignment
 *   e8 <disp32>       call main
 *   89 c7             mov edi, eax
 *   b8 3c 00 00 00    mov eax, 60         ; exit
 *   0f 05             syscall
 *   0f 0b             ud2
 */
static const uint8_t k_startup_template[26] = {
    0x31u, 0xedu, 0x5fu, 0x48u, 0x89u, 0xe6u, 0x48u, 0x83u, 0xe4u,
    0xf0u, 0xe8u, 0x00u, 0x00u, 0x00u, 0x00u, 0x89u, 0xc7u, 0xb8u,
    0x3cu, 0x00u, 0x00u, 0x00u, 0x0fu, 0x05u, 0x0fu, 0x0bu
};

static int validate_image(const ElfExecImage *image)
{
    if (image == NULL) {
        return ELF_EXEC_ERR_INVALID;
    }
    if ((image->text_size > 0u && image->text == NULL) ||
        (image->rodata_size > 0u && image->rodata == NULL) ||
        (image->data_size > 0u && image->data == NULL) ||
        (image->symbol_count > 0u && image->symbols == NULL) ||
        (image->line_count > 0u && image->lines == NULL)) {
        return ELF_EXEC_ERR_INVALID;
    }
    unsigned known = ELF_EXEC_OPT_SECTION_TABLE |
                     ELF_EXEC_OPT_SYMBOL_TABLE | ELF_EXEC_OPT_DEBUG_LINE;
    if ((image->options & ~known) != 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    if (image->entry_mode == ELF_EXEC_ENTRY_STARTUP_MAIN) {
        if (image->text_size == 0u || image->main_offset >= image->text_size) {
            return ELF_EXEC_ERR_RANGE;
        }
    } else if (image->entry_mode == ELF_EXEC_ENTRY_EXPLICIT) {
        if (image->text_size == 0u ||
            image->entry_offset >= image->text_size) {
            return ELF_EXEC_ERR_RANGE;
        }
    } else {
        return ELF_EXEC_ERR_INVALID;
    }
    for (size_t i = 0; i < image->symbol_count; i++) {
        const ElfExecSymbol *s = &image->symbols[i];
        if (s->section < ELF_EXEC_SECTION_TEXT ||
            s->section > ELF_EXEC_SECTION_ABS) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (s->bind < ELF_EXEC_SYM_LOCAL || s->bind > ELF_EXEC_SYM_WEAK) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (s->type > ELF_EXEC_TYPE_SECTION) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (s->section == ELF_EXEC_SECTION_TEXT) {
            if (s->value > (uint64_t)image->text_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        } else if (s->section == ELF_EXEC_SECTION_RODATA) {
            if (s->value > (uint64_t)image->rodata_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        } else if (s->section == ELF_EXEC_SECTION_DATA) {
            if (s->value > (uint64_t)image->data_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        } else if (s->section == ELF_EXEC_SECTION_BSS) {
            if (s->value > (uint64_t)image->bss_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        }
    }
    return ELF_EXEC_OK;
}

static int image_has_symbol_named(const ElfExecImage *image, const char *name)
{
    for (size_t i = 0; i < image->symbol_count; i++) {
        const char *sn = image->symbols[i].name;
        if (sn != NULL && strcmp(sn, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int build_exec_symtab(const ElfExecImage *image, const ExecLayout *lay,
                             Buf *symtab, Buf *strtab, uint32_t *first_global)
{
    OutSymVec vec;
    memset(&vec, 0, sizeof vec);
    OutSym null_sym;
    memset(&null_sym, 0, sizeof null_sym);
    int rc = outsym_push(&vec, null_sym);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    size_t local_count = 0u;
    for (int pass = 0; pass < 2 && rc == ELF_EXEC_OK; pass++) {
        int want_local = pass == 0;
        for (size_t i = 0; i < image->symbol_count && rc == ELF_EXEC_OK;
             i++) {
            const ElfExecSymbol *s = &image->symbols[i];
            if ((s->bind == ELF_EXEC_SYM_LOCAL) != want_local) {
                continue;
            }
            OutSym o;
            memset(&o, 0, sizeof o);
            o.name = s->name == NULL ? "" : s->name;
            o.bind = (uint8_t)s->bind;
            o.type = (uint8_t)s->type;
            o.size = s->size;
            switch (s->section) {
            case ELF_EXEC_SECTION_TEXT:
                o.shndx = 1u;
                o.value = lay->text_vaddr + s->value;
                break;
            case ELF_EXEC_SECTION_RODATA:
                o.shndx = 2u;
                o.value = lay->rodata_vaddr + s->value;
                break;
            case ELF_EXEC_SECTION_DATA:
                o.shndx = 3u;
                o.value = lay->data_vaddr + s->value;
                break;
            case ELF_EXEC_SECTION_BSS:
                o.shndx = 4u;
                o.value = lay->bss_vaddr + s->value;
                break;
            default:
                o.shndx = SHN_ABS;
                o.value = s->value;
                break;
            }
            rc = outsym_push(&vec, o);
            if (rc == ELF_EXEC_OK && want_local) {
                local_count++;
            }
        }
        if (pass == 0 && rc == ELF_EXEC_OK &&
            image->entry_mode == ELF_EXEC_ENTRY_STARTUP_MAIN) {
            if (!image_has_symbol_named(image, "_start")) {
                OutSym o;
                memset(&o, 0, sizeof o);
                o.name = "_start";
                o.bind = STB_GLOBAL;
                o.type = STT_FUNC;
                o.shndx = 1u;
                o.value = lay->text_sec_vaddr;
                o.size = lay->startup_len;
                rc = outsym_push(&vec, o);
            }
            if (rc == ELF_EXEC_OK &&
                !image_has_symbol_named(image, "main")) {
                OutSym o;
                memset(&o, 0, sizeof o);
                o.name = "main";
                o.bind = STB_GLOBAL;
                o.type = STT_FUNC;
                o.shndx = 1u;
                o.value = lay->text_vaddr + (uint64_t)image->main_offset;
                o.size = 0u;
                rc = outsym_push(&vec, o);
            }
        }
    }
    if (rc != ELF_EXEC_OK) {
        outsym_free(&vec);
        return rc;
    }
    *first_global = (uint32_t)(1u + local_count);
    rc = serialize_symtab(&vec, 1u + local_count, symtab, strtab);
    outsym_free(&vec);
    return rc;
}

int elf_exec_emit(const ElfExecImage *image, uint8_t **out_buf,
                  size_t *out_len)
{
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (out_buf == NULL || out_len == NULL) {
        return ELF_EXEC_ERR_INVALID;
    }
    int rc = validate_image(image);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    size_t startup_len =
        image->entry_mode == ELF_EXEC_ENTRY_STARTUP_MAIN ? 26u : 0u;
    ExecLayout lay;
    rc = compute_layout(image->base_vaddr == 0u
                            ? (uint64_t)ELF_EXEC_DEFAULT_BASE
                            : image->base_vaddr,
                        startup_len, image->text_size, image->rodata_size,
                        image->data_size, image->bss_size, image->bss_align,
                        &lay);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (lay.load_file_end > (uint64_t)SIZE_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    unsigned options = image->options;
    int want_symbols = (options & ELF_EXEC_OPT_SYMBOL_TABLE) != 0u;
    int want_debug = (options & ELF_EXEC_OPT_DEBUG_LINE) != 0u;
    int want_sections =
        (options & (ELF_EXEC_OPT_SECTION_TABLE | ELF_EXEC_OPT_SYMBOL_TABLE |
                    ELF_EXEC_OPT_DEBUG_LINE)) != 0u;

    Buf symtab = { NULL, 0u, 0u };
    Buf strtab = { NULL, 0u, 0u };
    uint32_t first_global = 1u;
    if (want_symbols) {
        rc = build_exec_symtab(image, &lay, &symtab, &strtab, &first_global);
    }
    Buf debug = { NULL, 0u, 0u };
    if (rc == ELF_EXEC_OK && want_debug) {
        rc = build_debug_line(image, &lay, &debug);
    }
    if (rc != ELF_EXEC_OK) {
        buf_free(&symtab);
        buf_free(&strtab);
        buf_free(&debug);
        return rc;
    }

    Buf shstr = { NULL, 0u, 0u };
    Shdr sh[12];
    memset(sh, 0, sizeof sh);
    uint32_t shnum = 0u;
    uint32_t text_idx = 0u, rodata_idx = 0u, data_idx = 0u, bss_idx = 0u;
    uint32_t symtab_idx = 0u, strtab_idx = 0u, debug_idx = 0u;
    uint32_t shstr_idx = 0u;
    uint64_t symtab_off = 0u, strtab_off = 0u, debug_off = 0u;
    uint64_t shstr_off = 0u, shoff = 0u, total_len = lay.load_file_end;
    if (want_sections) {
        rc = buf_u8(&shstr, 0u);
        if (rc != ELF_EXEC_OK) {
            goto cleanup;
        }
        uint32_t n = 1u;
        text_idx = n++;
        rodata_idx = n++;
        data_idx = n++;
        bss_idx = n++;
        if (want_symbols) {
            symtab_idx = n++;
            strtab_idx = n++;
        }
        if (want_debug) {
            debug_idx = n++;
        }
        shstr_idx = n++;
        shnum = n;
        if (shnum > sizeof sh / sizeof sh[0]) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto cleanup;
        }
        /* Reserve section 0 (null) and assign names in index order. */
        for (uint32_t idx = 1u; idx < shnum; idx++) {
            const char *nm = "";
            if (idx == text_idx) {
                nm = ".text";
            } else if (idx == rodata_idx) {
                nm = ".rodata";
            } else if (idx == data_idx) {
                nm = ".data";
            } else if (idx == bss_idx) {
                nm = ".bss";
            } else if (idx == symtab_idx) {
                nm = ".symtab";
            } else if (idx == strtab_idx) {
                nm = ".strtab";
            } else if (idx == debug_idx) {
                nm = ".debug_line";
            } else if (idx == shstr_idx) {
                nm = ".shstrtab";
            }
            rc = shstr_add(&shstr, nm, &sh[idx].name);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
        }
        sh[text_idx].type = SHT_PROGBITS;
        sh[text_idx].flags = SHF_ALLOC | SHF_EXECINSTR;
        sh[text_idx].addr = lay.text_sec_vaddr;
        sh[text_idx].offset = lay.text_off;
        sh[text_idx].size = lay.startup_len + (uint64_t)image->text_size;
        sh[text_idx].addralign = 16u;

        sh[rodata_idx].type = SHT_PROGBITS;
        sh[rodata_idx].flags = SHF_ALLOC;
        sh[rodata_idx].addr = lay.rodata_vaddr;
        sh[rodata_idx].offset = lay.rodata_off;
        sh[rodata_idx].size = (uint64_t)image->rodata_size;
        sh[rodata_idx].addralign = 8u;

        sh[data_idx].type = SHT_PROGBITS;
        sh[data_idx].flags = SHF_ALLOC | SHF_WRITE;
        sh[data_idx].addr = lay.writable ? lay.data_vaddr : 0u;
        sh[data_idx].offset = lay.writable ? lay.data_off : 0u;
        sh[data_idx].size = (uint64_t)image->data_size;
        sh[data_idx].addralign = 8u;

        sh[bss_idx].type = SHT_NOBITS;
        sh[bss_idx].flags = SHF_ALLOC | SHF_WRITE;
        sh[bss_idx].addr = lay.writable ? lay.bss_vaddr : 0u;
        sh[bss_idx].offset =
            lay.writable ? lay.data_off + (lay.bss_vaddr - lay.data_vaddr)
                         : 0u;
        sh[bss_idx].size = (uint64_t)image->bss_size;
        sh[bss_idx].addralign = lay.bss_align_eff;

        if (want_symbols) {
            sh[symtab_idx].type = SHT_SYMTAB;
            sh[symtab_idx].addr = 0u;
            sh[symtab_idx].size = (uint64_t)symtab.len;
            sh[symtab_idx].link = strtab_idx;
            sh[symtab_idx].info = first_global;
            sh[symtab_idx].addralign = 8u;
            sh[symtab_idx].entsize = ELF_SYM_SIZE;

            sh[strtab_idx].type = SHT_STRTAB;
            sh[strtab_idx].size = (uint64_t)strtab.len;
            sh[strtab_idx].addralign = 1u;
        }
        if (want_debug) {
            sh[debug_idx].type = SHT_PROGBITS;
            sh[debug_idx].size = (uint64_t)debug.len;
            sh[debug_idx].addralign = 1u;
        }
        sh[shstr_idx].type = SHT_STRTAB;
        sh[shstr_idx].size = (uint64_t)shstr.len;
        sh[shstr_idx].addralign = 1u;

        uint64_t cursor = lay.load_file_end;
        if (want_symbols) {
            rc = align_up_u64(cursor, 8u, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
            symtab_off = cursor;
            sh[symtab_idx].offset = symtab_off;
            rc = add_u64(cursor, (uint64_t)symtab.len, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
            strtab_off = cursor;
            sh[strtab_idx].offset = strtab_off;
            rc = add_u64(cursor, (uint64_t)strtab.len, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
        }
        if (want_debug) {
            debug_off = cursor;
            sh[debug_idx].offset = debug_off;
            rc = add_u64(cursor, (uint64_t)debug.len, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
        }
        shstr_off = cursor;
        sh[shstr_idx].offset = shstr_off;
        rc = add_u64(cursor, (uint64_t)shstr.len, &cursor);
        if (rc != ELF_EXEC_OK) {
            goto cleanup;
        }
        rc = align_up_u64(cursor, 8u, &shoff);
        if (rc != ELF_EXEC_OK) {
            goto cleanup;
        }
        rc = add_u64(shoff, (uint64_t)shnum * (uint64_t)ELF_SHDR_SIZE,
                     &total_len);
        if (rc != ELF_EXEC_OK) {
            goto cleanup;
        }
    }
    if (total_len > (uint64_t)SIZE_MAX) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto cleanup;
    }

    Buf out = { NULL, 0u, 0u };
    static const uint8_t ident[16] = {
        0x7fu, 'E', 'L', 'F', 2u, 1u, 1u, 0u,
        0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    uint64_t entry = lay.text_sec_vaddr;
    if (image->entry_mode == ELF_EXEC_ENTRY_EXPLICIT) {
        entry = lay.text_vaddr + (uint64_t)image->entry_offset;
    }
    rc = buf_put(&out, ident, sizeof ident);
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ET_EXEC);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)EM_X86_64);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, 1u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, entry);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, (uint64_t)ELF_HDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, shoff);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_HDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_PHDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)lay.phnum);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, want_sections ? (uint16_t)ELF_SHDR_SIZE : 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, want_sections ? (uint16_t)shnum : 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, want_sections ? (uint16_t)shstr_idx : 0u);
    }
    /* Program header 0: R+X. */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PT_LOAD);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PF_R | PF_X);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.base);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.base);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.rx_end);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.rx_end);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, (uint64_t)ELF_PAGE_SIZE);
    }
    if (rc == ELF_EXEC_OK && lay.writable) {
        rc = buf_u32(&out, PT_LOAD);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u32(&out, PF_R | PF_W);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.data_off);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.data_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.data_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.rw_filesz);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.rw_memsz);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, (uint64_t)ELF_PAGE_SIZE);
        }
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.text_off);
    }
    if (rc == ELF_EXEC_OK &&
        image->entry_mode == ELF_EXEC_ENTRY_STARTUP_MAIN) {
        uint8_t st[sizeof k_startup_template];
        memcpy(st, k_startup_template, sizeof st);
        int64_t disp = (int64_t)lay.startup_len +
                       (int64_t)image->main_offset - 15;
        if (disp > (int64_t)INT32_MAX || disp < (int64_t)INT32_MIN) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        } else {
            wr_u32(st + 11u, (uint32_t)(int32_t)disp);
            rc = buf_put(&out, st, sizeof st);
        }
    }
    if (rc == ELF_EXEC_OK && image->text_size > 0u) {
        rc = buf_put(&out, image->text, image->text_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.rodata_off);
    }
    if (rc == ELF_EXEC_OK && image->rodata_size > 0u) {
        rc = buf_put(&out, image->rodata, image->rodata_size);
    }
    if (rc == ELF_EXEC_OK && lay.writable) {
        rc = buf_pad_to(&out, lay.data_off);
        if (rc == ELF_EXEC_OK && image->data_size > 0u) {
            rc = buf_put(&out, image->data, image->data_size);
        }
    }
    if (rc == ELF_EXEC_OK && want_sections) {
        if (want_symbols) {
            rc = buf_pad_to(&out, symtab_off);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, symtab.data, symtab.len);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_pad_to(&out, strtab_off);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, strtab.data, strtab.len);
            }
        }
        if (rc == ELF_EXEC_OK && want_debug) {
            rc = buf_pad_to(&out, debug_off);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, debug.data, debug.len);
            }
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_pad_to(&out, shstr_off);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, shstr.data, shstr.len);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_pad_to(&out, shoff);
        }
        for (uint32_t i = 0; rc == ELF_EXEC_OK && i < shnum; i++) {
            rc = buf_shdr(&out, &sh[i]);
        }
    }
    if (rc == ELF_EXEC_OK && (uint64_t)out.len != total_len) {
        rc = ELF_EXEC_ERR_INVALID;
    }
    if (rc != ELF_EXEC_OK) {
        buf_free(&out);
        goto cleanup;
    }
    *out_buf = out.data;
    *out_len = out.len;
cleanup:
    buf_free(&symtab);
    buf_free(&strtab);
    buf_free(&debug);
    buf_free(&shstr);
    return rc;
}

void elf_exec_free(uint8_t *buf)
{
    free(buf);
}

const char *elf_reloc_type_name(uint32_t type)
{
    switch (type) {
    case R_X86_64_NONE:
        return "R_X86_64_NONE";
    case R_X86_64_64:
        return "R_X86_64_64";
    case R_X86_64_PC32:
        return "R_X86_64_PC32";
    case R_X86_64_PLT32:
        return "R_X86_64_PLT32";
    case R_X86_64_GOTPCREL:
        return "R_X86_64_GOTPCREL";
    case R_X86_64_32:
        return "R_X86_64_32";
    case R_X86_64_32S:
        return "R_X86_64_32S";
    case R_X86_64_PC64:
        return "R_X86_64_PC64";
    case R_X86_64_GOTPCRELX:
        return "R_X86_64_GOTPCRELX";
    case R_X86_64_REX_GOTPCRELX:
        return "R_X86_64_REX_GOTPCRELX";
    default:
        return "R_X86_64_UNKNOWN";
    }
}

/* Linker implementation follows. */

/* --------------------------------------------------------------------- */
/* Built-in static linker: parsed input model                             */
/* --------------------------------------------------------------------- */

typedef struct {
    int group; /* >=0 merged group, -1 ignored */
    uint64_t out_off;
    uint64_t orig_off; /* pre-GC merged offset */
    uint64_t size;
    uint64_t align;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_entsize;
    uint64_t file_off;
    const uint8_t *data;
    const char *name;
    uint8_t alive; /* GC liveness; 1 when GC is disabled */
} LinkSection;

typedef struct {
    const char *name;
    uint8_t bind;
    uint8_t type;
    uint8_t other;
    uint16_t shndx;
    int group; /* >=0 defined in group; -1 undef/unallocated; -2 ignored section */
    int is_abs;
    int is_undef;
    int is_common;
    int global_index;
    uint64_t value; /* mapped group offset, absolute value, or 0 */
    uint64_t size;
    uint64_t common_align;
    uint32_t section_index; /* input section index or UINT32_MAX */
    uint8_t alive;          /* GC liveness; 1 when GC is disabled */
} LinkSym;

typedef struct {
    const uint8_t *data;
    size_t size;
    const char *name;
    LinkSection *sections;
    size_t section_count;
    LinkSym *syms;
    size_t sym_count;
    int has_symtab;
    uint32_t symtab_sec;
    uint32_t strtab_sec;
    const uint8_t *strtab;
    size_t strtab_len;
    uint32_t *sym_to_out; /* used for relocatable output */
} LinkObj;

typedef struct {
    const char *name;
    uint8_t bind;
    uint8_t type;
    uint8_t other;
    int defined;
    int kind; /* 1 group, 2 absolute */
    int group;
    uint64_t value;
    uint64_t size;
    int is_common;
    uint64_t common_align;
    uint8_t def_bind;
    uint32_t out_index;
    size_t def_obj;        /* object index of group definition */
    uint32_t def_section;  /* input section index of group definition */
    uint8_t alive;         /* GC liveness */
} GlobalSym;

typedef struct {
    GlobalSym *items;
    size_t count;
    size_t cap;
} GlobalVec;

typedef struct {
    int group;
    uint64_t offset;       /* merged offset of relocation site */
    uint64_t input_offset; /* offset within source input section */
    size_t obj_index;      /* object owning the relocation site */
    uint32_t src_section;  /* source input section index */
    uint32_t sym_index;
    uint32_t type;
    int64_t addend;
} LinkReloc;

typedef struct {
    LinkReloc *items;
    size_t count;
    size_t cap;
} RelocVec;

typedef struct {
    uint64_t group_size[GRP_COUNT];
    uint64_t group_align[GRP_COUNT];
    LinkObj *objs;
    size_t obj_count;
    GlobalVec globals;
    RelocVec relocs[GRP_COUNT];
} LinkCtx;

static void ctx_free(LinkCtx *ctx)
{
    if (ctx == NULL) {
        return;
    }
    for (size_t i = 0; i < GRP_COUNT; i++) {
        free(ctx->relocs[i].items);
        ctx->relocs[i].items = NULL;
        ctx->relocs[i].count = 0u;
        ctx->relocs[i].cap = 0u;
    }
    free(ctx->globals.items);
    ctx->globals.items = NULL;
    ctx->globals.count = 0u;
    ctx->globals.cap = 0u;
    if (ctx->objs != NULL) {
        for (size_t i = 0; i < ctx->obj_count; i++) {
            free(ctx->objs[i].sections);
            free(ctx->objs[i].syms);
            free(ctx->objs[i].sym_to_out);
        }
        free(ctx->objs);
        ctx->objs = NULL;
    }
    ctx->obj_count = 0u;
}

static int reloc_push(RelocVec *v, const LinkReloc *r)
{
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 32u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof(LinkReloc)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        LinkReloc *p =
            (LinkReloc *)realloc(v->items, ncap * sizeof(LinkReloc));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        v->items = p;
        v->cap = ncap;
    }
    v->items[v->count++] = *r;
    return ELF_EXEC_OK;
}

static int get_cstr(const uint8_t *tab, size_t len, uint32_t off,
                    const char **out)
{
    if (tab == NULL || (size_t)off >= len) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const uint8_t *start = tab + off;
    const uint8_t *nul = (const uint8_t *)memchr(start, 0, len - (size_t)off);
    if (nul == NULL) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    *out = (const char *)start;
    return ELF_EXEC_OK;
}

static int read_shdr(const uint8_t *data, size_t size, uint64_t off,
                     Shdr *out)
{
    if (off > (uint64_t)size || (uint64_t)ELF_SHDR_SIZE > (uint64_t)size - off) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const uint8_t *p = data + (size_t)off;
    out->name = rd_u32(p);
    out->type = rd_u32(p + 4u);
    out->flags = rd_u64(p + 8u);
    out->addr = rd_u64(p + 16u);
    out->offset = rd_u64(p + 24u);
    out->size = rd_u64(p + 32u);
    out->link = rd_u32(p + 40u);
    out->info = rd_u32(p + 44u);
    out->addralign = rd_u64(p + 48u);
    out->entsize = rd_u64(p + 56u);
    return ELF_EXEC_OK;
}

static int section_name_matches(const char *name, const char *base)
{
    size_t n = strlen(base);
    if (strcmp(name, base) == 0) {
        return 1;
    }
    return strncmp(name, base, n) == 0 && name[n] == '.';
}

static int global_get_or_add(LinkCtx *ctx, const char *name, uint8_t bind,
                             uint8_t type, uint8_t other, size_t *out_idx)
{
    for (size_t i = 0; i < ctx->globals.count; i++) {
        if (strcmp(ctx->globals.items[i].name, name) == 0) {
            GlobalSym *g = &ctx->globals.items[i];
            if (bind != STB_WEAK) {
                g->bind = STB_GLOBAL;
            }
            if (g->type == STT_NOTYPE && type != STT_NOTYPE) {
                g->type = type;
            }
            if (g->other == 0u && other != 0u) {
                g->other = other;
            }
            *out_idx = i;
            return ELF_EXEC_OK;
        }
    }
    if (ctx->globals.count == ctx->globals.cap) {
        size_t ncap = ctx->globals.cap == 0u ? 32u : ctx->globals.cap * 2u;
        if (ncap < ctx->globals.cap ||
            ncap > SIZE_MAX / sizeof(GlobalSym)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        GlobalSym *p = (GlobalSym *)realloc(
            ctx->globals.items, ncap * sizeof(GlobalSym));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        ctx->globals.items = p;
        ctx->globals.cap = ncap;
    }
    GlobalSym *g = &ctx->globals.items[ctx->globals.count];
    memset(g, 0, sizeof *g);
    g->name = name;
    g->bind = bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
    g->type = type;
    g->other = other;
    g->def_obj = SIZE_MAX;
    g->def_section = UINT32_MAX;
    g->alive = 1u;
    *out_idx = ctx->globals.count;
    ctx->globals.count++;
    return ELF_EXEC_OK;
}

static int update_global_definition(GlobalSym *g, int kind, int group,
                                    uint64_t value, uint64_t size,
                                    uint8_t bind, uint8_t type,
                                    size_t def_obj, uint32_t def_section)
{
    int new_strong = bind != STB_WEAK;
    if (type != STT_NOTYPE && g->type == STT_NOTYPE) {
        g->type = type;
    }
    if (!g->defined) {
        g->defined = 1;
        g->is_common = 0;
        g->kind = kind;
        g->group = group;
        g->value = value;
        g->size = size;
        g->def_bind = new_strong ? STB_GLOBAL : STB_WEAK;
        g->def_obj = def_obj;
        g->def_section = def_section;
        g->alive = 1u;
        return ELF_EXEC_OK;
    }
    if (g->is_common) {
        /* Any real definition overrides a common/tentative symbol. */
        g->is_common = 0;
        g->defined = 1;
        g->kind = kind;
        g->group = group;
        g->value = value;
        g->size = size;
        g->def_bind = new_strong ? STB_GLOBAL : STB_WEAK;
        g->def_obj = def_obj;
        g->def_section = def_section;
        g->alive = 1u;
        return ELF_EXEC_OK;
    }
    int old_strong = g->def_bind != STB_WEAK;
    if (new_strong && old_strong) {
        return ELF_EXEC_ERR_DUPLICATE;
    }
    if (new_strong && !old_strong) {
        g->kind = kind;
        g->group = group;
        g->value = value;
        g->size = size;
        g->def_bind = STB_GLOBAL;
        g->def_obj = def_obj;
        g->def_section = def_section;
        g->alive = 1u;
    }
    return ELF_EXEC_OK;
}

static int parse_object(LinkCtx *ctx, const ElfLinkObject *in, LinkObj *obj)
{
    size_t obj_index = (size_t)(obj - ctx->objs);
    memset(obj, 0, sizeof *obj);
    if (in == NULL || in->data == NULL || in->size < ELF_HDR_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const uint8_t *data = in->data;
    size_t size = in->size;
    obj->data = data;
    obj->size = size;
    obj->name = in->name;
    if (memcmp(data, "\x7f" "ELF", 4) != 0 || data[4] != 2u ||
        data[5] != 1u || data[6] != 1u) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if (rd_u16(data + 16u) != (uint16_t)ET_REL ||
        rd_u16(data + 18u) != (uint16_t)EM_X86_64 ||
        rd_u32(data + 20u) != 1u) {
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
    if (rd_u16(data + 52u) != (uint16_t)ELF_HDR_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    uint64_t shoff = rd_u64(data + 40u);
    uint32_t shentsize = rd_u16(data + 58u);
    uint32_t shnum = rd_u16(data + 60u);
    uint32_t shstrndx = rd_u16(data + 62u);
    if (shoff == 0u || shentsize != (uint32_t)ELF_SHDR_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if (shoff > (uint64_t)size ||
        (uint64_t)ELF_SHDR_SIZE > (uint64_t)size - shoff) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    Shdr sh0;
    int rc = read_shdr(data, size, shoff, &sh0);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (shnum == 0u) {
        if (sh0.size == 0u || sh0.size > (uint64_t)UINT32_MAX) {
            return ELF_EXEC_ERR_BAD_ELF;
        }
        shnum = (uint32_t)sh0.size;
    }
    if (shstrndx == (uint32_t)SHN_XINDEX) {
        shstrndx = sh0.link;
    }
    if (shnum == 0u || (uint64_t)shnum > (uint64_t)size / ELF_SHDR_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if ((uint64_t)shnum * (uint64_t)ELF_SHDR_SIZE >
        (uint64_t)size - shoff) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if (shstrndx >= shnum) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    Shdr shstr_sh;
    rc = read_shdr(data, size,
                   shoff + (uint64_t)shstrndx * (uint64_t)ELF_SHDR_SIZE,
                   &shstr_sh);
    if (rc != ELF_EXEC_OK || shstr_sh.offset > (uint64_t)size ||
        shstr_sh.size > (uint64_t)size - shstr_sh.offset) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const uint8_t *shstr = data + (size_t)shstr_sh.offset;
    size_t shstr_len = (size_t)shstr_sh.size;

    obj->section_count = (size_t)shnum;
    obj->sections =
        (LinkSection *)calloc(obj->section_count, sizeof(LinkSection));
    if (obj->sections == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    for (size_t i = 0; i < obj->section_count; i++) {
        obj->sections[i].group = -1;
    }
    for (uint32_t i = 1u; i < shnum; i++) {
        Shdr sh;
        rc = read_shdr(data, size,
                       shoff + (uint64_t)i * (uint64_t)ELF_SHDR_SIZE, &sh);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        const char *name = "";
        rc = get_cstr(shstr, shstr_len, sh.name, &name);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        LinkSection *ls = &obj->sections[i];
        ls->group = -1;
        ls->size = sh.size;
        ls->align = sh.addralign == 0u ? 1u : sh.addralign;
        ls->sh_type = sh.type;
        ls->sh_flags = (uint32_t)sh.flags;
        ls->sh_link = sh.link;
        ls->sh_info = sh.info;
        ls->sh_entsize = sh.entsize;
        ls->file_off = sh.offset;
        ls->name = name;
        int group = -1;
        if ((sh.type == SHT_NOBITS || sh.type == SHT_PROGBITS) &&
            section_name_matches(name, ".bss")) {
            group = GRP_BSS;
        } else if (sh.type == SHT_PROGBITS) {
            if (section_name_matches(name, ".text")) {
                group = GRP_TEXT;
            } else if (section_name_matches(name, ".rodata")) {
                group = GRP_RODATA;
            } else if (section_name_matches(name, ".data")) {
                group = GRP_DATA;
            }
        }
        if (group < 0) {
            continue;
        }
        if (!is_power_of_two(ls->align) ||
            ls->align > (1u << 24)) {
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        if (sh.type == SHT_PROGBITS) {
            if (sh.offset > (uint64_t)size ||
                sh.size > (uint64_t)size - sh.offset) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            ls->data = data + (size_t)sh.offset;
        } else {
            ls->data = NULL;
        }
        uint64_t off = 0;
        rc = align_up_u64(ctx->group_size[group], ls->align, &off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (ls->size > UINT64_MAX - off) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        ls->group = group;
        ls->out_off = off;
        ls->orig_off = off;
        ls->alive = 1u;
        ctx->group_size[group] = off + ls->size;
        if (ls->align > ctx->group_align[group]) {
            ctx->group_align[group] = ls->align;
        }
    }

    obj->symtab_sec = UINT32_MAX;
    obj->strtab_sec = UINT32_MAX;
    for (uint32_t i = 1u; i < shnum; i++) {
        if (obj->sections[i].sh_type == SHT_SYMTAB) {
            if (obj->symtab_sec != UINT32_MAX) {
                return ELF_EXEC_ERR_UNSUPPORTED;
            }
            obj->symtab_sec = i;
        }
    }
    if (obj->symtab_sec == UINT32_MAX) {
        return ELF_EXEC_OK;
    }
    LinkSection *st = &obj->sections[obj->symtab_sec];
    if (st->sh_link == 0u || st->sh_link >= shnum) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    obj->strtab_sec = st->sh_link;
    LinkSection *strsec = &obj->sections[obj->strtab_sec];
    if (strsec->file_off > (uint64_t)size ||
        strsec->size > (uint64_t)size - strsec->file_off) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    obj->strtab = data + (size_t)strsec->file_off;
    obj->strtab_len = (size_t)strsec->size;
    if (st->sh_entsize != (uint64_t)ELF_SYM_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if (st->file_off > (uint64_t)size ||
        st->size > (uint64_t)size - st->file_off ||
        st->size % ELF_SYM_SIZE != 0u) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    size_t sym_count = (size_t)(st->size / ELF_SYM_SIZE);
    obj->syms = (LinkSym *)calloc(sym_count == 0u ? 1u : sym_count,
                                  sizeof(LinkSym));
    if (obj->syms == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    obj->sym_count = sym_count;
    obj->has_symtab = 1;
    for (size_t i = 0; i < sym_count; i++) {
        const uint8_t *p = data + (size_t)st->file_off +
                           i * (size_t)ELF_SYM_SIZE;
        uint32_t name_off = rd_u32(p);
        uint8_t info = p[4];
        uint8_t other = p[5];
        uint16_t shndx = rd_u16(p + 6u);
        uint64_t value = rd_u64(p + 8u);
        uint64_t sz = rd_u64(p + 16u);
        const char *name = "";
        if (name_off != 0u) {
            rc = get_cstr(obj->strtab, obj->strtab_len, name_off, &name);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        }
        LinkSym *s = &obj->syms[i];
        memset(s, 0, sizeof *s);
        s->section_index = UINT32_MAX;
        s->alive = 1u;
        s->name = name;
        s->bind = (uint8_t)(info >> 4);
        s->type = (uint8_t)(info & 0x0fu);
        s->other = other;
        s->shndx = shndx;
        s->group = -1;
        s->global_index = -1;
        s->size = sz;
        if (shndx == (uint16_t)SHN_UNDEF) {
            s->is_undef = 1;
        } else if (shndx == (uint16_t)SHN_ABS) {
            s->is_abs = 1;
            s->value = value;
        } else if (shndx == (uint16_t)SHN_COMMON) {
            s->is_common = 1;
            s->common_align = value == 0u ? 1u : value;
        } else if (shndx < shnum) {
            LinkSection *target = &obj->sections[shndx];
            if (target->group >= 0) {
                if (value > target->size) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                s->group = target->group;
                s->value = target->out_off + value;
                s->section_index = shndx;
            } else {
                s->group = -2;
            }
        } else {
            return ELF_EXEC_ERR_BAD_ELF;
        }
    }

    for (size_t i = 0; i < obj->sym_count; i++) {
        LinkSym *s = &obj->syms[i];
        if (s->bind == STB_LOCAL) {
            if (s->is_common) {
                if (!is_power_of_two(s->common_align) ||
                    s->common_align > (1u << 24)) {
                    return ELF_EXEC_ERR_UNSUPPORTED;
                }
                uint64_t off = 0;
                rc = align_up_u64(ctx->group_size[GRP_BSS],
                                  s->common_align, &off);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                if (s->size > UINT64_MAX - off) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                s->group = GRP_BSS;
                s->value = off;
                s->is_common = 0;
                ctx->group_size[GRP_BSS] = off + s->size;
                if (s->common_align > ctx->group_align[GRP_BSS]) {
                    ctx->group_align[GRP_BSS] = s->common_align;
                }
            }
            continue;
        }
        if (s->bind != STB_GLOBAL && s->bind != STB_WEAK &&
            s->bind != STB_GNU_UNIQUE) {
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        if (s->name[0] == '\0') {
            continue;
        }
        uint8_t gbind = s->bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
        size_t gi = 0;
        rc = global_get_or_add(ctx, s->name, gbind, s->type, s->other,
                               &gi);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        s->global_index = (int)gi;
        GlobalSym *g = &ctx->globals.items[gi];
        if (s->is_common) {
            if (!g->defined || g->is_common) {
                if (!is_power_of_two(s->common_align) ||
                    s->common_align > (1u << 24)) {
                    return ELF_EXEC_ERR_UNSUPPORTED;
                }
                g->defined = 1;
                g->is_common = 1;
                g->kind = 0;
                g->group = -1;
                g->value = 0u;
                g->def_bind = STB_GLOBAL;
                if (s->common_align > g->common_align) {
                    g->common_align = s->common_align;
                }
                if (s->size > g->size) {
                    g->size = s->size;
                }
            }
            continue;
        }
        if (s->group >= 0 || s->is_abs) {
            int kind = s->is_abs ? 2 : 1;
            int group = s->is_abs ? -1 : s->group;
            rc = update_global_definition(g, kind, group, s->value, s->size,
                                          s->bind, s->type, obj_index,
                                          s->section_index);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        } else if (s->is_undef) {
            if (gbind == STB_GLOBAL) {
                g->bind = STB_GLOBAL;
            }
        }
    }
    return ELF_EXEC_OK;
}

static int allocate_commons(LinkCtx *ctx)
{
    for (size_t i = 0; i < ctx->globals.count; i++) {
        GlobalSym *g = &ctx->globals.items[i];
        if (!g->is_common) {
            continue;
        }
        uint64_t align = g->common_align == 0u ? 1u : g->common_align;
        if (!is_power_of_two(align) || align > (1u << 24)) {
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        uint64_t off = 0;
        int rc = align_up_u64(ctx->group_size[GRP_BSS], align, &off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (g->size > UINT64_MAX - off) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        g->defined = 1;
        g->is_common = 0;
        g->kind = 1;
        g->group = GRP_BSS;
        g->value = off;
        g->def_bind = STB_GLOBAL;
        g->def_obj = SIZE_MAX;
        g->def_section = UINT32_MAX;
        g->alive = 1u;
        ctx->group_size[GRP_BSS] = off + g->size;
        if (align > ctx->group_align[GRP_BSS]) {
            ctx->group_align[GRP_BSS] = align;
        }
    }
    return ELF_EXEC_OK;
}

static uint64_t reloc_width(uint32_t type)
{
    switch (type) {
    case R_X86_64_64:
    case R_X86_64_PC64:
        return 8u;
    case R_X86_64_PC32:
    case R_X86_64_PLT32:
    case R_X86_64_GOTPCREL:
    case R_X86_64_32:
    case R_X86_64_32S:
    case R_X86_64_GOTPCRELX:
    case R_X86_64_REX_GOTPCRELX:
        return 4u;
    default:
        return 0u;
    }
}

static void record_link_error_site(const LinkCtx *ctx,
                                   const ElfLinkOptions *opts, int code,
                                   size_t obj_index,
                                   const char *section_name,
                                   uint64_t section_offset,
                                   uint32_t reloc_type,
                                   const char *symbol_name, int64_t addend,
                                   const char *detail)
{
    if (ctx == NULL || opts == NULL || opts->error_info == NULL) {
        return;
    }
    ElfLinkErrorInfo *info = opts->error_info;
    memset(info, 0, sizeof *info);
    info->code = code;
    info->object_index = obj_index;
    if (obj_index < ctx->obj_count) {
        info->object_name = ctx->objs[obj_index].name;
    }
    info->section_name = section_name;
    info->section_offset = section_offset;
    info->reloc_type = reloc_type;
    info->symbol_name = symbol_name;
    info->addend = addend;
    info->detail = detail;
}

static const char *reloc_symbol_name(const LinkCtx *ctx,
                                     const LinkReloc *rel)
{
    if (ctx == NULL || rel == NULL || rel->obj_index >= ctx->obj_count) {
        return NULL;
    }
    const LinkObj *obj = &ctx->objs[rel->obj_index];
    if ((size_t)rel->sym_index >= obj->sym_count) {
        return NULL;
    }
    const LinkSym *s = &obj->syms[rel->sym_index];
    if (s->name != NULL && s->name[0] != '\0') {
        return s->name;
    }
    if (s->global_index >= 0 &&
        (size_t)s->global_index < ctx->globals.count) {
        const char *gname = ctx->globals.items[s->global_index].name;
        if (gname != NULL && gname[0] != '\0') {
            return gname;
        }
    }
    if (s->type == STT_SECTION &&
        (size_t)s->section_index < obj->section_count) {
        return obj->sections[s->section_index].name;
    }
    return NULL;
}

static void record_reloc_error(const LinkCtx *ctx,
                               const ElfLinkOptions *opts, int code,
                               const LinkReloc *rel, const char *detail)
{
    if (ctx == NULL || rel == NULL || rel->obj_index >= ctx->obj_count) {
        return;
    }
    const LinkObj *obj = &ctx->objs[rel->obj_index];
    const char *section_name = NULL;
    if ((size_t)rel->src_section < obj->section_count) {
        section_name = obj->sections[rel->src_section].name;
    }
    record_link_error_site(ctx, opts, code, rel->obj_index, section_name,
                           rel->input_offset, rel->type,
                           reloc_symbol_name(ctx, rel), rel->addend, detail);
}

static int parse_relocations(LinkCtx *ctx, const ElfLinkOptions *opts)
{
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 1; si < obj->section_count; si++) {
            LinkSection *ls = &obj->sections[si];
            if (ls->sh_type == SHT_REL) {
                if (ls->sh_info > 0u && ls->sh_info < obj->section_count &&
                    obj->sections[ls->sh_info].group >= 0) {
                    return ELF_EXEC_ERR_UNSUPPORTED;
                }
                continue;
            }
            if (ls->sh_type != SHT_RELA) {
                continue;
            }
            if (ls->sh_info == 0u || ls->sh_info >= obj->section_count) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            LinkSection *target = &obj->sections[ls->sh_info];
            if (target->group < 0) {
                continue;
            }
            if (target->group == GRP_BSS) {
                record_link_error_site(
                    ctx, opts, ELF_EXEC_ERR_RELOC, oi, target->name, 0u, 0u,
                    NULL, 0, ".bss has no file backing");
                return ELF_EXEC_ERR_RELOC;
            }
            if (!obj->has_symtab) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            if (ls->sh_entsize != (uint64_t)ELF_RELA_SIZE) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            if (ls->file_off > (uint64_t)obj->size ||
                ls->size > (uint64_t)obj->size - ls->file_off ||
                ls->size % ELF_RELA_SIZE != 0u) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            size_t count = (size_t)(ls->size / ELF_RELA_SIZE);
            for (size_t ri = 0; ri < count; ri++) {
                const uint8_t *p = obj->data + (size_t)ls->file_off +
                                   ri * (size_t)ELF_RELA_SIZE;
                uint64_t r_offset = rd_u64(p);
                uint64_t r_info = rd_u64(p + 8u);
                int64_t r_addend = rd_i64(p + 16u);
                uint32_t sym_idx = (uint32_t)(r_info >> 32);
                uint32_t type = (uint32_t)(r_info & 0xffffffffu);
                if ((size_t)sym_idx >= obj->sym_count) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                uint64_t width = reloc_width(type);
                if (r_offset > target->size ||
                    width > target->size - r_offset) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                if (target->out_off > UINT64_MAX - r_offset) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                uint64_t off = target->out_off + r_offset;
                if (off > ctx->group_size[target->group]) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                LinkReloc r;
                memset(&r, 0, sizeof r);
                r.group = target->group;
                r.offset = off;
                r.input_offset = r_offset;
                r.obj_index = oi;
                r.src_section = ls->sh_info;
                r.sym_index = sym_idx;
                r.type = type;
                r.addend = r_addend;
                int rc = reloc_push(&ctx->relocs[target->group], &r);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
            }
        }
    }
    return ELF_EXEC_OK;
}

/* --------------------------------------------------------------------- */
/* Unix ar archive input expansion (direct elf_link() support)           */
/* --------------------------------------------------------------------- */

typedef struct {
    const char **items;
    size_t count;
    size_t cap;
} ElfNameVec;

typedef struct {
    const uint8_t *data;
    size_t size;
    ElfNameVec defs;
    ElfNameVec undefs;
    int selected;
} ElfArMember;

typedef struct {
    ElfArMember *members;
    size_t count;
} ElfAr;

typedef struct {
    ElfLinkObject *owned;
    size_t count;
} ElfArchiveExpansion;

static void elf_namevec_free(ElfNameVec *v)
{
    free(v->items);
    v->items = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static int elf_namevec_push(ElfNameVec *v, const char *name)
{
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 16u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof *v->items) {
            return ELF_EXEC_ERR_NOMEM;
        }
        const char **p =
            (const char **)realloc(v->items, ncap * sizeof *v->items);
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        v->items = p;
        v->cap = ncap;
    }
    v->items[v->count++] = name;
    return ELF_EXEC_OK;
}

static int elf_namevec_contains(const ElfNameVec *v, const char *name)
{
    for (size_t i = 0; i < v->count; i++) {
        if (strcmp(v->items[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int elf_namevec_add_unique(ElfNameVec *v, const char *name)
{
    if (elf_namevec_contains(v, name)) {
        return ELF_EXEC_OK;
    }
    return elf_namevec_push(v, name);
}

static int elf_section_group_of(const char *name, uint32_t type)
{
    if ((type == SHT_NOBITS || type == SHT_PROGBITS) &&
        section_name_matches(name, ".bss")) {
        return GRP_BSS;
    }
    if (type == SHT_PROGBITS) {
        if (section_name_matches(name, ".text")) {
            return GRP_TEXT;
        }
        if (section_name_matches(name, ".rodata")) {
            return GRP_RODATA;
        }
        if (section_name_matches(name, ".data")) {
            return GRP_DATA;
        }
    }
    return -1;
}

static int elf_ar_decimal(const uint8_t *p, size_t n, uint64_t *out)
{
    size_t i = 0u;
    while (i < n && p[i] == ' ') {
        i++;
    }
    if (i == n || p[i] < '0' || p[i] > '9') {
        return 0;
    }
    uint64_t v = 0u;
    while (i < n && p[i] >= '0' && p[i] <= '9') {
        uint64_t d = (uint64_t)(p[i] - '0');
        if (v > (UINT64_MAX - d) / 10u) {
            return 0;
        }
        v = v * 10u + d;
        i++;
    }
    while (i < n && p[i] == ' ') {
        i++;
    }
    return i == n ? (*out = v, 1) : 0;
}

static int elf_scan_symbol_names(const uint8_t *data, size_t size,
                                 ElfNameVec *defs, ElfNameVec *undefs)
{
    if (data == NULL || size < ELF_HDR_SIZE ||
        memcmp(data, "\x7f" "ELF", 4) != 0 || data[4] != 2u ||
        data[5] != 1u || data[6] != 1u) {
        return ELF_EXEC_OK;
    }
    if (rd_u16(data + 16u) != (uint16_t)ET_REL ||
        rd_u16(data + 18u) != (uint16_t)EM_X86_64 ||
        rd_u32(data + 20u) != 1u ||
        rd_u16(data + 52u) != (uint16_t)ELF_HDR_SIZE) {
        return ELF_EXEC_OK;
    }
    uint64_t shoff = rd_u64(data + 40u);
    uint32_t shentsize = rd_u16(data + 58u);
    uint32_t shnum = rd_u16(data + 60u);
    uint32_t shstrndx = rd_u16(data + 62u);
    if (shoff == 0u || shentsize != (uint32_t)ELF_SHDR_SIZE ||
        shoff > (uint64_t)size ||
        (uint64_t)ELF_SHDR_SIZE > (uint64_t)size - shoff) {
        return ELF_EXEC_OK;
    }
    Shdr sh0;
    if (read_shdr(data, size, shoff, &sh0) != ELF_EXEC_OK) {
        return ELF_EXEC_OK;
    }
    if (shnum == 0u) {
        if (sh0.size == 0u || sh0.size > (uint64_t)UINT32_MAX) {
            return ELF_EXEC_OK;
        }
        shnum = (uint32_t)sh0.size;
    }
    if (shstrndx == (uint32_t)SHN_XINDEX) {
        shstrndx = sh0.link;
    }
    if (shnum == 0u ||
        (uint64_t)shnum > (uint64_t)size / (uint64_t)ELF_SHDR_SIZE ||
        (uint64_t)shnum * (uint64_t)ELF_SHDR_SIZE >
            (uint64_t)size - shoff ||
        shstrndx >= shnum) {
        return ELF_EXEC_OK;
    }
    Shdr shstr_sh;
    if (read_shdr(data, size,
                  shoff + (uint64_t)shstrndx * (uint64_t)ELF_SHDR_SIZE,
                  &shstr_sh) != ELF_EXEC_OK ||
        shstr_sh.offset > (uint64_t)size ||
        shstr_sh.size > (uint64_t)size - shstr_sh.offset) {
        return ELF_EXEC_OK;
    }
    const uint8_t *shstr = data + (size_t)shstr_sh.offset;
    size_t shstr_len = (size_t)shstr_sh.size;
    uint32_t symtab_sec = UINT32_MAX;
    Shdr symtab_sh;
    memset(&symtab_sh, 0, sizeof symtab_sh);
    for (uint32_t i = 1u; i < shnum; i++) {
        Shdr sh;
        if (read_shdr(data, size,
                      shoff + (uint64_t)i * (uint64_t)ELF_SHDR_SIZE,
                      &sh) != ELF_EXEC_OK) {
            return ELF_EXEC_OK;
        }
        if (sh.type == SHT_SYMTAB) {
            if (symtab_sec != UINT32_MAX) {
                return ELF_EXEC_OK;
            }
            symtab_sec = i;
            symtab_sh = sh;
        }
    }
    if (symtab_sec == UINT32_MAX || symtab_sh.link == 0u ||
        symtab_sh.link >= shnum ||
        symtab_sh.entsize != (uint64_t)ELF_SYM_SIZE ||
        symtab_sh.offset > (uint64_t)size ||
        symtab_sh.size > (uint64_t)size - symtab_sh.offset ||
        symtab_sh.size % ELF_SYM_SIZE != 0u) {
        return ELF_EXEC_OK;
    }
    Shdr str_sh;
    if (read_shdr(data, size,
                  shoff + (uint64_t)symtab_sh.link *
                              (uint64_t)ELF_SHDR_SIZE,
                  &str_sh) != ELF_EXEC_OK ||
        str_sh.offset > (uint64_t)size ||
        str_sh.size > (uint64_t)size - str_sh.offset) {
        return ELF_EXEC_OK;
    }
    const uint8_t *str = data + (size_t)str_sh.offset;
    size_t str_len = (size_t)str_sh.size;
    size_t sym_count = (size_t)(symtab_sh.size / ELF_SYM_SIZE);
    for (size_t i = 0; i < sym_count; i++) {
        const uint8_t *p = data + (size_t)symtab_sh.offset +
                           i * (size_t)ELF_SYM_SIZE;
        uint32_t name_off = rd_u32(p);
        uint8_t info = p[4];
        uint16_t shndx = rd_u16(p + 6u);
        uint8_t bind = (uint8_t)(info >> 4);
        if (bind == STB_LOCAL) {
            continue;
        }
        if (bind != STB_GLOBAL && bind != STB_WEAK &&
            bind != STB_GNU_UNIQUE) {
            continue;
        }
        const char *name = "";
        if (name_off != 0u &&
            get_cstr(str, str_len, name_off, &name) != ELF_EXEC_OK) {
            continue;
        }
        if (name[0] == '\0') {
            continue;
        }
        if (shndx == (uint16_t)SHN_UNDEF) {
            if (bind == STB_GLOBAL || bind == STB_GNU_UNIQUE) {
                int rc = elf_namevec_push(undefs, name);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
            }
            continue;
        }
        int is_def = 0;
        if (shndx == (uint16_t)SHN_ABS || shndx == (uint16_t)SHN_COMMON) {
            is_def = 1;
        } else if (shndx < shnum) {
            Shdr tsh;
            const char *tname = "";
            if (read_shdr(data, size,
                          shoff + (uint64_t)shndx *
                                      (uint64_t)ELF_SHDR_SIZE,
                          &tsh) == ELF_EXEC_OK &&
                get_cstr(shstr, shstr_len, tsh.name, &tname) ==
                    ELF_EXEC_OK &&
                elf_section_group_of(tname, tsh.type) >= 0) {
                is_def = 1;
            }
        }
        if (is_def) {
            int rc = elf_namevec_push(defs, name);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        }
    }
    return ELF_EXEC_OK;
}

static void elf_ar_free(ElfAr *ar)
{
    if (ar == NULL) {
        return;
    }
    for (size_t i = 0; i < ar->count; i++) {
        elf_namevec_free(&ar->members[i].defs);
        elf_namevec_free(&ar->members[i].undefs);
    }
    free(ar->members);
    ar->members = NULL;
    ar->count = 0u;
}

static int elf_ar_parse(const uint8_t *data, size_t size, ElfAr *out)
{
    memset(out, 0, sizeof *out);
    uint64_t off = 8u;
    const uint8_t *long_data = NULL;
    size_t long_len = 0u;
    int have_long = 0;
    while (off < (uint64_t)size) {
        if ((uint64_t)size - off < 60u) {
            goto fail;
        }
        const uint8_t *hdr = data + (size_t)off;
        uint64_t msize = 0u;
        if (!elf_ar_decimal(hdr + 48u, 10u, &msize) ||
            hdr[58] != '`' || hdr[59] != '\n' ||
            msize > (uint64_t)size - off - 60u) {
            goto fail;
        }
        const uint8_t *payload = data + (size_t)(off + 60u);
        size_t payload_len = (size_t)msize;
        size_t field_len = 16u;
        while (field_len > 0u && hdr[field_len - 1u] == ' ') {
            field_len--;
        }
        char namebuf[17];
        memcpy(namebuf, hdr, field_len);
        namebuf[field_len] = '\0';
        const uint8_t *member_name = (const uint8_t *)namebuf;
        size_t member_name_len = field_len;
        int skip = 0;
        if (field_len == 1u && namebuf[0] == '/') {
            skip = 1;
        } else if (field_len == 2u && namebuf[0] == '/' &&
                   namebuf[1] == '/') {
            long_data = payload;
            long_len = payload_len;
            have_long = 1;
            skip = 1;
        } else if (field_len >= 7u &&
                   memcmp(namebuf, "/SYM64/", 7u) == 0) {
            skip = 1;
        } else if (field_len >= 3u && namebuf[0] == '#' &&
                   namebuf[1] == '1' && namebuf[2] == '/') {
            uint64_t ext_len = 0u;
            if (!elf_ar_decimal((const uint8_t *)namebuf + 3u,
                                field_len - 3u, &ext_len) ||
                ext_len > (uint64_t)payload_len) {
                goto fail;
            }
            member_name = payload;
            member_name_len = (size_t)ext_len;
            while (member_name_len > 0u &&
                   member_name[member_name_len - 1u] == '\0') {
                member_name_len--;
            }
            payload += (size_t)ext_len;
            payload_len -= (size_t)ext_len;
        } else if (field_len > 1u && namebuf[0] == '/') {
            uint64_t long_off = 0u;
            if (!elf_ar_decimal((const uint8_t *)namebuf + 1u,
                                field_len - 1u, &long_off) ||
                !have_long || long_off >= (uint64_t)long_len) {
                goto fail;
            }
            const uint8_t *start = long_data + (size_t)long_off;
            size_t avail = long_len - (size_t)long_off;
            size_t nlen = 0u;
            while (nlen < avail && start[nlen] != '/' &&
                   start[nlen] != '\n' && start[nlen] != '\0') {
                nlen++;
            }
            member_name = start;
            member_name_len = nlen;
        } else if (member_name_len > 0u &&
                   member_name[member_name_len - 1u] == '/') {
            member_name_len--;
        }
        if (!skip) {
            if (member_name_len == 0u) {
                goto fail;
            }
            ElfArMember *nm = (ElfArMember *)realloc(
                out->members, (out->count + 1u) * sizeof *out->members);
            if (nm == NULL) {
                goto fail_nomem;
            }
            out->members = nm;
            ElfArMember *m = &out->members[out->count];
            memset(m, 0, sizeof *m);
            m->data = payload;
            m->size = payload_len;
            int rc = elf_scan_symbol_names(m->data, m->size, &m->defs,
                                           &m->undefs);
            if (rc != ELF_EXEC_OK) {
                out->count++;
                elf_ar_free(out);
                return rc;
            }
            out->count++;
        }
        off += 60u + msize;
        if ((off & 1u) != 0u && off < (uint64_t)size) {
            off++;
        }
    }
    return ELF_EXEC_OK;

fail_nomem:
    elf_ar_free(out);
    return ELF_EXEC_ERR_NOMEM;
fail:
    elf_ar_free(out);
    return ELF_EXEC_ERR_BAD_ELF;
}

static int elf_expand_archives(const ElfLinkObject *objects,
                               size_t object_count,
                               const ElfLinkOptions *opts,
                               ElfArchiveExpansion *out)
{
    memset(out, 0, sizeof *out);
    size_t archive_count = 0u;
    for (size_t i = 0; i < object_count; i++) {
        if (objects[i].data == NULL || objects[i].size < 8u) {
            continue;
        }
        if (memcmp(objects[i].data, "!<thin>\n", 8u) == 0) {
            if (opts->error_info != NULL) {
                opts->error_info->code = ELF_EXEC_ERR_UNSUPPORTED;
                opts->error_info->object_index = i;
                opts->error_info->object_name = objects[i].name;
                opts->error_info->detail = "thin ar archives are not supported";
            }
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        if (memcmp(objects[i].data, "!<arch>\n", 8u) == 0) {
            archive_count++;
        }
    }
    if (archive_count == 0u) {
        return ELF_EXEC_OK;
    }
    size_t *slot_by_input = (size_t *)malloc(object_count * sizeof *slot_by_input);
    ElfAr *archives = (ElfAr *)calloc(archive_count, sizeof *archives);
    if (slot_by_input == NULL || archives == NULL) {
        free(slot_by_input);
        free(archives);
        return ELF_EXEC_ERR_NOMEM;
    }
    for (size_t i = 0; i < object_count; i++) {
        slot_by_input[i] = SIZE_MAX;
    }
    size_t aslot = 0u;
    int rc = ELF_EXEC_OK;
    for (size_t i = 0; i < object_count; i++) {
        if (objects[i].data == NULL || objects[i].size < 8u ||
            memcmp(objects[i].data, "!<arch>\n", 8u) != 0) {
            continue;
        }
        slot_by_input[i] = aslot;
        rc = elf_ar_parse(objects[i].data, objects[i].size,
                          &archives[aslot]);
        if (rc != ELF_EXEC_OK) {
            if (opts->error_info != NULL) {
                opts->error_info->code = rc;
                opts->error_info->object_index = i;
                opts->error_info->object_name = objects[i].name;
                opts->error_info->detail = rc == ELF_EXEC_ERR_NOMEM
                                               ? "out of memory"
                                               : "malformed ar archive";
            }
            goto fail;
        }
        aslot++;
    }
    ElfNameVec defined;
    ElfNameVec unresolved;
    memset(&defined, 0, sizeof defined);
    memset(&unresolved, 0, sizeof unresolved);
    for (size_t i = 0; i < object_count && rc == ELF_EXEC_OK; i++) {
        if (slot_by_input[i] != SIZE_MAX) {
            continue;
        }
        ElfNameVec defs;
        ElfNameVec undefs;
        memset(&defs, 0, sizeof defs);
        memset(&undefs, 0, sizeof undefs);
        rc = elf_scan_symbol_names(objects[i].data, objects[i].size, &defs,
                                   &undefs);
        for (size_t k = 0; k < defs.count && rc == ELF_EXEC_OK; k++) {
            rc = elf_namevec_add_unique(&defined, defs.items[k]);
        }
        for (size_t k = 0; k < undefs.count && rc == ELF_EXEC_OK; k++) {
            rc = elf_namevec_add_unique(&unresolved, undefs.items[k]);
        }
        elf_namevec_free(&defs);
        elf_namevec_free(&undefs);
    }
    if (rc == ELF_EXEC_OK &&
        opts->output_kind == ELF_LINK_OUTPUT_EXECUTABLE) {
        const char *roots[2];
        size_t nroots = 0u;
        if (opts->entry_mode == ELF_LINK_ENTRY_SYMBOL) {
            roots[nroots++] = opts->entry_symbol != NULL
                                  ? opts->entry_symbol
                                  : "_start";
        } else if (opts->entry_mode == ELF_LINK_ENTRY_STARTUP_MAIN) {
            roots[nroots++] = opts->entry_symbol != NULL ? opts->entry_symbol
                                                         : "main";
        } else {
            roots[nroots++] = "_start";
            roots[nroots++] = "main";
        }
        for (size_t k = 0; k < nroots && rc == ELF_EXEC_OK; k++) {
            rc = elf_namevec_add_unique(&unresolved, roots[k]);
        }
    }
    int changed = 1;
    while (changed && rc == ELF_EXEC_OK) {
        changed = 0;
        for (size_t a = 0; a < archive_count && rc == ELF_EXEC_OK; a++) {
            for (size_t m = 0; m < archives[a].count; m++) {
                ElfArMember *mem = &archives[a].members[m];
                if (mem->selected) {
                    continue;
                }
                int need = 0;
                for (size_t k = 0; k < mem->defs.count; k++) {
                    const char *name = mem->defs.items[k];
                    if (elf_namevec_contains(&unresolved, name) &&
                        !elf_namevec_contains(&defined, name)) {
                        need = 1;
                        break;
                    }
                }
                if (!need) {
                    continue;
                }
                mem->selected = 1;
                changed = 1;
                for (size_t k = 0; k < mem->defs.count && rc == ELF_EXEC_OK;
                     k++) {
                    rc = elf_namevec_add_unique(&defined,
                                                mem->defs.items[k]);
                }
                for (size_t k = 0; k < mem->undefs.count &&
                                   rc == ELF_EXEC_OK;
                     k++) {
                    rc = elf_namevec_add_unique(&unresolved,
                                                mem->undefs.items[k]);
                }
            }
        }
    }
    elf_namevec_free(&defined);
    elf_namevec_free(&unresolved);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    size_t out_count = 0u;
    for (size_t i = 0; i < object_count; i++) {
        if (slot_by_input[i] == SIZE_MAX) {
            out_count++;
        } else {
            ElfAr *ar = &archives[slot_by_input[i]];
            for (size_t m = 0; m < ar->count; m++) {
                if (ar->members[m].selected) {
                    out_count++;
                }
            }
        }
    }
    if (out_count == 0u) {
        rc = ELF_EXEC_ERR_INVALID;
        goto fail;
    }
    ElfLinkObject *items =
        (ElfLinkObject *)calloc(out_count, sizeof *items);
    if (items == NULL) {
        rc = ELF_EXEC_ERR_NOMEM;
        goto fail;
    }
    size_t pos = 0u;
    for (size_t i = 0; i < object_count; i++) {
        if (slot_by_input[i] == SIZE_MAX) {
            items[pos++] = objects[i];
            continue;
        }
        ElfAr *ar = &archives[slot_by_input[i]];
        for (size_t m = 0; m < ar->count; m++) {
            if (!ar->members[m].selected) {
                continue;
            }
            items[pos].data = ar->members[m].data;
            items[pos].size = ar->members[m].size;
            items[pos].name = objects[i].name;
            pos++;
        }
    }
    out->owned = items;
    out->count = out_count;
    for (size_t a = 0; a < archive_count; a++) {
        elf_ar_free(&archives[a]);
    }
    free(archives);
    free(slot_by_input);
    return ELF_EXEC_OK;

fail:
    for (size_t a = 0; a < archive_count; a++) {
        elf_ar_free(&archives[a]);
    }
    free(archives);
    free(slot_by_input);
    return rc;
}

typedef struct {
    int is_global;
    size_t obj_index;
    uint32_t sym_index;
    size_t global_index;
    int defined;
    int kind; /* 0 undefined/zero, 1 group, 2 abs */
    int group;
    uint64_t value;
} ResolvedSym;

static int find_global_named(const LinkCtx *ctx, const char *name,
                             size_t *out_idx)
{
    for (size_t i = 0; i < ctx->globals.count; i++) {
        if (strcmp(ctx->globals.items[i].name, name) == 0) {
            *out_idx = i;
            return 1;
        }
    }
    return 0;
}

static int resolve_reloc_sym(const LinkCtx *ctx, size_t obj_index,
                             uint32_t sym_index, int executable,
                             ResolvedSym *out)
{
    memset(out, 0, sizeof *out);
    if (obj_index >= ctx->obj_count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const LinkObj *obj = &ctx->objs[obj_index];
    if ((size_t)sym_index >= obj->sym_count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const LinkSym *s = &obj->syms[sym_index];
    out->is_global = s->bind != STB_LOCAL;
    out->obj_index = obj_index;
    out->sym_index = sym_index;
    if (!out->is_global) {
        if (s->group >= 0) {
            out->defined = 1;
            out->kind = 1;
            out->group = s->group;
            out->value = s->value;
            return ELF_EXEC_OK;
        }
        if (s->is_abs) {
            out->defined = 1;
            out->kind = 2;
            out->value = s->value;
            return ELF_EXEC_OK;
        }
        if (s->group == -2) {
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        return ELF_EXEC_ERR_UNDEFINED;
    }
    if (s->global_index < 0) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    size_t gi = (size_t)s->global_index;
    if (gi >= ctx->globals.count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const GlobalSym *g = &ctx->globals.items[gi];
    out->global_index = gi;
    if (g->defined) {
        out->defined = 1;
        if (g->kind == 2) {
            out->kind = 2;
            out->value = g->value;
        } else if (g->kind == 1 && g->group >= 0) {
            out->kind = 1;
            out->group = g->group;
            out->value = g->value;
        } else {
            return ELF_EXEC_ERR_BAD_ELF;
        }
        return ELF_EXEC_OK;
    }
    if (g->bind == STB_WEAK) {
        out->defined = 0;
        out->kind = 0;
        out->value = 0u;
        return ELF_EXEC_OK;
    }
    if (executable) {
        return ELF_EXEC_ERR_UNDEFINED;
    }
    out->defined = 0;
    out->kind = 0;
    out->value = 0u;
    return ELF_EXEC_OK;
}

typedef struct {
    int is_global;
    size_t obj_index;
    uint32_t sym_index;
    size_t global_index;
} SymKey;

static SymKey resolved_key(const ResolvedSym *r)
{
    SymKey k;
    k.is_global = r->is_global;
    k.obj_index = r->obj_index;
    k.sym_index = r->sym_index;
    k.global_index = r->global_index;
    return k;
}

static int key_equal(const SymKey *a, const SymKey *b)
{
    if (a->is_global != b->is_global) {
        return 0;
    }
    if (a->is_global) {
        return a->global_index == b->global_index;
    }
    return a->obj_index == b->obj_index && a->sym_index == b->sym_index;
}

typedef struct {
    SymKey key;
    ResolvedSym res;
    uint64_t off;
} GotEntry;

typedef struct {
    GotEntry *items;
    size_t count;
    size_t cap;
} GotVec;

typedef struct {
    SymKey key;
    uint64_t off;
    size_t got_index;
} PltEntry;

typedef struct {
    PltEntry *items;
    size_t count;
    size_t cap;
} PltVec;

static int got_find(const GotVec *gv, const SymKey *key, size_t *idx)
{
    for (size_t i = 0; i < gv->count; i++) {
        if (key_equal(&gv->items[i].key, key)) {
            *idx = i;
            return 1;
        }
    }
    return 0;
}

static int got_get_or_add(GotVec *gv, const ResolvedSym *res,
                          uint64_t *rodata_size, size_t *idx_out)
{
    SymKey key = resolved_key(res);
    size_t idx = 0;
    if (got_find(gv, &key, &idx)) {
        *idx_out = idx;
        return ELF_EXEC_OK;
    }
    if (gv->count == gv->cap) {
        size_t ncap = gv->cap == 0u ? 16u : gv->cap * 2u;
        if (ncap < gv->cap || ncap > SIZE_MAX / sizeof(GotEntry)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        GotEntry *p =
            (GotEntry *)realloc(gv->items, ncap * sizeof(GotEntry));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        gv->items = p;
        gv->cap = ncap;
    }
    uint64_t off = 0;
    int rc = align_up_u64(*rodata_size, 8u, &off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (off > UINT64_MAX - 8u) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *rodata_size = off + 8u;
    GotEntry *e = &gv->items[gv->count];
    e->key = key;
    e->res = *res;
    e->off = off;
    *idx_out = gv->count;
    gv->count++;
    return ELF_EXEC_OK;
}

static int plt_find(const PltVec *pv, const SymKey *key, size_t *idx)
{
    for (size_t i = 0; i < pv->count; i++) {
        if (key_equal(&pv->items[i].key, key)) {
            *idx = i;
            return 1;
        }
    }
    return 0;
}

static int plt_get_or_add(PltVec *pv, const SymKey *key, size_t got_index,
                          uint64_t *text_size, uint64_t *off_out,
                          size_t *idx_out)
{
    size_t idx = 0;
    if (plt_find(pv, key, &idx)) {
        *off_out = pv->items[idx].off;
        *idx_out = idx;
        return ELF_EXEC_OK;
    }
    if (pv->count == pv->cap) {
        size_t ncap = pv->cap == 0u ? 16u : pv->cap * 2u;
        if (ncap < pv->cap || ncap > SIZE_MAX / sizeof(PltEntry)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        PltEntry *p =
            (PltEntry *)realloc(pv->items, ncap * sizeof(PltEntry));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        pv->items = p;
        pv->cap = ncap;
    }
    uint64_t off = 0;
    int rc = align_up_u64(*text_size, 16u, &off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (off > UINT64_MAX - 16u) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *text_size = off + 16u;
    PltEntry *e = &pv->items[pv->count];
    e->key = *key;
    e->off = off;
    e->got_index = got_index;
    *off_out = off;
    *idx_out = pv->count;
    pv->count++;
    return ELF_EXEC_OK;
}

static int sym_address(const uint64_t group_vaddr[GRP_COUNT],
                       const ResolvedSym *r, uint64_t *out)
{
    if (!r->defined || r->kind == 0) {
        *out = 0u;
        return ELF_EXEC_OK;
    }
    if (r->kind == 2) {
        *out = r->value;
        return ELF_EXEC_OK;
    }
    if (r->kind == 1 && r->group >= 0 && r->group < GRP_COUNT) {
        return add_u64(group_vaddr[r->group], r->value, out);
    }
    return ELF_EXEC_ERR_BAD_ELF;
}

/* Compute signed 32-bit `pos + add - neg` and report overflow. */
static int calc_s32(uint64_t pos, int64_t add, uint64_t neg, uint32_t *out)
{
    int64_t ps;
    int64_t ns;
    memcpy(&ps, &pos, sizeof ps);
    memcpy(&ns, &neg, sizeof ns);
    if ((ns > 0 && ps < INT64_MIN + ns) ||
        (ns < 0 && ps > INT64_MAX + ns)) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t base = ps - ns;
    if (add > 0 && base > INT64_MAX - add) {
        return ELF_EXEC_ERR_RELOC;
    }
    if (add < 0 && base < INT64_MIN - add) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t val = base + add;
    if (val < (int64_t)INT32_MIN || val > (int64_t)INT32_MAX) {
        return ELF_EXEC_ERR_RELOC;
    }
    *out = (uint32_t)(int32_t)val;
    return ELF_EXEC_OK;
}

static int calc_u32(uint64_t pos, int64_t add, uint32_t *out)
{
    uint64_t val;
    if (add < 0) {
        uint64_t mag = (uint64_t)(-(add + 1)) + 1u;
        if (pos < mag) {
            return ELF_EXEC_ERR_RELOC;
        }
        val = pos - mag;
    } else {
        if (pos > UINT64_MAX - (uint64_t)add) {
            return ELF_EXEC_ERR_RELOC;
        }
        val = pos + (uint64_t)add;
    }
    if (val > (uint64_t)UINT32_MAX) {
        return ELF_EXEC_ERR_RELOC;
    }
    *out = (uint32_t)val;
    return ELF_EXEC_OK;
}

static int apply_reloc(uint8_t *buf, uint64_t buf_size, uint64_t off,
                       uint32_t type, uint64_t S, int64_t A, uint64_t P,
                       int use_plt, uint64_t L, int use_got, uint64_t G)
{
    uint64_t width = reloc_width(type);
    if (off > buf_size || width > buf_size - off) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint8_t *p = buf + (size_t)off;
    switch (type) {
    case R_X86_64_NONE:
        return ELF_EXEC_OK;
    case R_X86_64_64: {
        uint64_t val = S + (uint64_t)A;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_X86_64_PC64: {
        uint64_t val = S + (uint64_t)A - P;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_X86_64_32: {
        uint32_t v = 0;
        int rc = calc_u32(S, A, &v);
        if (rc == ELF_EXEC_OK) {
            wr_u32(p, v);
        }
        return rc;
    }
    case R_X86_64_32S: {
        uint32_t v = 0;
        int rc = calc_s32(S, A, 0u, &v);
        if (rc == ELF_EXEC_OK) {
            wr_u32(p, v);
        }
        return rc;
    }
    case R_X86_64_PC32:
    case R_X86_64_PLT32: {
        uint64_t target = S;
        if (type == R_X86_64_PLT32 && use_plt) {
            target = L;
        }
        uint32_t v = 0;
        int rc = calc_s32(target, A, P, &v);
        if (rc == ELF_EXEC_OK) {
            wr_u32(p, v);
        }
        return rc;
    }
    case R_X86_64_GOTPCREL:
    case R_X86_64_GOTPCRELX:
    case R_X86_64_REX_GOTPCRELX: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t v = 0;
        int rc = calc_s32(G, A, P, &v);
        if (rc == ELF_EXEC_OK) {
            wr_u32(p, v);
        }
        return rc;
    }
    default:
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
}

static int build_exec_symbols(const LinkCtx *ctx,
                              const uint64_t group_vaddr[GRP_COUNT],
                              ElfExecSymbol **out_syms, size_t *out_count)
{
    size_t cap = ctx->globals.count;
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        cap += ctx->objs[oi].sym_count;
    }
    ElfExecSymbol *syms =
        (ElfExecSymbol *)calloc(cap == 0u ? 1u : cap, sizeof *syms);
    if (syms == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    size_t count = 0u;
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->sym_count; si++) {
            const LinkSym *s = &obj->syms[si];
            if (s->bind != STB_LOCAL || s->type == STT_SECTION ||
                s->name[0] == '\0' || !s->alive) {
                continue;
            }
            ElfExecSymbol e;
            memset(&e, 0, sizeof e);
            e.name = s->name;
            e.size = s->size;
            e.bind = ELF_EXEC_SYM_LOCAL;
            e.type = s->type <= STT_SECTION ? (int)s->type
                                            : ELF_EXEC_TYPE_NOTYPE;
            if (s->group >= 0) {
                e.section = s->group;
                e.value = s->value;
            } else if (s->is_abs) {
                e.section = ELF_EXEC_SECTION_ABS;
                e.value = s->value;
            } else {
                continue;
            }
            syms[count++] = e;
        }
    }
    for (size_t gi = 0; gi < ctx->globals.count; gi++) {
        const GlobalSym *g = &ctx->globals.items[gi];
        if (!g->defined || g->name == NULL || g->name[0] == '\0' ||
            !g->alive) {
            continue;
        }
        ElfExecSymbol e;
        memset(&e, 0, sizeof e);
        e.name = g->name;
        e.size = g->size;
        e.bind = g->def_bind == STB_WEAK ? ELF_EXEC_SYM_WEAK
                                          : ELF_EXEC_SYM_GLOBAL;
        e.type = g->type <= STT_SECTION ? (int)g->type
                                        : ELF_EXEC_TYPE_NOTYPE;
        if (g->kind == 2) {
            e.section = ELF_EXEC_SECTION_ABS;
            e.value = g->value;
        } else if (g->kind == 1 && g->group >= 0) {
            e.section = g->group;
            e.value = g->value;
        } else {
            continue;
        }
        syms[count++] = e;
    }
    (void)group_vaddr;
    *out_syms = syms;
    *out_count = count;
    return ELF_EXEC_OK;
}

typedef struct {
    size_t obj;
    uint32_t sec;
} GcWorkItem;

static void gc_mark_section(LinkCtx *ctx, size_t obj_index, uint32_t sec_index,
                            GcWorkItem *queue, size_t *tail)
{
    if (obj_index >= ctx->obj_count) {
        return;
    }
    LinkObj *obj = &ctx->objs[obj_index];
    if ((size_t)sec_index >= obj->section_count) {
        return;
    }
    LinkSection *ls = &obj->sections[sec_index];
    if (ls->group < 0 || ls->group == GRP_BSS || ls->alive) {
        return;
    }
    ls->alive = 1u;
    queue[*tail].obj = obj_index;
    queue[*tail].sec = sec_index;
    (*tail)++;
}

static void gc_mark_section_by_value(LinkCtx *ctx, int group, uint64_t value,
                                     GcWorkItem *queue, size_t *tail)
{
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            LinkSection *ls = &obj->sections[si];
            if (ls->group != group) {
                continue;
            }
            if (value >= ls->orig_off &&
                value - ls->orig_off < ls->size) {
                gc_mark_section(ctx, oi, (uint32_t)si, queue, tail);
                return;
            }
        }
    }
}

/* Mark-and-sweep section GC over the merged input model.  Only data-bearing
 * allocated groups (text, rodata, data) are collected; `.bss` sections are
 * retained so common/local-common offsets remain stable. */
static int gc_sections(LinkCtx *ctx, const ElfLinkOptions *opts,
                       GlobalSym *entry_g)
{
    size_t total_sections = 0u;
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        total_sections += ctx->objs[oi].section_count;
    }
    GcWorkItem *queue = NULL;
    if (total_sections > 0u) {
        if (total_sections > SIZE_MAX / sizeof *queue) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        queue = (GcWorkItem *)calloc(total_sections, sizeof *queue);
        if (queue == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            LinkSection *ls = &obj->sections[si];
            if (ls->group >= 0 && ls->group != GRP_BSS) {
                ls->alive = 0u;
            } else {
                ls->alive = 1u;
            }
        }
    }
    size_t head = 0u;
    size_t tail = 0u;
    if (entry_g != NULL && entry_g->defined && entry_g->kind == 1 &&
        entry_g->group >= 0 && entry_g->group != GRP_BSS) {
        if (entry_g->def_obj < ctx->obj_count &&
            entry_g->def_section != UINT32_MAX) {
            gc_mark_section(ctx, entry_g->def_obj, entry_g->def_section,
                            queue, &tail);
        }
        gc_mark_section_by_value(ctx, entry_g->group, entry_g->value, queue,
                                 &tail);
    }
    while (head < tail) {
        GcWorkItem item = queue[head++];
        LinkSection *src = &ctx->objs[item.obj].sections[item.sec];
        int group = src->group;
        const RelocVec *rv = &ctx->relocs[group];
        for (size_t ri = 0; ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (rel->obj_index != item.obj ||
                rel->src_section != item.sec) {
                continue;
            }
            const LinkObj *robj = &ctx->objs[rel->obj_index];
            if ((size_t)rel->sym_index >= robj->sym_count) {
                continue;
            }
            const LinkSym *s = &robj->syms[rel->sym_index];
            if (s->bind == STB_LOCAL) {
                if (s->group >= 0 && s->section_index != UINT32_MAX) {
                    gc_mark_section(ctx, rel->obj_index, s->section_index,
                                    queue, &tail);
                }
                continue;
            }
            if (s->global_index < 0 ||
                (size_t)s->global_index >= ctx->globals.count) {
                continue;
            }
            const GlobalSym *g = &ctx->globals.items[s->global_index];
            if (!g->defined || g->kind != 1 || g->group < 0) {
                continue;
            }
            if (g->def_obj < ctx->obj_count &&
                g->def_section != UINT32_MAX) {
                gc_mark_section(ctx, g->def_obj, g->def_section, queue,
                                &tail);
            }
            gc_mark_section_by_value(ctx, g->group, g->value, queue, &tail);
        }
    }
    free(queue);

    /* Compact each collected group in deterministic input order. */
    for (int g = 0; g < GRP_BSS; g++) {
        uint64_t new_size = 0u;
        uint64_t new_align = 0u;
        for (size_t oi = 0; oi < ctx->obj_count; oi++) {
            LinkObj *obj = &ctx->objs[oi];
            for (size_t si = 0; si < obj->section_count; si++) {
                LinkSection *ls = &obj->sections[si];
                if (ls->group != g || !ls->alive) {
                    continue;
                }
                uint64_t off = 0u;
                int rc = align_up_u64(new_size, ls->align, &off);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                if (ls->size > UINT64_MAX - off) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                ls->out_off = off;
                new_size = off + ls->size;
                if (ls->align > new_align) {
                    new_align = ls->align;
                }
            }
        }
        ctx->group_size[g] = new_size;
        ctx->group_align[g] = new_align;
    }

    /* Relocate symbols to the compacted offsets and mark dead ones. */
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->sym_count; si++) {
            LinkSym *s = &obj->syms[si];
            s->alive = 1u;
            if (s->group >= 0 && s->group != GRP_BSS) {
                if ((size_t)s->section_index >= obj->section_count) {
                    s->alive = 0u;
                    continue;
                }
                const LinkSection *ls = &obj->sections[s->section_index];
                if (!ls->alive) {
                    s->alive = 0u;
                    continue;
                }
                uint64_t delta = s->value - ls->orig_off;
                s->value = ls->out_off + delta;
            }
        }
    }
    for (size_t gi = 0; gi < ctx->globals.count; gi++) {
        GlobalSym *g = &ctx->globals.items[gi];
        g->alive = 1u;
        if (!g->defined || g->kind != 1 || g->group < 0 ||
            g->group == GRP_BSS) {
            continue;
        }
        if (g->def_obj >= ctx->obj_count ||
            g->def_section == UINT32_MAX) {
            g->alive = 0u;
            continue;
        }
        const LinkSection *ls =
            &ctx->objs[g->def_obj].sections[g->def_section];
        if (!ls->alive) {
            g->alive = 0u;
            continue;
        }
        uint64_t delta = g->value - ls->orig_off;
        g->value = ls->out_off + delta;
    }

    /* Drop relocations from dead sections and remap live offsets. */
    for (int g = 0; g < GRP_BSS; g++) {
        RelocVec *rv = &ctx->relocs[g];
        size_t keep = 0u;
        for (size_t ri = 0; ri < rv->count; ri++) {
            LinkReloc rel = rv->items[ri];
            if (rel.obj_index >= ctx->obj_count) {
                continue;
            }
            LinkObj *obj = &ctx->objs[rel.obj_index];
            if ((size_t)rel.src_section >= obj->section_count) {
                continue;
            }
            LinkSection *src = &obj->sections[rel.src_section];
            if (!src->alive) {
                continue;
            }
            rel.offset = src->out_off + rel.input_offset;
            if (keep != ri) {
                rv->items[keep] = rel;
            }
            keep++;
        }
        rv->count = keep;
    }
    (void)opts;
    return ELF_EXEC_OK;
}

static int link_executable(LinkCtx *ctx, const ElfLinkOptions *opts,
                           uint8_t **out_buf, size_t *out_len)
{
    int rc = ELF_EXEC_OK;

    /* Determine entry symbol / startup generation. */
    int use_startup = 0;
    const char *entry_name = "_start";
    int mode = opts->entry_mode;
    const char *want_entry = opts->entry_symbol;
    if (mode == ELF_LINK_ENTRY_AUTO) {
        size_t idx = 0;
        if (find_global_named(ctx, "_start", &idx) &&
            ctx->globals.items[idx].defined) {
            entry_name = "_start";
            use_startup = 0;
        } else if (find_global_named(ctx, "main", &idx) &&
                   ctx->globals.items[idx].defined) {
            entry_name = "main";
            use_startup = 1;
        } else {
            return ELF_EXEC_ERR_UNDEFINED;
        }
    } else if (mode == ELF_LINK_ENTRY_SYMBOL) {
        entry_name = want_entry == NULL ? "_start" : want_entry;
        use_startup = 0;
    } else if (mode == ELF_LINK_ENTRY_STARTUP_MAIN) {
        entry_name = want_entry == NULL ? "main" : want_entry;
        use_startup = 1;
    } else {
        return ELF_EXEC_ERR_INVALID;
    }
    size_t entry_gi = 0;
    if (!find_global_named(ctx, entry_name, &entry_gi)) {
        return ELF_EXEC_ERR_UNDEFINED;
    }
    GlobalSym *entry_g = &ctx->globals.items[entry_gi];
    if (!entry_g->defined || entry_g->kind != 1 ||
        entry_g->group != GRP_TEXT) {
        return ELF_EXEC_ERR_UNDEFINED;
    }
    if ((opts->link_flags & ELF_LINK_FLAG_GC_SECTIONS) != 0u) {
        rc = gc_sections(ctx, opts, entry_g);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    }
    uint64_t orig_text_size = ctx->group_size[GRP_TEXT];
    uint64_t text_size = ctx->group_size[GRP_TEXT];
    uint64_t rodata_size = ctx->group_size[GRP_RODATA];
    uint64_t data_size = ctx->group_size[GRP_DATA];
    uint64_t bss_size = ctx->group_size[GRP_BSS];
    if (!entry_g->alive) {
        return ELF_EXEC_ERR_UNDEFINED;
    }
    uint64_t entry_off = entry_g->value;
    if (entry_off >= orig_text_size) {
        return ELF_EXEC_ERR_RANGE;
    }

    /* Discover GOT slots and PLT stubs needed by relocations. */
    GotVec gots;
    PltVec plts;
    memset(&gots, 0, sizeof gots);
    memset(&plts, 0, sizeof plts);
    for (int g = 0; g < GRP_COUNT && rc == ELF_EXEC_OK; g++) {
        const RelocVec *rv = &ctx->relocs[g];
        for (size_t ri = 0; ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (rel->type == R_X86_64_GOTPCREL ||
                rel->type == R_X86_64_GOTPCRELX ||
                rel->type == R_X86_64_REX_GOTPCRELX) {
                ResolvedSym res;
                rc = resolve_reloc_sym(ctx, rel->obj_index,
                                       rel->sym_index, 1, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve relocation symbol");
                    break;
                }
                size_t gi = 0;
                rc = got_get_or_add(&gots, &res, &rodata_size, &gi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            } else if (rel->type == R_X86_64_PLT32 &&
                       (opts->link_flags & ELF_LINK_FLAG_FORCE_PLT) != 0u) {
                ResolvedSym res;
                rc = resolve_reloc_sym(ctx, rel->obj_index,
                                       rel->sym_index, 1, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve relocation symbol");
                    break;
                }
                if (!res.defined || !res.is_global || res.kind != 1 ||
                    res.group != GRP_TEXT) {
                    continue;
                }
                size_t gi = 0;
                rc = got_get_or_add(&gots, &res, &rodata_size, &gi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
                SymKey key = resolved_key(&res);
                uint64_t poff = 0;
                size_t pi = 0;
                rc = plt_get_or_add(&plts, &key, gi, &text_size, &poff,
                                    &pi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            }
        }
    }
    if (rc != ELF_EXEC_OK) {
        free(gots.items);
        free(plts.items);
        return rc;
    }
    if (text_size > (uint64_t)SIZE_MAX ||
        rodata_size > (uint64_t)SIZE_MAX ||
        data_size > (uint64_t)SIZE_MAX) {
        free(gots.items);
        free(plts.items);
        return ELF_EXEC_ERR_TOO_LARGE;
    }

    uint64_t bss_align = ctx->group_align[GRP_BSS];
    if (bss_align == 0u) {
        bss_align = 16u;
    }
    size_t startup_len = use_startup ? 26u : 0u;
    ExecLayout lay;
    rc = compute_layout(opts->base_vaddr == 0u
                            ? (uint64_t)ELF_EXEC_DEFAULT_BASE
                            : opts->base_vaddr,
                        startup_len, (size_t)text_size,
                        (size_t)rodata_size, (size_t)data_size,
                        (size_t)bss_size, (size_t)bss_align, &lay);
    if (rc != ELF_EXEC_OK) {
        free(gots.items);
        free(plts.items);
        return rc;
    }

    size_t tsz = (size_t)text_size;
    size_t rsz = (size_t)rodata_size;
    size_t dsz = (size_t)data_size;
    uint8_t *text_buf =
        (uint8_t *)calloc(tsz == 0u ? 1u : tsz, 1u);
    uint8_t *ro_buf =
        (uint8_t *)calloc(rsz == 0u ? 1u : rsz, 1u);
    uint8_t *da_buf =
        (uint8_t *)calloc(dsz == 0u ? 1u : dsz, 1u);
    if (text_buf == NULL || ro_buf == NULL || da_buf == NULL) {
        free(text_buf);
        free(ro_buf);
        free(da_buf);
        free(gots.items);
        free(plts.items);
        return ELF_EXEC_ERR_NOMEM;
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            const LinkSection *ls = &obj->sections[si];
            if (ls->group < 0 || !ls->alive || ls->data == NULL ||
                ls->size == 0u) {
                continue;
            }
            uint8_t *dst = NULL;
            if (ls->group == GRP_TEXT) {
                dst = text_buf;
            } else if (ls->group == GRP_RODATA) {
                dst = ro_buf;
            } else if (ls->group == GRP_DATA) {
                dst = da_buf;
            } else {
                continue;
            }
            if (ls->out_off > (uint64_t)(ls->group == GRP_TEXT
                                              ? tsz
                                              : ls->group == GRP_RODATA
                                                    ? rsz
                                                    : dsz) ||
                ls->size >
                    (uint64_t)(ls->group == GRP_TEXT
                                   ? tsz
                                   : ls->group == GRP_RODATA ? rsz : dsz) -
                        ls->out_off) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            memcpy(dst + (size_t)ls->out_off, ls->data, (size_t)ls->size);
        }
        if (rc != ELF_EXEC_OK) {
            break;
        }
    }

    uint64_t grp_vaddr[GRP_COUNT];
    grp_vaddr[GRP_TEXT] = lay.text_vaddr;
    grp_vaddr[GRP_RODATA] = lay.rodata_vaddr;
    grp_vaddr[GRP_DATA] = lay.data_vaddr;
    grp_vaddr[GRP_BSS] = lay.bss_vaddr;

    /* Fill GOT slots. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < gots.count; i++) {
        uint64_t S = 0;
        rc = sym_address(grp_vaddr, &gots.items[i].res, &S);
        if (rc == ELF_EXEC_OK) {
            if (gots.items[i].off > (uint64_t)rsz - 8u) {
                rc = ELF_EXEC_ERR_RELOC;
            } else {
                wr_u64(ro_buf + (size_t)gots.items[i].off, S);
            }
        }
    }
    /* Fill PLT stubs: ff 25 <disp32> ; nops. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < plts.count; i++) {
        size_t gi = plts.items[i].got_index;
        uint64_t slot_addr = 0;
        uint64_t stub_addr = 0;
        rc = add_u64(lay.rodata_vaddr, gots.items[gi].off, &slot_addr);
        if (rc == ELF_EXEC_OK) {
            rc = add_u64(lay.text_vaddr, plts.items[i].off, &stub_addr);
        }
        if (rc != ELF_EXEC_OK) {
            break;
        }
        uint32_t disp = 0;
        rc = calc_s32(slot_addr, 0, stub_addr + 6u, &disp);
        if (rc == ELF_EXEC_OK) {
            if (plts.items[i].off > (uint64_t)tsz - 16u) {
                rc = ELF_EXEC_ERR_RELOC;
            } else {
                uint8_t *p = text_buf + (size_t)plts.items[i].off;
                p[0] = 0xffu;
                p[1] = 0x25u;
                wr_u32(p + 2u, disp);
                memset(p + 6u, 0x90, 10u);
            }
        }
    }

    /* Apply relocations into the merged section images. */
    for (int g = 0; g < GRP_COUNT && rc == ELF_EXEC_OK; g++) {
        uint8_t *buf = NULL;
        uint64_t bufsz = 0;
        if (g == GRP_TEXT) {
            buf = text_buf;
            bufsz = text_size;
        } else if (g == GRP_RODATA) {
            buf = ro_buf;
            bufsz = rodata_size;
        } else if (g == GRP_DATA) {
            buf = da_buf;
            bufsz = data_size;
        } else if (ctx->relocs[g].count > 0u) {
            rc = ELF_EXEC_ERR_RELOC;
            break;
        } else {
            continue;
        }
        const RelocVec *rv = &ctx->relocs[g];
        for (size_t ri = 0; ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (rel->type == R_X86_64_NONE) {
                continue;
            }
            if (reloc_width(rel->type) == 0u) {
                rc = ELF_EXEC_ERR_UNSUPPORTED;
                record_reloc_error(ctx, opts, rc, rel,
                                   "unsupported relocation type");
                break;
            }
            ResolvedSym res;
            rc = resolve_reloc_sym(ctx, rel->obj_index, rel->sym_index, 1,
                                   &res);
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "cannot resolve relocation symbol");
                break;
            }
            uint64_t S = 0;
            rc = sym_address(grp_vaddr, &res, &S);
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "invalid relocation target address");
                break;
            }
            uint64_t P = 0;
            rc = add_u64(grp_vaddr[g], rel->offset, &P);
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "relocation address arithmetic overflow");
                break;
            }
            int use_got = 0;
            uint64_t G = 0;
            if (rel->type == R_X86_64_GOTPCREL ||
                rel->type == R_X86_64_GOTPCRELX ||
                rel->type == R_X86_64_REX_GOTPCRELX) {
                SymKey key = resolved_key(&res);
                size_t gi = 0;
                if (!got_find(&gots, &key, &gi)) {
                    rc = ELF_EXEC_ERR_RELOC;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "GOT slot missing for relocation");
                    break;
                }
                use_got = 1;
                rc = add_u64(lay.rodata_vaddr, gots.items[gi].off, &G);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "GOT address arithmetic overflow");
                    break;
                }
            }
            int use_plt = 0;
            uint64_t L = 0;
            if (rel->type == R_X86_64_PLT32) {
                SymKey key = resolved_key(&res);
                size_t pi = 0;
                if (plt_find(&plts, &key, &pi)) {
                    use_plt = 1;
                    rc = add_u64(lay.text_vaddr, plts.items[pi].off, &L);
                    if (rc != ELF_EXEC_OK) {
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "PLT address arithmetic overflow");
                        break;
                    }
                }
            }
            rc = apply_reloc(buf, bufsz, rel->offset, rel->type, S,
                             rel->addend, P, use_plt, L, use_got, G);
            if (rc != ELF_EXEC_OK) {
                const char *detail = "relocation value out of range";
                if (rc == ELF_EXEC_ERR_UNSUPPORTED) {
                    detail = "unsupported relocation type";
                } else if (rel->type == R_X86_64_PC32 ||
                           rel->type == R_X86_64_PLT32) {
                    detail = "32-bit PC-relative displacement overflow";
                } else if (rel->type == R_X86_64_GOTPCREL ||
                           rel->type == R_X86_64_GOTPCRELX ||
                           rel->type == R_X86_64_REX_GOTPCRELX) {
                    detail = "32-bit GOT-relative displacement overflow";
                } else if (rel->type == R_X86_64_32) {
                    detail = "32-bit unsigned absolute value overflow";
                } else if (rel->type == R_X86_64_32S) {
                    detail = "32-bit signed absolute value overflow";
                }
                record_reloc_error(ctx, opts, rc, rel, detail);
                break;
            }
        }
    }
    if (rc != ELF_EXEC_OK) {
        free(text_buf);
        free(ro_buf);
        free(da_buf);
        free(gots.items);
        free(plts.items);
        return rc;
    }

    ElfExecSymbol *exec_syms = NULL;
    size_t exec_sym_count = 0u;
    rc = build_exec_symbols(ctx, grp_vaddr, &exec_syms, &exec_sym_count);
    if (rc == ELF_EXEC_OK) {
        ElfExecImage img;
        memset(&img, 0, sizeof img);
        img.text = text_buf;
        img.text_size = tsz;
        img.rodata = ro_buf;
        img.rodata_size = rsz;
        img.data = da_buf;
        img.data_size = dsz;
        img.bss_size = (size_t)bss_size;
        img.bss_align = (size_t)bss_align;
        img.base_vaddr = lay.base;
        img.entry_mode = use_startup ? ELF_EXEC_ENTRY_STARTUP_MAIN
                                     : ELF_EXEC_ENTRY_EXPLICIT;
        img.main_offset = use_startup ? (size_t)entry_off : 0u;
        img.entry_offset = use_startup ? 0u : (size_t)entry_off;
        img.symbols = exec_syms;
        img.symbol_count = exec_sym_count;
        img.debug_file = opts->debug_file;
        img.lines = opts->lines;
        img.line_count = opts->line_count;
        img.options = opts->options;
        rc = elf_exec_emit(&img, out_buf, out_len);
    }
    free(exec_syms);
    free(text_buf);
    free(ro_buf);
    free(da_buf);
    free(gots.items);
    free(plts.items);
    return rc;
}

/* --------------------------------------------------------------------- */
/* Relocatable output                                                     */
/* --------------------------------------------------------------------- */

static int obj_sym_to_out(const LinkObj *obj, uint32_t sym_index,
                          uint32_t *out)
{
    if (obj->sym_to_out == NULL || (size_t)sym_index >= obj->sym_count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    uint32_t v = obj->sym_to_out[sym_index];
    if (v == UINT32_MAX) {
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
    *out = v;
    return ELF_EXEC_OK;
}

static int link_relocatable(LinkCtx *ctx, uint8_t **out_buf, size_t *out_len)
{
    int rc = ELF_EXEC_OK;
    OutSymVec syms;
    memset(&syms, 0, sizeof syms);
    Buf symtab = { NULL, 0u, 0u };
    Buf strtab = { NULL, 0u, 0u };
    Buf rela[3];
    memset(rela, 0, sizeof rela);
    int has_rela[3];
    memset(has_rela, 0, sizeof has_rela);
    Buf shstr = { NULL, 0u, 0u };
    /* Group data buffers. */
    size_t gsz[GRP_COUNT];
    for (int g = 0; g < GRP_COUNT; g++) {
        if (ctx->group_size[g] > (uint64_t)SIZE_MAX) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        gsz[g] = (size_t)ctx->group_size[g];
    }
    uint8_t *gbuf[GRP_COUNT];
    memset(gbuf, 0, sizeof gbuf);
    for (int g = 0; g < GRP_COUNT; g++) {
        if (g == GRP_BSS || gsz[g] == 0u) {
            continue;
        }
        gbuf[g] = (uint8_t *)calloc(gsz[g], 1u);
        if (gbuf[g] == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
            goto fail;
        }
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            const LinkSection *ls = &obj->sections[si];
            if (ls->group < 0 || ls->data == NULL || ls->size == 0u) {
                continue;
            }
            if (ls->group == GRP_BSS) {
                continue;
            }
            if (ls->out_off > (uint64_t)gsz[ls->group] ||
                ls->size > (uint64_t)gsz[ls->group] - ls->out_off) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                goto fail;
            }
            memcpy(gbuf[ls->group] + (size_t)ls->out_off, ls->data,
                   (size_t)ls->size);
        }
    }

    /* Symbol table: null, 4 section symbols, per-object locals, globals. */
    OutSym null_sym;
    memset(&null_sym, 0, sizeof null_sym);
    rc = outsym_push(&syms, null_sym);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    uint32_t sec_sym_idx[GRP_COUNT];
    for (int g = 0; g < GRP_COUNT; g++) {
        OutSym s;
        memset(&s, 0, sizeof s);
        s.name = "";
        s.bind = STB_LOCAL;
        s.type = STT_SECTION;
        s.shndx = (uint16_t)(1 + g);
        s.value = 0u;
        s.size = 0u;
        sec_sym_idx[g] = (uint32_t)syms.count;
        rc = outsym_push(&syms, s);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        if (obj->sym_count > 0u) {
            obj->sym_to_out =
                (uint32_t *)malloc(obj->sym_count * sizeof(uint32_t));
            if (obj->sym_to_out == NULL) {
                rc = ELF_EXEC_ERR_NOMEM;
                goto fail;
            }
            for (size_t k = 0; k < obj->sym_count; k++) {
                obj->sym_to_out[k] = UINT32_MAX;
            }
        }
        for (size_t si = 0; si < obj->sym_count; si++) {
            const LinkSym *s = &obj->syms[si];
            if (s->bind != STB_LOCAL) {
                continue;
            }
            if (s->type == STT_SECTION) {
                if (s->group >= 0 && s->group < GRP_COUNT) {
                    obj->sym_to_out[si] = sec_sym_idx[s->group];
                }
                continue;
            }
            OutSym o;
            memset(&o, 0, sizeof o);
            o.name = s->name;
            o.bind = STB_LOCAL;
            o.type = s->type;
            o.other = s->other;
            o.size = s->size;
            if (s->group >= 0) {
                o.shndx = (uint16_t)(1 + s->group);
                o.value = s->value;
            } else if (s->is_abs) {
                o.shndx = (uint16_t)SHN_ABS;
                o.value = s->value;
            } else if (s->group == -2) {
                continue;
            } else {
                o.shndx = (uint16_t)SHN_UNDEF;
                o.value = 0u;
            }
            obj->sym_to_out[si] = (uint32_t)syms.count;
            rc = outsym_push(&syms, o);
            if (rc != ELF_EXEC_OK) {
                goto fail;
            }
        }
    }
    size_t local_count = syms.count;
    for (size_t gi = 0; gi < ctx->globals.count; gi++) {
        GlobalSym *g = &ctx->globals.items[gi];
        OutSym o;
        memset(&o, 0, sizeof o);
        o.name = g->name;
        o.type = g->type;
        o.other = g->other;
        o.size = g->size;
        if (g->defined) {
            o.bind = g->def_bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
            if (g->kind == 2) {
                o.shndx = (uint16_t)SHN_ABS;
                o.value = g->value;
            } else if (g->kind == 1 && g->group >= 0 &&
                       g->group < GRP_COUNT) {
                o.shndx = (uint16_t)(1 + g->group);
                o.value = g->value;
            } else {
                o.shndx = (uint16_t)SHN_UNDEF;
                o.value = 0u;
            }
        } else {
            o.shndx = (uint16_t)SHN_UNDEF;
            o.value = 0u;
            o.bind = g->bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
        }
        g->out_index = (uint32_t)syms.count;
        rc = outsym_push(&syms, o);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->sym_count; si++) {
            const LinkSym *s = &obj->syms[si];
            if (s->bind == STB_LOCAL || s->global_index < 0) {
                continue;
            }
            size_t gi = (size_t)s->global_index;
            if (gi >= ctx->globals.count) {
                rc = ELF_EXEC_ERR_BAD_ELF;
                goto fail;
            }
            obj->sym_to_out[si] = ctx->globals.items[gi].out_index;
        }
    }

    /* Serialize symtab + strtab with our own name layout. */
    rc = buf_u8(&strtab, 0u);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    uint32_t *name_offs = NULL;
    if (syms.count > 0u) {
        name_offs = (uint32_t *)calloc(syms.count, sizeof *name_offs);
        if (name_offs == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
            goto fail;
        }
    }
    for (size_t i = 0; i < syms.count; i++) {
        const OutSym *s = &syms.syms[i];
        uint32_t noff = 0u;
        if (s->name != NULL && s->name[0] != '\0') {
            if (strtab.len > (size_t)UINT32_MAX) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            noff = (uint32_t)strtab.len;
            rc = buf_put(&strtab, s->name, strlen(s->name) + 1u);
            if (rc != ELF_EXEC_OK) {
                break;
            }
        }
        name_offs[i] = noff;
    }
    for (size_t i = 0; rc == ELF_EXEC_OK && i < syms.count; i++) {
        const OutSym *s = &syms.syms[i];
        uint8_t info = (uint8_t)((s->bind << 4) | (s->type & 0x0fu));
        rc = buf_u32(&symtab, name_offs[i]);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&symtab, info);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&symtab, s->other);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u16(&symtab, s->shndx);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&symtab, s->value);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&symtab, s->size);
        }
    }
    free(name_offs);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }

    /* Build .rela.<group> payloads for sections with relocations. */
    for (int g = 0; g < 3; g++) {
        const RelocVec *rv = &ctx->relocs[g];
        if (rv->count == 0u) {
            continue;
        }
        has_rela[g] = 1;
        for (size_t ri = 0; rc == ELF_EXEC_OK && ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            uint32_t new_sym = 0;
            rc = obj_sym_to_out(&ctx->objs[rel->obj_index],
                                rel->sym_index, &new_sym);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            uint64_t info =
                ((uint64_t)new_sym << 32) | (uint64_t)rel->type;
            uint64_t addend_bits = (uint64_t)rel->addend;
            const LinkSym *rsym =
                &ctx->objs[rel->obj_index].syms[rel->sym_index];
            if (rsym->bind == STB_LOCAL && rsym->type == STT_SECTION &&
                rsym->group >= 0) {
                /* Section symbols are canonicalized to the merged
                 * section base; fold the original section placement into
                 * the addend. */
                addend_bits += rsym->value;
            }
            rc = buf_u64(&rela[g], rel->offset);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&rela[g], info);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&rela[g], addend_bits);
            }
        }
    }
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }

    /* Section table and file layout. */
    const uint32_t nrels = (uint32_t)(has_rela[0] + has_rela[1] + has_rela[2]);
    const uint32_t shnum = 8u + nrels;
    Shdr sh[11];
    memset(sh, 0, sizeof sh);
    rc = buf_u8(&shstr, 0u);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    const char *sec_names[11] = {
        "", ".text", ".rodata", ".data", ".bss",
        ".symtab", ".strtab", ".shstrtab",
        ".rela.text", ".rela.rodata", ".rela.data"
    };
    uint32_t rela_sec_idx[3] = { 0u, 0u, 0u };
    uint32_t next_sec = 8u;
    for (int g = 0; g < 3; g++) {
        if (has_rela[g]) {
            rela_sec_idx[g] = next_sec++;
        }
    }
    for (uint32_t i = 1u; i < shnum; i++) {
        rc = shstr_add(&shstr, sec_names[i], &sh[i].name);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
    }
    uint64_t align64[GRP_COUNT];
    for (int g = 0; g < GRP_COUNT; g++) {
        align64[g] = ctx->group_align[g] == 0u ? 1u : ctx->group_align[g];
    }
    sh[1].type = SHT_PROGBITS;
    sh[1].flags = SHF_ALLOC | SHF_EXECINSTR;
    sh[1].size = ctx->group_size[GRP_TEXT];
    sh[1].addralign = align64[GRP_TEXT];
    sh[2].type = SHT_PROGBITS;
    sh[2].flags = SHF_ALLOC;
    sh[2].size = ctx->group_size[GRP_RODATA];
    sh[2].addralign = align64[GRP_RODATA];
    sh[3].type = SHT_PROGBITS;
    sh[3].flags = SHF_ALLOC | SHF_WRITE;
    sh[3].size = ctx->group_size[GRP_DATA];
    sh[3].addralign = align64[GRP_DATA];
    sh[4].type = SHT_NOBITS;
    sh[4].flags = SHF_ALLOC | SHF_WRITE;
    sh[4].size = ctx->group_size[GRP_BSS];
    sh[4].addralign = align64[GRP_BSS];
    sh[5].type = SHT_SYMTAB;
    sh[5].size = (uint64_t)symtab.len;
    sh[5].link = 6u;
    sh[5].info = (uint32_t)local_count;
    sh[5].addralign = 8u;
    sh[5].entsize = ELF_SYM_SIZE;
    sh[6].type = SHT_STRTAB;
    sh[6].size = (uint64_t)strtab.len;
    sh[6].addralign = 1u;
    sh[7].type = SHT_STRTAB;
    sh[7].size = (uint64_t)shstr.len;
    sh[7].addralign = 1u;
    for (int g = 0; g < 3; g++) {
        if (!has_rela[g]) {
            continue;
        }
        uint32_t idx = rela_sec_idx[g];
        sh[idx].type = SHT_RELA;
        sh[idx].flags = SHF_INFO_LINK;
        sh[idx].size = (uint64_t)rela[g].len;
        sh[idx].link = 5u;
        sh[idx].info = (uint32_t)(1 + g);
        sh[idx].addralign = 8u;
        sh[idx].entsize = ELF_RELA_SIZE;
    }

    uint64_t cursor = ELF_HDR_SIZE;
    /* .text, .rodata, .data */
    for (uint32_t s = 1u; s <= 3u; s++) {
        rc = align_up_u64(cursor, sh[s].addralign, &cursor);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
        sh[s].offset = cursor;
        if (sh[s].size > UINT64_MAX - cursor) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto fail;
        }
        cursor += sh[s].size;
    }
    /* .bss occupies no file bytes. */
    rc = align_up_u64(cursor, sh[4].addralign, &cursor);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    sh[4].offset = cursor;
    rc = align_up_u64(cursor, 8u, &cursor);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    sh[5].offset = cursor;
    if (sh[5].size > UINT64_MAX - cursor) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }
    cursor += sh[5].size;
    sh[6].offset = cursor;
    if (sh[6].size > UINT64_MAX - cursor) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }
    cursor += sh[6].size;
    sh[7].offset = cursor;
    if (sh[7].size > UINT64_MAX - cursor) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }
    cursor += sh[7].size;
    for (int g = 0; g < 3; g++) {
        if (!has_rela[g]) {
            continue;
        }
        uint32_t idx = rela_sec_idx[g];
        rc = align_up_u64(cursor, 8u, &cursor);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
        sh[idx].offset = cursor;
        if (sh[idx].size > UINT64_MAX - cursor) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto fail;
        }
        cursor += sh[idx].size;
    }
    uint64_t shoff64 = 0;
    rc = align_up_u64(cursor, 8u, &shoff64);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    uint64_t total64 = 0;
    rc = add_u64(shoff64, (uint64_t)shnum * (uint64_t)ELF_SHDR_SIZE,
                 &total64);
    if (rc != ELF_EXEC_OK || total64 > (uint64_t)SIZE_MAX) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }

    Buf out = { NULL, 0u, 0u };
    uint8_t ident[16] = { 0x7fu, 'E', 'L', 'F', 2u, 1u, 1u, 0u };
    rc = buf_put(&out, ident, sizeof ident);
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ET_REL);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)EM_X86_64);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, 1u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u); /* e_entry */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u); /* e_phoff */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, shoff64);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, 0u); /* e_flags */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_HDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, 0u); /* e_phentsize */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, 0u); /* e_phnum */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_SHDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)shnum);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, 7u); /* e_shstrndx */
    }
    for (int g = 0; rc == ELF_EXEC_OK && g < 3; g++) {
        rc = buf_pad_to(&out, sh[1 + g].offset);
        if (rc == ELF_EXEC_OK && sh[1 + g].size > 0u) {
            rc = buf_put(&out, gbuf[g], (size_t)sh[1 + g].size);
        }
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, sh[5].offset);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(&out, symtab.data, symtab.len);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, sh[6].offset);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(&out, strtab.data, strtab.len);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, sh[7].offset);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(&out, shstr.data, shstr.len);
    }
    for (int g = 0; rc == ELF_EXEC_OK && g < 3; g++) {
        if (!has_rela[g]) {
            continue;
        }
        uint32_t idx = rela_sec_idx[g];
        rc = buf_pad_to(&out, sh[idx].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, rela[g].data, rela[g].len);
        }
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, shoff64);
    }
    for (uint32_t i = 0; rc == ELF_EXEC_OK && i < shnum; i++) {
        rc = buf_shdr(&out, &sh[i]);
    }
    if (rc == ELF_EXEC_OK && (uint64_t)out.len != total64) {
        rc = ELF_EXEC_ERR_INVALID;
    }
    if (rc != ELF_EXEC_OK) {
        buf_free(&out);
        goto fail;
    }
    *out_buf = out.data;
    *out_len = out.len;

fail:
    buf_free(&shstr);
    for (int g = 0; g < 3; g++) {
        buf_free(&rela[g]);
    }
    buf_free(&symtab);
    buf_free(&strtab);
    outsym_free(&syms);
    for (int g = 0; g < GRP_COUNT; g++) {
        free(gbuf[g]);
    }
    return rc;
}

/* --------------------------------------------------------------------- */
/* Public linker entry points                                             */
/* --------------------------------------------------------------------- */

int elf_link(const ElfLinkObject *objects, size_t object_count,
             const ElfLinkOptions *options, uint8_t **out_buf,
             size_t *out_len)
{
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (out_buf == NULL || out_len == NULL || objects == NULL ||
        object_count == 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    ElfLinkOptions defaults;
    memset(&defaults, 0, sizeof defaults);
    const ElfLinkOptions *opts = options == NULL ? &defaults : options;
    if (opts->error_info != NULL) {
        memset(opts->error_info, 0, sizeof *opts->error_info);
    }
    if (opts->output_kind != ELF_LINK_OUTPUT_EXECUTABLE &&
        opts->output_kind != ELF_LINK_OUTPUT_RELOCATABLE) {
        return ELF_EXEC_ERR_INVALID;
    }
    ElfArchiveExpansion expansion;
    int exp_rc = elf_expand_archives(objects, object_count, opts, &expansion);
    if (exp_rc != ELF_EXEC_OK) {
        return exp_rc;
    }
    if (expansion.owned != NULL) {
        int rrc = elf_link(expansion.owned, expansion.count, opts, out_buf,
                           out_len);
        free(expansion.owned);
        return rrc;
    }
    LinkCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.obj_count = object_count;
    ctx.objs = (LinkObj *)calloc(object_count, sizeof(LinkObj));
    if (ctx.objs == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    int rc = ELF_EXEC_OK;
    for (size_t i = 0; i < object_count; i++) {
        rc = parse_object(&ctx, &objects[i], &ctx.objs[i]);
        if (rc != ELF_EXEC_OK) {
            ctx_free(&ctx);
            return rc;
        }
    }
    rc = allocate_commons(&ctx);
    if (rc == ELF_EXEC_OK) {
        rc = parse_relocations(&ctx, opts);
    }
    if (rc == ELF_EXEC_OK) {
        if (opts->output_kind == ELF_LINK_OUTPUT_EXECUTABLE) {
            rc = link_executable(&ctx, opts, out_buf, out_len);
        } else {
            rc = link_relocatable(&ctx, out_buf, out_len);
        }
    }
    ctx_free(&ctx);
    return rc;
}

int elf_link_executable(const ElfLinkObject *objects, size_t object_count,
                        const ElfLinkOptions *options, uint8_t **out_buf,
                        size_t *out_len)
{
    ElfLinkOptions opts;
    if (options != NULL) {
        opts = *options;
    } else {
        memset(&opts, 0, sizeof opts);
    }
    opts.output_kind = ELF_LINK_OUTPUT_EXECUTABLE;
    return elf_link(objects, object_count, &opts, out_buf, out_len);
}

int elf_link_relocatable(const ElfLinkObject *objects, size_t object_count,
                         const ElfLinkOptions *options, uint8_t **out_buf,
                         size_t *out_len)
{
    ElfLinkOptions opts;
    if (options != NULL) {
        opts = *options;
    } else {
        memset(&opts, 0, sizeof opts);
    }
    opts.output_kind = ELF_LINK_OUTPUT_RELOCATABLE;
    return elf_link(objects, object_count, &opts, out_buf, out_len);
}
