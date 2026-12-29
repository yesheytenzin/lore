/*
 * x86_64.c — deterministic x86-64 encoder, textual GAS emitter and
 * ELF64 relocatable object writer.  See backend/x86_64.h for the API.
 */
#include "backend/x86_64.h"

#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ELF relocation numbers (x86-64 psABI). */
#define R_X86_64_64_ 1u
#define R_X86_64_PC32_ 2u
#define R_X86_64_PLT32_ 4u
#define R_X86_64_32_ 10u

/* Internal relocation kinds for memory operand planning. */
#define REL_NONE 0
#define REL_SYM_PC32 1
#define REL_LABEL_RIP 2

/* ------------------------------------------------------------------ */
/* Small utilities                                                    */
/* ------------------------------------------------------------------ */

static char *xstrdup(const char *s)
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

static int align_up_size(size_t v, size_t align, size_t *out)
{
    if (align == 0u) {
        align = 1u;
    }
    if ((align & (align - 1u)) != 0u) {
        return X64_ERR_INVALID;
    }
    size_t rem = v % align;
    if (rem == 0u) {
        *out = v;
        return X64_OK;
    }
    size_t add = align - rem;
    if (v > SIZE_MAX - add) {
        return X64_ERR_OVERFLOW;
    }
    *out = v + add;
    return X64_OK;
}

static int align_up_u64(uint64_t v, uint64_t align, uint64_t *out)
{
    if (align == 0u) {
        align = 1u;
    }
    if ((align & (align - 1u)) != 0u) {
        return X64_ERR_INVALID;
    }
    uint64_t rem = v % align;
    if (rem == 0u) {
        *out = v;
        return X64_OK;
    }
    uint64_t add = align - rem;
    if (v > UINT64_MAX - add) {
        return X64_ERR_OVERFLOW;
    }
    *out = v + add;
    return X64_OK;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    int err;
} Str;

static void str_init(Str *s)
{
    s->data = NULL;
    s->len = 0;
    s->cap = 0;
    s->err = X64_OK;
}

static void str_free(Str *s)
{
    free(s->data);
    s->data = NULL;
    s->len = 0;
    s->cap = 0;
    s->err = X64_OK;
}

static void str_reserve(Str *s, size_t extra)
{
    if (s->err != X64_OK) {
        return;
    }
    if (extra > SIZE_MAX - s->len - 1u) {
        s->err = X64_ERR_OVERFLOW;
        return;
    }
    size_t need = s->len + extra + 1u;
    if (need <= s->cap) {
        return;
    }
    size_t cap = s->cap ? s->cap : 64u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    char *p = (char *)realloc(s->data, cap);
    if (p == NULL) {
        s->err = X64_ERR_NOMEM;
        return;
    }
    s->data = p;
    s->cap = cap;
}

static void str_appendn(Str *s, const char *text, size_t n)
{
    if (n == 0u) {
        return;
    }
    str_reserve(s, n);
    if (s->err != X64_OK) {
        return;
    }
    memcpy(s->data + s->len, text, n);
    s->len += n;
    s->data[s->len] = '\0';
}

static void str_append(Str *s, const char *text)
{
    if (text != NULL) {
        str_appendn(s, text, strlen(text));
    }
}

static void str_addf(Str *s, const char *fmt, ...)
{
    if (s->err != X64_OK) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        s->err = X64_ERR_INVALID;
        return;
    }
    size_t un = (size_t)n;
    str_reserve(s, un);
    if (s->err != X64_OK) {
        va_end(ap2);
        return;
    }
    (void)vsnprintf(s->data + s->len, un + 1u, fmt, ap2);
    va_end(ap2);
    s->len += un;
}

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buf;

static int buf_reserve(Buf *b, size_t need)
{
    if (need <= b->cap) {
        return X64_OK;
    }
    size_t cap = b->cap ? b->cap : 64u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            return X64_ERR_OVERFLOW;
        }
        cap *= 2u;
    }
    uint8_t *p = (uint8_t *)realloc(b->data, cap);
    if (p == NULL) {
        return X64_ERR_NOMEM;
    }
    b->data = p;
    b->cap = cap;
    return X64_OK;
}

static int buf_put(Buf *b, const void *src, size_t len)
{
    if (len == 0u) {
        return X64_OK;
    }
    if (src == NULL) {
        return X64_ERR_INVALID;
    }
    if (len > SIZE_MAX - b->len) {
        return X64_ERR_OVERFLOW;
    }
    int rc = buf_reserve(b, b->len + len);
    if (rc != X64_OK) {
        return rc;
    }
    memcpy(b->data + b->len, src, len);
    b->len += len;
    return X64_OK;
}

static int buf_pad(Buf *b, size_t len)
{
    if (len == 0u) {
        return X64_OK;
    }
    if (len > SIZE_MAX - b->len) {
        return X64_ERR_OVERFLOW;
    }
    int rc = buf_reserve(b, b->len + len);
    if (rc != X64_OK) {
        return rc;
    }
    memset(b->data + b->len, 0, len);
    b->len += len;
    return X64_OK;
}

static int buf_u8(Buf *b, uint8_t v)
{
    return buf_put(b, &v, 1u);
}

static int buf_u16(Buf *b, uint16_t v)
{
    uint8_t x[2];
    x[0] = (uint8_t)(v & 0xffu);
    x[1] = (uint8_t)((v >> 8) & 0xffu);
    return buf_put(b, x, sizeof x);
}

static int buf_u32(Buf *b, uint32_t v)
{
    uint8_t x[4];
    x[0] = (uint8_t)(v & 0xffu);
    x[1] = (uint8_t)((v >> 8) & 0xffu);
    x[2] = (uint8_t)((v >> 16) & 0xffu);
    x[3] = (uint8_t)((v >> 24) & 0xffu);
    return buf_put(b, x, sizeof x);
}

static int buf_u64(Buf *b, uint64_t v)
{
    uint8_t x[8];
    for (unsigned i = 0; i < 8u; i++) {
        x[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    }
    return buf_put(b, x, sizeof x);
}

static void put_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_u64_le(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    }
}

/* ------------------------------------------------------------------ */
/* Module data structures                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t offset;
    char *line;
} AsmInsn;

typedef struct {
    size_t offset;
    int label;
} BoundLabel;

typedef struct {
    char *name;
    int bound;
    size_t offset;
} LabelDef;

typedef struct {
    char *name;
    int defined;
    X64Section sec;
    uint64_t offset;
    uint64_t size;
    X64SymKind kind;
    X64SymBinding binding;
} Symbol;

typedef struct {
    size_t offset;
    char *symbol;
    uint32_t type;
    int64_t addend;
    uint8_t width;
} Reloc;

typedef struct {
    size_t offset;
    int label;
    int32_t addend;
} Fixup;

struct X64Module {
    Buf text;
    Buf rodata;
    Buf data;
    uint64_t bss_size;
    size_t align_rodata;
    size_t align_data;
    size_t align_bss;

    AsmInsn *insns;
    size_t insn_count;
    size_t insn_cap;

    BoundLabel *bound;
    size_t bound_count;
    size_t bound_cap;

    LabelDef *labels;
    size_t label_count;
    size_t label_cap;

    Symbol *syms;
    size_t sym_count;
    size_t sym_cap;

    Reloc *text_relocs;
    size_t text_reloc_count;
    size_t text_reloc_cap;
    Reloc *data_relocs;
    size_t data_reloc_count;
    size_t data_reloc_cap;

    Fixup *fixups;
    size_t fixup_count;
    size_t fixup_cap;
};

X64Module *x64_module_new(void)
{
    return (X64Module *)calloc(1u, sizeof(X64Module));
}

void x64_module_free(X64Module *m)
{
    if (m == NULL) {
        return;
    }
    free(m->text.data);
    free(m->rodata.data);
    free(m->data.data);
    for (size_t i = 0; i < m->insn_count; i++) {
        free(m->insns[i].line);
    }
    free(m->insns);
    free(m->bound);
    for (size_t i = 0; i < m->label_count; i++) {
        free(m->labels[i].name);
    }
    free(m->labels);
    for (size_t i = 0; i < m->sym_count; i++) {
        free(m->syms[i].name);
    }
    free(m->syms);
    for (size_t i = 0; i < m->text_reloc_count; i++) {
        free(m->text_relocs[i].symbol);
    }
    free(m->text_relocs);
    for (size_t i = 0; i < m->data_reloc_count; i++) {
        free(m->data_relocs[i].symbol);
    }
    free(m->data_relocs);
    free(m->fixups);
    free(m);
}

void x64_free(void *buf)
{
    free(buf);
}

/* ------------------------------------------------------------------ */
/* Growth helpers                                                     */
/* ------------------------------------------------------------------ */

static int grow_array(void **ptr, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) {
        return X64_OK;
    }
    size_t cap_new = *cap ? *cap : 8u;
    while (cap_new < need) {
        if (cap_new > SIZE_MAX / 2u) {
            return X64_ERR_OVERFLOW;
        }
        cap_new *= 2u;
    }
    if (elem != 0u && cap_new > SIZE_MAX / elem) {
        return X64_ERR_OVERFLOW;
    }
    void *p = realloc(*ptr, cap_new * elem);
    if (p == NULL) {
        return X64_ERR_NOMEM;
    }
    *ptr = p;
    *cap = cap_new;
    return X64_OK;
}

static int append_asm_insn(X64Module *m, size_t offset, const char *line)
{
    int rc = grow_array((void **)&m->insns, &m->insn_cap,
                        m->insn_count + 1u, sizeof(AsmInsn));
    if (rc != X64_OK) {
        return rc;
    }
    char *copy = xstrdup(line);
    if (copy == NULL) {
        return X64_ERR_NOMEM;
    }
    m->insns[m->insn_count].offset = offset;
    m->insns[m->insn_count].line = copy;
    m->insn_count++;
    return X64_OK;
}

static int append_bound_label(X64Module *m, size_t offset, int label)
{
    int rc = grow_array((void **)&m->bound, &m->bound_cap,
                        m->bound_count + 1u, sizeof(BoundLabel));
    if (rc != X64_OK) {
        return rc;
    }
    m->bound[m->bound_count].offset = offset;
    m->bound[m->bound_count].label = label;
    m->bound_count++;
    return X64_OK;
}

static int append_fixup(X64Module *m, size_t offset, int label,
                        int32_t addend)
{
    int rc = grow_array((void **)&m->fixups, &m->fixup_cap,
                        m->fixup_count + 1u, sizeof(Fixup));
    if (rc != X64_OK) {
        return rc;
    }
    m->fixups[m->fixup_count].offset = offset;
    m->fixups[m->fixup_count].label = label;
    m->fixups[m->fixup_count].addend = addend;
    m->fixup_count++;
    return rc;
}

static int append_reloc(X64Module *m, int is_text, size_t offset,
                        const char *symbol, uint32_t type, int64_t addend,
                        uint8_t width)
{
    Reloc **arr = is_text ? &m->text_relocs : &m->data_relocs;
    size_t *count = is_text ? &m->text_reloc_count : &m->data_reloc_count;
    size_t *cap = is_text ? &m->text_reloc_cap : &m->data_reloc_cap;
    if (symbol == NULL || symbol[0] == '\0') {
        return X64_ERR_INVALID;
    }
    int rc = grow_array((void **)arr, cap, *count + 1u, sizeof(Reloc));
    if (rc != X64_OK) {
        return rc;
    }
    char *copy = xstrdup(symbol);
    if (copy == NULL) {
        return X64_ERR_NOMEM;
    }
    (*arr)[*count].offset = offset;
    (*arr)[*count].symbol = copy;
    (*arr)[*count].type = type;
    (*arr)[*count].addend = addend;
    (*arr)[*count].width = width;
    (*count)++;
    return X64_OK;
}

/* ------------------------------------------------------------------ */
/* Symbols and labels                                                 */
/* ------------------------------------------------------------------ */

static int find_symbol(const X64Module *m, const char *name)
{
    for (size_t i = 0; i < m->sym_count; i++) {
        if (strcmp(m->syms[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int ensure_symbol_ref(X64Module *m, const char *name,
                             X64SymKind kind)
{
    if (name == NULL || name[0] == '\0') {
        return X64_ERR_INVALID;
    }
    int idx = find_symbol(m, name);
    if (idx >= 0) {
        if (!m->syms[idx].defined &&
            m->syms[idx].kind == X64_SYM_NOTYPE &&
            kind != X64_SYM_NOTYPE) {
            m->syms[idx].kind = kind;
        }
        return X64_OK;
    }
    int rc = grow_array((void **)&m->syms, &m->sym_cap,
                        m->sym_count + 1u, sizeof(Symbol));
    if (rc != X64_OK) {
        return rc;
    }
    char *copy = xstrdup(name);
    if (copy == NULL) {
        return X64_ERR_NOMEM;
    }
    Symbol *s = &m->syms[m->sym_count];
    memset(s, 0, sizeof *s);
    s->name = copy;
    s->defined = 0;
    s->sec = X64_SEC_TEXT;
    s->offset = 0;
    s->size = 0;
    s->kind = kind;
    s->binding = X64_BIND_GLOBAL;
    m->sym_count++;
    return X64_OK;
}

int x64_define_symbol(X64Module *m, const char *name, X64Section sec,
                      uint64_t offset, uint64_t size, X64SymKind kind,
                      X64SymBinding binding)
{
    if (m == NULL || name == NULL || name[0] == '\0') {
        return X64_ERR_INVALID;
    }
    if (sec != X64_SEC_TEXT && sec != X64_SEC_RODATA &&
        sec != X64_SEC_DATA && sec != X64_SEC_BSS) {
        return X64_ERR_INVALID;
    }
    if ((int)kind < (int)X64_SYM_NOTYPE || (int)kind > (int)X64_SYM_FUNC) {
        return X64_ERR_INVALID;
    }
    if ((int)binding < (int)X64_BIND_LOCAL ||
        (int)binding > (int)X64_BIND_WEAK) {
        return X64_ERR_INVALID;
    }
    int idx = find_symbol(m, name);
    if (idx >= 0 && m->syms[idx].defined) {
        return X64_ERR_DUPLICATE;
    }
    if (idx < 0) {
        int rc = grow_array((void **)&m->syms, &m->sym_cap,
                            m->sym_count + 1u, sizeof(Symbol));
        if (rc != X64_OK) {
            return rc;
        }
        char *copy = xstrdup(name);
        if (copy == NULL) {
            return X64_ERR_NOMEM;
        }
        idx = (int)m->sym_count;
        Symbol *s = &m->syms[idx];
        memset(s, 0, sizeof *s);
        s->name = copy;
        m->sym_count++;
    }
    Symbol *s = &m->syms[(size_t)idx];
    s->defined = 1;
    s->sec = sec;
    s->offset = offset;
    s->size = size;
    s->kind = kind;
    s->binding = binding;
    return X64_OK;
}

int x64_define_func(X64Module *m, const char *name, uint64_t offset,
                    uint64_t size, X64SymBinding binding)
{
    return x64_define_symbol(m, name, X64_SEC_TEXT, offset, size,
                             X64_SYM_FUNC, binding);
}

int x64_declare_extern(X64Module *m, const char *name, X64SymKind kind)
{
    if (m == NULL || name == NULL || name[0] == '\0') {
        return X64_ERR_INVALID;
    }
    if ((int)kind < (int)X64_SYM_NOTYPE || (int)kind > (int)X64_SYM_FUNC) {
        return X64_ERR_INVALID;
    }
    return ensure_symbol_ref(m, name, kind);
}

int x64_label_new(X64Module *m, const char *name)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    if (m->label_count >= (size_t)INT_MAX) {
        return X64_ERR_OVERFLOW;
    }
    int rc = grow_array((void **)&m->labels, &m->label_cap,
                        m->label_count + 1u, sizeof(LabelDef));
    if (rc != X64_OK) {
        return rc;
    }
    int id = (int)m->label_count;
    char *copy = NULL;
    if (name != NULL) {
        copy = xstrdup(name);
    } else {
        Str s;
        str_init(&s);
        str_addf(&s, ".L%d", id);
        if (s.err != X64_OK) {
            str_free(&s);
            return s.err;
        }
        copy = s.data;
        s.data = NULL;
        str_free(&s);
    }
    if (copy == NULL) {
        return X64_ERR_NOMEM;
    }
    m->labels[m->label_count].name = copy;
    m->labels[m->label_count].bound = 0;
    m->labels[m->label_count].offset = 0;
    m->label_count++;
    return id;
}

int x64_label_bind(X64Module *m, int label)
{
    if (m == NULL || label < 0 || (size_t)label >= m->label_count) {
        return X64_ERR_INVALID;
    }
    LabelDef *d = &m->labels[(size_t)label];
    if (d->bound) {
        return X64_ERR_INVALID;
    }
    int rc = append_bound_label(m, m->text.len, label);
    if (rc != X64_OK) {
        return rc;
    }
    d->bound = 1;
    d->offset = m->text.len;
    return X64_OK;
}

int x64_finalize(X64Module *m)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    for (size_t i = 0; i < m->fixup_count; i++) {
        int lab = m->fixups[i].label;
        if (lab < 0 || (size_t)lab >= m->label_count ||
            !m->labels[(size_t)lab].bound) {
            return X64_ERR_UNBOUND_LABEL;
        }
    }
    for (size_t i = 0; i < m->fixup_count; i++) {
        const Fixup *f = &m->fixups[i];
        const LabelDef *d = &m->labels[(size_t)f->label];
        if (f->offset > m->text.len || m->text.len - f->offset < 4u) {
            return X64_ERR_INVALID;
        }
        int64_t target = (int64_t)d->offset + (int64_t)f->addend;
        int64_t next = (int64_t)f->offset + 4;
        int64_t disp = target - next;
        if (disp < INT32_MIN || disp > INT32_MAX) {
            return X64_ERR_RANGE;
        }
        put_u32_le(m->text.data + f->offset, (uint32_t)(int32_t)disp);
    }
    return X64_OK;
}

size_t x64_text_offset(const X64Module *m)
{
    return m != NULL ? m->text.len : 0u;
}

const uint8_t *x64_section_data(const X64Module *m, X64Section sec,
                                size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (m == NULL) {
        return NULL;
    }
    switch (sec) {
    case X64_SEC_TEXT:
        if (out_len != NULL) {
            *out_len = m->text.len;
        }
        return m->text.data;
    case X64_SEC_RODATA:
        if (out_len != NULL) {
            *out_len = m->rodata.len;
        }
        return m->rodata.data;
    case X64_SEC_DATA:
        if (out_len != NULL) {
            *out_len = m->data.len;
        }
        return m->data.data;
    case X64_SEC_BSS:
        if (out_len != NULL) {
            *out_len = (size_t)m->bss_size;
        }
        return NULL;
    default:
        return NULL;
    }
}

size_t x64_bss_size(const X64Module *m)
{
    return m != NULL ? (size_t)m->bss_size : 0u;
}

/* ------------------------------------------------------------------ */
/* Memory constructors                                                */
/* ------------------------------------------------------------------ */

X64Mem x64_mem(X64Reg base, int32_t disp)
{
    X64Mem mem;
    mem.base = base;
    mem.index = X64_REG_NONE;
    mem.scale = 1u;
    mem.disp = disp;
    mem.symbol = NULL;
    mem.label = X64_LABEL_NONE;
    return mem;
}

X64Mem x64_mem_sib(X64Reg base, X64Reg index, uint8_t scale, int32_t disp)
{
    X64Mem mem;
    mem.base = base;
    mem.index = index;
    mem.scale = scale;
    mem.disp = disp;
    mem.symbol = NULL;
    mem.label = X64_LABEL_NONE;
    return mem;
}

X64Mem x64_mem_abs(int32_t addr)
{
    X64Mem mem;
    mem.base = X64_REG_NONE;
    mem.index = X64_REG_NONE;
    mem.scale = 1u;
    mem.disp = addr;
    mem.symbol = NULL;
    mem.label = X64_LABEL_NONE;
    return mem;
}

X64Mem x64_mem_rip_sym(const char *symbol, int32_t addend)
{
    X64Mem mem;
    mem.base = X64_REG_RIP;
    mem.index = X64_REG_NONE;
    mem.scale = 1u;
    mem.disp = addend;
    mem.symbol = symbol;
    mem.label = X64_LABEL_NONE;
    return mem;
}

X64Mem x64_mem_rip_label(int label, int32_t addend)
{
    X64Mem mem;
    mem.base = X64_REG_RIP;
    mem.index = X64_REG_NONE;
    mem.scale = 1u;
    mem.disp = addend;
    mem.symbol = NULL;
    mem.label = label;
    return mem;
}

/* ------------------------------------------------------------------ */
/* Data and bss                                                       */
/* ------------------------------------------------------------------ */

static Buf *section_buf(X64Module *m, X64Section sec)
{
    if (sec == X64_SEC_RODATA) {
        return &m->rodata;
    }
    if (sec == X64_SEC_DATA) {
        return &m->data;
    }
    return NULL;
}

static size_t *section_align(X64Module *m, X64Section sec)
{
    if (sec == X64_SEC_RODATA) {
        return &m->align_rodata;
    }
    return &m->align_data;
}

int64_t x64_add_data(X64Module *m, X64Section sec, const void *data,
                     size_t len, size_t align)
{
    if (m == NULL || (len > 0u && data == NULL)) {
        return X64_ERR_INVALID;
    }
    Buf *b = section_buf(m, sec);
    if (b == NULL) {
        return X64_ERR_INVALID;
    }
    size_t aligned = 0;
    int rc = align_up_size(b->len, align, &aligned);
    if (rc != X64_OK) {
        return rc;
    }
    size_t pad = aligned - b->len;
    if (pad > SIZE_MAX - len) {
        return X64_ERR_OVERFLOW;
    }
    if (b->len > (size_t)INT64_MAX - pad - len) {
        return X64_ERR_OVERFLOW;
    }
    rc = buf_pad(b, pad);
    if (rc != X64_OK) {
        return rc;
    }
    size_t off = b->len;
    rc = buf_put(b, data, len);
    if (rc != X64_OK) {
        return rc;
    }
    size_t a = align ? align : 1u;
    size_t *maxa = section_align(m, sec);
    if (a > *maxa) {
        *maxa = a;
    }
    return (int64_t)off;
}

int64_t x64_add_data_reloc(X64Module *m, const char *symbol,
                           int64_t addend, size_t width)
{
    if (m == NULL || symbol == NULL || symbol[0] == '\0') {
        return X64_ERR_INVALID;
    }
    if (width != 4u && width != 8u) {
        return X64_ERR_INVALID;
    }
    size_t aligned = 0;
    int rc = align_up_size(m->data.len, width, &aligned);
    if (rc != X64_OK) {
        return rc;
    }
    size_t pad = aligned - m->data.len;
    if (m->data.len > (size_t)INT64_MAX - pad - width) {
        return X64_ERR_OVERFLOW;
    }
    rc = buf_pad(&m->data, pad);
    if (rc != X64_OK) {
        return rc;
    }
    size_t off = m->data.len;
    uint8_t zeros[8] = {0};
    rc = buf_put(&m->data, zeros, width);
    if (rc != X64_OK) {
        return rc;
    }
    uint32_t type = width == 8u ? R_X86_64_64_ : R_X86_64_32_;
    rc = ensure_symbol_ref(m, symbol, X64_SYM_NOTYPE);
    if (rc != X64_OK) {
        return rc;
    }
    rc = append_reloc(m, 0, off, symbol, type, addend, (uint8_t)width);
    if (rc != X64_OK) {
        return rc;
    }
    if (width > m->align_data) {
        m->align_data = width;
    }
    return (int64_t)off;
}

int64_t x64_add_bss(X64Module *m, size_t len, size_t align)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    uint64_t aligned = 0;
    int rc = align_up_u64(m->bss_size, (uint64_t)(align ? align : 1u),
                          &aligned);
    if (rc != X64_OK) {
        return rc;
    }
    if (aligned > (uint64_t)INT64_MAX ||
        (uint64_t)len > (uint64_t)INT64_MAX - aligned) {
        return X64_ERR_OVERFLOW;
    }
    m->bss_size = aligned + (uint64_t)len;
    if (align > m->align_bss) {
        m->align_bss = align;
    }
    return (int64_t)aligned;
}

/* ------------------------------------------------------------------ */
/* Encoding helpers                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t bytes[8];
    uint8_t len;
    uint8_t rex_r;
    uint8_t rex_x;
    uint8_t rex_b;
    uint8_t force_rex;
    int8_t disp_off;
    int reloc_kind;
    const char *sym;
    int64_t rel_addend;
    int label_id;
    int32_t label_addend;
} ModRMPlan;

typedef struct {
    int is_reg;
    int reg;
    X64Mem mem;
} X64Rm;

static X64Rm rm_reg(int reg)
{
    X64Rm rm;
    rm.is_reg = 1;
    rm.reg = reg;
    memset(&rm.mem, 0, sizeof rm.mem);
    rm.mem.base = X64_REG_NONE;
    rm.mem.index = X64_REG_NONE;
    rm.mem.label = X64_LABEL_NONE;
    return rm;
}

static X64Rm rm_mem(X64Mem mem)
{
    X64Rm rm;
    rm.is_reg = 0;
    rm.reg = 0;
    rm.mem = mem;
    return rm;
}

static void plan_reset(ModRMPlan *p)
{
    memset(p, 0, sizeof *p);
    p->disp_off = -1;
    p->label_id = X64_LABEL_NONE;
    p->reloc_kind = REL_NONE;
}

typedef struct {
    uint8_t legacy[4];
    size_t legacy_len;
    int rex_w;
    int rex_r;
    int rex_x;
    int rex_b;
    int force_rex;
    uint8_t opcode[4];
    size_t opcode_len;
    int has_modrm;
    ModRMPlan plan;
    uint8_t imm[8];
    size_t imm_len;
} Insn;

static void insn_init(Insn *in)
{
    memset(in, 0, sizeof *in);
    plan_reset(&in->plan);
}

static void insn_set_gpr(Insn *in, int bits)
{
    if (bits == 16) {
        in->legacy[in->legacy_len++] = 0x66u;
    }
    if (bits == 64) {
        in->rex_w = 1;
    }
}

static void insn_op1(Insn *in, uint8_t op)
{
    in->opcode[0] = op;
    in->opcode_len = 1u;
}

static void insn_op2(Insn *in, uint8_t op0, uint8_t op1)
{
    in->opcode[0] = op0;
    in->opcode[1] = op1;
    in->opcode_len = 2u;
}

static void insn_imm_bytes(Insn *in, uint64_t v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        in->imm[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    }
    in->imm_len = n;
}

static int mem_base_valid(int base)
{
    return (base >= 0 && base <= 15) ||
           base == (int)X64_REG_NONE || base == (int)X64_REG_RIP;
}

static int plan_modrm(X64Module *m, ModRMPlan *p, int reg_field,
                      const X64Rm *rm, int reg_byte_gpr, int rm_byte_gpr)
{
    plan_reset(p);
    if (reg_field < 0 || reg_field > 15) {
        return X64_ERR_INVALID;
    }
    p->rex_r = (uint8_t)(reg_field >= 8);
    if (reg_byte_gpr && (reg_field & 7) >= 4) {
        p->force_rex = 1u;
    }
    if (rm->is_reg) {
        if (rm->reg < 0 || rm->reg > 15) {
            return X64_ERR_INVALID;
        }
        p->bytes[0] = (uint8_t)(0xC0 | ((reg_field & 7) << 3) |
                                (rm->reg & 7));
        p->len = 1u;
        p->rex_b = (uint8_t)(rm->reg >= 8);
        if (rm_byte_gpr && (rm->reg & 7) >= 4) {
            p->force_rex = 1u;
        }
        return X64_OK;
    }

    const X64Mem *mem = &rm->mem;
    if (!mem_base_valid((int)mem->base)) {
        return X64_ERR_INVALID;
    }
    if (mem->base == X64_REG_RIP) {
        if (mem->index != X64_REG_NONE) {
            return X64_ERR_INVALID;
        }
        int have_sym = mem->symbol != NULL && mem->symbol[0] != '\0';
        int have_lab = mem->label >= 0;
        if (have_sym == have_lab) {
            return X64_ERR_INVALID;
        }
        if (have_lab && (m == NULL || (size_t)mem->label >= m->label_count)) {
            return X64_ERR_INVALID;
        }
        p->bytes[0] = (uint8_t)(((reg_field & 7) << 3) | 5);
        p->bytes[1] = 0u;
        p->bytes[2] = 0u;
        p->bytes[3] = 0u;
        p->bytes[4] = 0u;
        p->len = 5u;
        p->disp_off = 1;
        if (have_sym) {
            p->reloc_kind = REL_SYM_PC32;
            p->sym = mem->symbol;
            p->rel_addend = (int64_t)mem->disp - 4;
        } else {
            p->reloc_kind = REL_LABEL_RIP;
            p->label_id = mem->label;
            p->label_addend = mem->disp;
        }
        return X64_OK;
    }

    if (mem->symbol != NULL || mem->label != X64_LABEL_NONE) {
        return X64_ERR_INVALID;
    }
    if (mem->index != X64_REG_NONE) {
        if ((int)mem->index < 0 || (int)mem->index > 15 ||
            mem->index == X64_RSP) {
            return X64_ERR_INVALID;
        }
    }
    int base_present = mem->base != X64_REG_NONE;
    int index_present = mem->index != X64_REG_NONE;
    uint8_t scale = mem->scale;
    if (scale == 0u) {
        scale = 1u;
    }
    if (scale != 1u && scale != 2u && scale != 4u && scale != 8u) {
        return X64_ERR_INVALID;
    }
    int32_t disp = mem->disp;
    int fits8 = disp >= -128 && disp <= 127;
    int mod = 0;
    int sib = -1;
    int base_low = 5;
    if (base_present) {
        base_low = (int)mem->base & 7;
        p->rex_b = (uint8_t)(((int)mem->base >> 3) & 1);
    }
    if (index_present) {
        int idx_low = (int)mem->index & 7;
        p->rex_x = (uint8_t)(((int)mem->index >> 3) & 1);
        uint8_t sb = scale == 1u ? 0u : (scale == 2u ? 1u :
                      (scale == 4u ? 2u : 3u));
        if (!base_present) {
            mod = 0;
        } else if (disp == 0 && base_low != 5) {
            mod = 0;
        } else if (fits8) {
            mod = 1;
        } else {
            mod = 2;
        }
        sib = ((int)sb << 6) | (idx_low << 3) |
              (base_present ? base_low : 5);
    } else if (base_present) {
        if (disp == 0 && base_low != 5) {
            mod = 0;
        } else if (fits8) {
            mod = 1;
        } else {
            mod = 2;
        }
        if (base_low == 4) {
            sib = (4 << 3) | 4;
        }
    } else {
        mod = 0;
        sib = (4 << 3) | 5;
    }

    int rm_field;
    if (!base_present && !index_present) {
        rm_field = 4;
    } else if (index_present || sib >= 0) {
        rm_field = 4;
    } else {
        rm_field = base_low;
    }
    p->bytes[0] = (uint8_t)((mod << 6) | ((reg_field & 7) << 3) | rm_field);
    p->len = 1u;
    if (sib >= 0) {
        p->bytes[p->len++] = (uint8_t)sib;
    }
    int has_disp32 = 0;
    if (mod == 0) {
        if (!base_present) {
            has_disp32 = 1;
        }
    } else if (mod == 1) {
        p->bytes[p->len++] = (uint8_t)(disp & 0xff);
    } else {
        has_disp32 = 1;
    }
    if (has_disp32) {
        uint32_t u = (uint32_t)disp;
        p->bytes[p->len++] = (uint8_t)(u & 0xffu);
        p->bytes[p->len++] = (uint8_t)((u >> 8) & 0xffu);
        p->bytes[p->len++] = (uint8_t)((u >> 16) & 0xffu);
        p->bytes[p->len++] = (uint8_t)((u >> 24) & 0xffu);
    }
    return X64_OK;
}

static int text_emit_logged(X64Module *m, const uint8_t *bytes, size_t len,
                            const char *line)
{
    size_t start = m->text.len;
    int rc = buf_put(&m->text, bytes, len);
    if (rc != X64_OK) {
        return rc;
    }
    rc = append_asm_insn(m, start, line);
    if (rc != X64_OK) {
        return rc;
    }
    return X64_OK;
}

static int emit_insn(X64Module *m, const Insn *in, const char *line)
{
    uint8_t bytes[64];
    size_t n = 0;
    int has_rex = in->rex_w || in->rex_r || in->rex_x || in->rex_b ||
                  in->force_rex;
    int rex_r = in->rex_r;
    int rex_x = in->rex_x;
    int rex_b = in->rex_b;
    if (in->has_modrm) {
        rex_r = rex_r || in->plan.rex_r;
        rex_x = rex_x || in->plan.rex_x;
        rex_b = rex_b || in->plan.rex_b;
        if (in->plan.force_rex) {
            has_rex = 1;
        }
    }
    if (in->rex_w || rex_r || rex_x || rex_b) {
        has_rex = 1;
    }
    size_t total = in->legacy_len + (has_rex ? 1u : 0u) + in->opcode_len +
                   (in->has_modrm ? (size_t)in->plan.len : 0u) +
                   in->imm_len;
    if (total > sizeof bytes) {
        return X64_ERR_OVERFLOW;
    }
    for (size_t i = 0; i < in->legacy_len; i++) {
        bytes[n++] = in->legacy[i];
    }
    if (has_rex) {
        uint8_t rex = 0x40u;
        if (in->rex_w) {
            rex |= 0x08u;
        }
        if (rex_r) {
            rex |= 0x04u;
        }
        if (rex_x) {
            rex |= 0x02u;
        }
        if (rex_b) {
            rex |= 0x01u;
        }
        bytes[n++] = rex;
    }
    for (size_t i = 0; i < in->opcode_len; i++) {
        bytes[n++] = in->opcode[i];
    }
    size_t plan_start = n;
    if (in->has_modrm) {
        for (size_t i = 0; i < in->plan.len; i++) {
            bytes[n++] = in->plan.bytes[i];
        }
    }
    for (size_t i = 0; i < in->imm_len; i++) {
        bytes[n++] = in->imm[i];
    }
    size_t start = m->text.len;
    int rc = text_emit_logged(m, bytes, n, line);
    if (rc != X64_OK) {
        return rc;
    }
    if (in->has_modrm && in->plan.reloc_kind != REL_NONE) {
        if (in->plan.disp_off < 0 ||
            plan_start + (size_t)in->plan.disp_off + 4u > n) {
            return X64_ERR_INVALID;
        }
        size_t field = start + plan_start + (size_t)in->plan.disp_off;
        if (in->plan.reloc_kind == REL_SYM_PC32) {
            rc = ensure_symbol_ref(m, in->plan.sym, X64_SYM_NOTYPE);
            if (rc != X64_OK) {
                return rc;
            }
            rc = append_reloc(m, 1, field, in->plan.sym, R_X86_64_PC32_,
                              in->plan.rel_addend, 4u);
            if (rc != X64_OK) {
                return rc;
            }
        } else {
            rc = append_fixup(m, field, in->plan.label_id,
                              in->plan.label_addend);
            if (rc != X64_OK) {
                return rc;
            }
        }
    }
    return X64_OK;
}

/* ------------------------------------------------------------------ */
/* Textual operand formatting                                         */
/* ------------------------------------------------------------------ */

static const char *const k_gpr64[16] = {
    "%rax", "%rcx", "%rdx", "%rbx", "%rsp", "%rbp", "%rsi", "%rdi",
    "%r8", "%r9", "%r10", "%r11", "%r12", "%r13", "%r14", "%r15"
};
static const char *const k_gpr32[16] = {
    "%eax", "%ecx", "%edx", "%ebx", "%esp", "%ebp", "%esi", "%edi",
    "%r8d", "%r9d", "%r10d", "%r11d", "%r12d", "%r13d", "%r14d", "%r15d"
};
static const char *const k_gpr16[16] = {
    "%ax", "%cx", "%dx", "%bx", "%sp", "%bp", "%si", "%di",
    "%r8w", "%r9w", "%r10w", "%r11w", "%r12w", "%r13w", "%r14w", "%r15w"
};
static const char *const k_gpr8[16] = {
    "%al", "%cl", "%dl", "%bl", "%spl", "%bpl", "%sil", "%dil",
    "%r8b", "%r9b", "%r10b", "%r11b", "%r12b", "%r13b", "%r14b", "%r15b"
};
static const char *const k_xmm[16] = {
    "%xmm0", "%xmm1", "%xmm2", "%xmm3", "%xmm4", "%xmm5", "%xmm6",
    "%xmm7", "%xmm8", "%xmm9", "%xmm10", "%xmm11", "%xmm12", "%xmm13",
    "%xmm14", "%xmm15"
};
static const char *const k_cc[16] = {
    "o", "no", "b", "ae", "e", "ne", "be", "a",
    "s", "ns", "p", "np", "l", "ge", "le", "g"
};

static const char *gpr_name(int reg, int bits)
{
    if (reg < 0 || reg > 15) {
        return "%?";
    }
    switch (bits) {
    case 8:
        return k_gpr8[reg];
    case 16:
        return k_gpr16[reg];
    case 32:
        return k_gpr32[reg];
    default:
        return k_gpr64[reg];
    }
}

static const char *xmm_name(int reg)
{
    return (reg >= 0 && reg <= 15) ? k_xmm[reg] : "%xmm?";
}

static const char *suffix_for_bits(int bits)
{
    switch (bits) {
    case 8:
        return "b";
    case 16:
        return "w";
    case 32:
        return "l";
    case 64:
        return "q";
    default:
        return "?";
    }
}

static int gpr_bits_valid(int bits)
{
    return bits == 8 || bits == 16 || bits == 32 || bits == 64;
}

static void fmt_imm(Str *s, int64_t imm)
{
    if (imm < 0) {
        uint64_t mag = (uint64_t)(-(imm + 1)) + 1u;
        str_addf(s, "$-%" PRIu64, mag);
    } else {
        str_addf(s, "$%" PRId64, imm);
    }
}

static void fmt_mem(X64Module *m, Str *s, const X64Mem *mem)
{
    if (mem->base == X64_REG_RIP) {
        if (mem->symbol != NULL && mem->symbol[0] != '\0') {
            str_append(s, mem->symbol);
        } else if (mem->label >= 0 && m != NULL &&
                   (size_t)mem->label < m->label_count) {
            str_append(s, m->labels[(size_t)mem->label].name);
        } else {
            str_append(s, ".L?");
        }
        if (mem->disp > 0) {
            str_addf(s, "+%d", (int)mem->disp);
        } else if (mem->disp < 0) {
            str_addf(s, "%d", (int)mem->disp);
        }
        str_append(s, "(%rip)");
        return;
    }
    int base_present = mem->base != X64_REG_NONE;
    int index_present = mem->index != X64_REG_NONE;
    if (!base_present && !index_present) {
        str_addf(s, "%d", (int)mem->disp);
        return;
    }
    if (mem->disp != 0) {
        str_addf(s, "%d", (int)mem->disp);
    }
    str_append(s, "(");
    if (base_present) {
        str_append(s, gpr_name((int)mem->base, 64));
    }
    if (index_present) {
        str_append(s, ",");
        str_append(s, gpr_name((int)mem->index, 64));
        uint8_t scale = mem->scale >= 1u ? mem->scale : 1u;
        str_addf(s, ",%u", (unsigned)scale);
    }
    str_append(s, ")");
}

static void fmt_gpr(Str *s, int reg, int bits)
{
    str_append(s, gpr_name(reg, bits));
}

/* ------------------------------------------------------------------ */
/* Immediate validation                                               */
/* ------------------------------------------------------------------ */

static int imm_valid_for_bits(int bits, int64_t imm)
{
    switch (bits) {
    case 8:
        return imm >= -128 && imm <= 255;
    case 16:
        return imm >= -32768 && imm <= 65535;
    case 32:
        return imm >= (int64_t)INT32_MIN &&
               imm <= (int64_t)UINT32_MAX;
    case 64:
        return 1;
    default:
        return 0;
    }
}

static int imm_fits_s32(int64_t imm)
{
    return imm >= (int64_t)INT32_MIN && imm <= (int64_t)INT32_MAX;
}

static uint64_t imm_low_bits(int bits, int64_t imm)
{
    uint64_t u = (uint64_t)imm;
    if (bits == 64) {
        return u;
    }
    uint64_t mask = (1ULL << (unsigned)bits) - 1ULL;
    return u & mask;
}


/* ------------------------------------------------------------------ */
/* mov / lea                                                          */
/* ------------------------------------------------------------------ */

int x64_mov_rr(X64Module *m, int bits, X64Reg dst, X64Reg src)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15 || (int)src < 0 || (int)src > 15) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(bits == 8 ? 0x88 : 0x89));
    in.has_modrm = 1;
    X64Rm rm = rm_reg((int)dst);
    int rc = plan_modrm(m, &in.plan, (int)src, &rm,
                        bits == 8, bits == 8);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    mov%s %s, %s", suffix_for_bits(bits),
             gpr_name((int)src, bits), gpr_name((int)dst, bits));
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_mov_ri(X64Module *m, int bits, X64Reg dst, int64_t imm)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    if (!imm_valid_for_bits(bits, imm)) {
        return X64_ERR_RANGE;
    }
    Insn in;
    insn_init(&in);
    if (bits == 16) {
        in.legacy[in.legacy_len++] = 0x66u;
    }
    if (bits == 64) {
        in.rex_w = 1;
    }
    int r = (int)dst;
    if (r >= 8) {
        in.rex_b = 1;
    }
    if (bits == 8 && (r & 7) >= 4) {
        in.force_rex = 1;
    }
    uint8_t base = bits == 8 ? 0xB0u : 0xB8u;
    insn_op1(&in, (uint8_t)(base + (uint8_t)(r & 7)));
    size_t n = bits == 8 ? 1u : (bits == 16 ? 2u : (bits == 32 ? 4u : 8u));
    insn_imm_bytes(&in, imm_low_bits(bits, imm), n);
    Str line;
    str_init(&line);
    if (bits == 64) {
        str_append(&line, "    movabsq ");
    } else {
        str_addf(&line, "    mov%s ", suffix_for_bits(bits));
    }
    fmt_imm(&line, imm);
    str_addf(&line, ", %s", gpr_name(r, bits));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    int rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_mov_rm(X64Module *m, int bits, X64Reg dst, X64Mem src)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(bits == 8 ? 0x8Au : 0x8Bu));
    in.has_modrm = 1;
    X64Rm rm = rm_mem(src);
    int rc = plan_modrm(m, &in.plan, (int)dst, &rm, bits == 8, 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    mov%s ", suffix_for_bits(bits));
    fmt_mem(m, &line, &src);
    str_addf(&line, ", %s", gpr_name((int)dst, bits));
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_mov_mr(X64Module *m, int bits, X64Mem dst, X64Reg src)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if ((int)src < 0 || (int)src > 15) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(bits == 8 ? 0x88 : 0x89));
    in.has_modrm = 1;
    X64Rm rm = rm_mem(dst);
    int rc = plan_modrm(m, &in.plan, (int)src, &rm, bits == 8, 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    mov%s %s, ", suffix_for_bits(bits),
             gpr_name((int)src, bits));
    fmt_mem(m, &line, &dst);
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_mov_mi(X64Module *m, int bits, X64Mem dst, int64_t imm)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if (bits == 64) {
        if (!imm_fits_s32(imm)) {
            return X64_ERR_RANGE;
        }
    } else if (!imm_valid_for_bits(bits, imm)) {
        return X64_ERR_RANGE;
    }
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(bits == 8 ? 0xC6 : 0xC7));
    in.has_modrm = 1;
    X64Rm rm = rm_mem(dst);
    int rc = plan_modrm(m, &in.plan, 0, &rm, 0, 0);
    if (rc != X64_OK) {
        return rc;
    }
    size_t n = bits == 8 ? 1u : (bits == 16 ? 2u : 4u);
    insn_imm_bytes(&in, imm_low_bits(bits, imm), n);
    Str line;
    str_init(&line);
    str_addf(&line, "    mov%s ", suffix_for_bits(bits));
    fmt_imm(&line, imm);
    str_append(&line, ", ");
    fmt_mem(m, &line, &dst);
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_lea(X64Module *m, int bits, X64Reg dst, X64Mem src)
{
    if (m == NULL || (bits != 32 && bits != 64)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    if (bits == 64) {
        in.rex_w = 1;
    }
    insn_op1(&in, 0x8Du);
    in.has_modrm = 1;
    X64Rm rm = rm_mem(src);
    int rc = plan_modrm(m, &in.plan, (int)dst, &rm, 0, 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    lea%s ", suffix_for_bits(bits));
    fmt_mem(m, &line, &src);
    str_addf(&line, ", %s", gpr_name((int)dst, bits));
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

/* ------------------------------------------------------------------ */
/* ALU: add/sub/xor/and/or/cmp/test                                   */
/* ------------------------------------------------------------------ */

typedef enum {
    ALU_ADD = 0, ALU_SUB, ALU_XOR, ALU_AND, ALU_OR, ALU_CMP, ALU_TEST
} AluOp;

typedef struct {
    uint8_t op_rm_reg;
    uint8_t op_reg_rm;
    uint8_t group;
    int is_test;
    const char *name;
} AluInfo;

static const AluInfo k_alu[] = {
    { 0x01u, 0x03u, 0u, 0, "add" },
    { 0x29u, 0x2Bu, 5u, 0, "sub" },
    { 0x31u, 0x33u, 6u, 0, "xor" },
    { 0x21u, 0x23u, 4u, 0, "and" },
    { 0x09u, 0x0Bu, 1u, 0, "or"  },
    { 0x39u, 0x3Bu, 7u, 0, "cmp" },
    { 0x85u, 0x85u, 0u, 1, "test" }
};

static int alu_rr(X64Module *m, AluOp op, int bits, X64Reg dst, X64Reg src)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15 || (int)src < 0 || (int)src > 15) {
        return X64_ERR_INVALID;
    }
    const AluInfo *ai = &k_alu[(int)op];
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(ai->op_rm_reg - (bits == 8 ? 1u : 0u)));
    in.has_modrm = 1;
    X64Rm rm = rm_reg((int)dst);
    int rc = plan_modrm(m, &in.plan, (int)src, &rm, bits == 8, bits == 8);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    %s%s %s, %s", ai->name, suffix_for_bits(bits),
             gpr_name((int)src, bits), gpr_name((int)dst, bits));
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

static int alu_rm(X64Module *m, AluOp op, int bits, X64Reg dst, X64Mem src)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    const AluInfo *ai = &k_alu[(int)op];
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(ai->op_reg_rm - (bits == 8 ? 1u : 0u)));
    in.has_modrm = 1;
    X64Rm rm = rm_mem(src);
    int rc = plan_modrm(m, &in.plan, (int)dst, &rm, bits == 8, 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    %s%s ", ai->name, suffix_for_bits(bits));
    fmt_mem(m, &line, &src);
    str_addf(&line, ", %s", gpr_name((int)dst, bits));
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

static int alu_mr(X64Module *m, AluOp op, int bits, X64Mem dst, X64Reg src)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if ((int)src < 0 || (int)src > 15) {
        return X64_ERR_INVALID;
    }
    const AluInfo *ai = &k_alu[(int)op];
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(ai->op_rm_reg - (bits == 8 ? 1u : 0u)));
    in.has_modrm = 1;
    X64Rm rm = rm_mem(dst);
    int rc = plan_modrm(m, &in.plan, (int)src, &rm, bits == 8, 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    %s%s %s, ", ai->name, suffix_for_bits(bits),
             gpr_name((int)src, bits));
    fmt_mem(m, &line, &dst);
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

static int alu_imm(X64Module *m, AluOp op, int bits, int is_mem,
                   X64Reg dst_reg, X64Mem dst_mem, int64_t imm)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if (!is_mem && ((int)dst_reg < 0 || (int)dst_reg > 15)) {
        return X64_ERR_INVALID;
    }
    const AluInfo *ai = &k_alu[(int)op];
    if (bits == 64) {
        if (!imm_fits_s32(imm)) {
            return X64_ERR_RANGE;
        }
    } else if (!imm_valid_for_bits(bits, imm)) {
        return X64_ERR_RANGE;
    }
    uint8_t opcode;
    size_t imm_len;
    uint64_t imm_val;
    if (ai->is_test) {
        opcode = (uint8_t)(bits == 8 ? 0xF6 : 0xF7);
        imm_len = bits == 8 ? 1u : (bits == 16 ? 2u : 4u);
        imm_val = imm_low_bits(bits, imm);
    } else if (bits != 8 && imm >= -128 && imm <= 127) {
        opcode = 0x83u;
        imm_len = 1u;
        imm_val = (uint64_t)(uint8_t)((uint64_t)imm & 0xffu);
    } else if (bits == 8) {
        opcode = 0x80u;
        imm_len = 1u;
        imm_val = imm_low_bits(8, imm);
    } else if (bits == 16) {
        opcode = 0x81u;
        imm_len = 2u;
        imm_val = imm_low_bits(16, imm);
    } else {
        opcode = 0x81u;
        imm_len = 4u;
        imm_val = imm_low_bits(32, imm);
    }
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, opcode);
    in.has_modrm = 1;
    X64Rm rm;
    if (is_mem) {
        rm = rm_mem(dst_mem);
    } else {
        rm = rm_reg((int)dst_reg);
    }
    int rc = plan_modrm(m, &in.plan, 0, &rm, 0,
                        (!is_mem && bits == 8) ? 1 : 0);
    if (rc != X64_OK) {
        return rc;
    }
    /* group digit lives in reg field, overwrite plan byte's reg bits */
    in.plan.bytes[0] = (uint8_t)((in.plan.bytes[0] & 0xC7u) |
                                 (uint8_t)((ai->group & 7u) << 3));
    insn_imm_bytes(&in, imm_val, imm_len);
    Str line;
    str_init(&line);
    str_addf(&line, "    %s%s ", ai->name, suffix_for_bits(bits));
    fmt_imm(&line, imm);
    str_append(&line, ", ");
    if (is_mem) {
        fmt_mem(m, &line, &dst_mem);
    } else {
        fmt_gpr(&line, (int)dst_reg, bits);
    }
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_add_rr(X64Module *m, int bits, X64Reg dst, X64Reg src)
{ return alu_rr(m, ALU_ADD, bits, dst, src); }
int x64_add_ri(X64Module *m, int bits, X64Reg dst, int64_t imm)
{ return alu_imm(m, ALU_ADD, bits, 0, dst, x64_mem(X64_REG_NONE, 0), imm); }
int x64_add_rm(X64Module *m, int bits, X64Reg dst, X64Mem src)
{ return alu_rm(m, ALU_ADD, bits, dst, src); }
int x64_add_mr(X64Module *m, int bits, X64Mem dst, X64Reg src)
{ return alu_mr(m, ALU_ADD, bits, dst, src); }

int x64_sub_rr(X64Module *m, int bits, X64Reg dst, X64Reg src)
{ return alu_rr(m, ALU_SUB, bits, dst, src); }
int x64_sub_ri(X64Module *m, int bits, X64Reg dst, int64_t imm)
{ return alu_imm(m, ALU_SUB, bits, 0, dst, x64_mem(X64_REG_NONE, 0), imm); }
int x64_sub_rm(X64Module *m, int bits, X64Reg dst, X64Mem src)
{ return alu_rm(m, ALU_SUB, bits, dst, src); }
int x64_sub_mr(X64Module *m, int bits, X64Mem dst, X64Reg src)
{ return alu_mr(m, ALU_SUB, bits, dst, src); }

int x64_xor_rr(X64Module *m, int bits, X64Reg dst, X64Reg src)
{ return alu_rr(m, ALU_XOR, bits, dst, src); }
int x64_xor_ri(X64Module *m, int bits, X64Reg dst, int64_t imm)
{ return alu_imm(m, ALU_XOR, bits, 0, dst, x64_mem(X64_REG_NONE, 0), imm); }
int x64_xor_rm(X64Module *m, int bits, X64Reg dst, X64Mem src)
{ return alu_rm(m, ALU_XOR, bits, dst, src); }
int x64_xor_mr(X64Module *m, int bits, X64Mem dst, X64Reg src)
{ return alu_mr(m, ALU_XOR, bits, dst, src); }

int x64_and_rr(X64Module *m, int bits, X64Reg dst, X64Reg src)
{ return alu_rr(m, ALU_AND, bits, dst, src); }
int x64_and_ri(X64Module *m, int bits, X64Reg dst, int64_t imm)
{ return alu_imm(m, ALU_AND, bits, 0, dst, x64_mem(X64_REG_NONE, 0), imm); }
int x64_and_rm(X64Module *m, int bits, X64Reg dst, X64Mem src)
{ return alu_rm(m, ALU_AND, bits, dst, src); }
int x64_and_mr(X64Module *m, int bits, X64Mem dst, X64Reg src)
{ return alu_mr(m, ALU_AND, bits, dst, src); }

int x64_or_rr(X64Module *m, int bits, X64Reg dst, X64Reg src)
{ return alu_rr(m, ALU_OR, bits, dst, src); }
int x64_or_ri(X64Module *m, int bits, X64Reg dst, int64_t imm)
{ return alu_imm(m, ALU_OR, bits, 0, dst, x64_mem(X64_REG_NONE, 0), imm); }
int x64_or_rm(X64Module *m, int bits, X64Reg dst, X64Mem src)
{ return alu_rm(m, ALU_OR, bits, dst, src); }
int x64_or_mr(X64Module *m, int bits, X64Mem dst, X64Reg src)
{ return alu_mr(m, ALU_OR, bits, dst, src); }

int x64_cmp_rr(X64Module *m, int bits, X64Reg lhs, X64Reg rhs)
{ return alu_rr(m, ALU_CMP, bits, lhs, rhs); }
int x64_cmp_ri(X64Module *m, int bits, X64Reg lhs, int64_t imm)
{ return alu_imm(m, ALU_CMP, bits, 0, lhs, x64_mem(X64_REG_NONE, 0), imm); }
int x64_cmp_rm(X64Module *m, int bits, X64Reg lhs, X64Mem rhs)
{ return alu_rm(m, ALU_CMP, bits, lhs, rhs); }
int x64_cmp_mr(X64Module *m, int bits, X64Mem lhs, X64Reg rhs)
{ return alu_mr(m, ALU_CMP, bits, lhs, rhs); }

int x64_test_rr(X64Module *m, int bits, X64Reg lhs, X64Reg rhs)
{ return alu_rr(m, ALU_TEST, bits, lhs, rhs); }
int x64_test_ri(X64Module *m, int bits, X64Reg lhs, int64_t imm)
{ return alu_imm(m, ALU_TEST, bits, 0, lhs, x64_mem(X64_REG_NONE, 0), imm); }
int x64_test_rm(X64Module *m, int bits, X64Reg lhs, X64Mem rhs)
{ return alu_rm(m, ALU_TEST, bits, lhs, rhs); }
int x64_test_mr(X64Module *m, int bits, X64Mem lhs, X64Reg rhs)
{ return alu_mr(m, ALU_TEST, bits, lhs, rhs); }
int x64_test_mi(X64Module *m, int bits, X64Mem lhs, int64_t imm)
{ return alu_imm(m, ALU_TEST, bits, 1, X64_RAX, lhs, imm); }

/* ------------------------------------------------------------------ */
/* imul / idiv / unary groups                                         */
/* ------------------------------------------------------------------ */

static int imul_rr_common(X64Module *m, int bits, X64Reg dst, int is_mem,
                          X64Reg src_reg, X64Mem src_mem)
{
    if (m == NULL || (bits != 16 && bits != 32 && bits != 64)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    if (!is_mem && ((int)src_reg < 0 || (int)src_reg > 15)) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op2(&in, 0x0Fu, 0xAFu);
    in.has_modrm = 1;
    X64Rm rm = is_mem ? rm_mem(src_mem) : rm_reg((int)src_reg);
    int rc = plan_modrm(m, &in.plan, (int)dst, &rm, 0, 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    imul%s ", suffix_for_bits(bits));
    if (is_mem) {
        fmt_mem(m, &line, &src_mem);
    } else {
        fmt_gpr(&line, (int)src_reg, bits);
    }
    str_addf(&line, ", %s", gpr_name((int)dst, bits));
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_imul_rr(X64Module *m, int bits, X64Reg dst, X64Reg src)
{
    return imul_rr_common(m, bits, dst, 0, src, x64_mem(X64_REG_NONE, 0));
}

int x64_imul_rm(X64Module *m, int bits, X64Reg dst, X64Mem src)
{
    return imul_rr_common(m, bits, dst, 1, X64_RAX, src);
}

static int imul_imm_common(X64Module *m, int bits, X64Reg dst, int is_mem,
                           X64Reg src_reg, X64Mem src_mem, int32_t imm)
{
    if (m == NULL || (bits != 16 && bits != 32 && bits != 64)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    if (!is_mem && ((int)src_reg < 0 || (int)src_reg > 15)) {
        return X64_ERR_INVALID;
    }
    if (bits == 16 && (imm < (int32_t)INT16_MIN ||
                       imm > (int32_t)INT16_MAX)) {
        return X64_ERR_RANGE;
    }
    int use8 = (imm >= -128 && imm <= 127);
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(use8 ? 0x6Bu : 0x69u));
    in.has_modrm = 1;
    X64Rm rm = is_mem ? rm_mem(src_mem) : rm_reg((int)src_reg);
    int rc = plan_modrm(m, &in.plan, (int)dst, &rm, 0, 0);
    if (rc != X64_OK) {
        return rc;
    }
    if (use8) {
        insn_imm_bytes(&in, (uint64_t)(uint8_t)((uint64_t)(int64_t)imm & 0xffu),
                       1u);
    } else {
        size_t n = bits == 16 ? 2u : 4u;
        insn_imm_bytes(&in, (uint64_t)(uint32_t)imm, n);
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    imul%s ", suffix_for_bits(bits));
    fmt_imm(&line, (int64_t)imm);
    str_append(&line, ", ");
    if (is_mem) {
        fmt_mem(m, &line, &src_mem);
    } else {
        fmt_gpr(&line, (int)src_reg, bits);
    }
    str_addf(&line, ", %s", gpr_name((int)dst, bits));
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_imul_rri(X64Module *m, int bits, X64Reg dst, X64Reg src, int32_t imm)
{
    return imul_imm_common(m, bits, dst, 0, src, x64_mem(X64_REG_NONE, 0),
                           imm);
}

int x64_imul_rmi(X64Module *m, int bits, X64Reg dst, X64Mem src, int32_t imm)
{
    return imul_imm_common(m, bits, dst, 1, X64_RAX, src, imm);
}

static int unary_group(X64Module *m, int bits, uint8_t digit,
                       const char *name, int is_mem, X64Reg reg, X64Mem mem)
{
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if (!is_mem && ((int)reg < 0 || (int)reg > 15)) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    insn_op1(&in, (uint8_t)(bits == 8 ? 0xF6 : 0xF7));
    in.has_modrm = 1;
    X64Rm rm = is_mem ? rm_mem(mem) : rm_reg((int)reg);
    int rc = plan_modrm(m, &in.plan, (int)digit, &rm, 0,
                        (!is_mem && bits == 8) ? 1 : 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    %s%s ", name, suffix_for_bits(bits));
    if (is_mem) {
        fmt_mem(m, &line, &mem);
    } else {
        fmt_gpr(&line, (int)reg, bits);
    }
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_imul_r(X64Module *m, int bits, X64Reg src)
{
    return unary_group(m, bits, 5u, "imul", 0, src,
                       x64_mem(X64_REG_NONE, 0));
}
int x64_imul_m(X64Module *m, int bits, X64Mem src)
{
    return unary_group(m, bits, 5u, "imul", 1, X64_RAX, src);
}
int x64_idiv_r(X64Module *m, int bits, X64Reg src)
{
    return unary_group(m, bits, 7u, "idiv", 0, src,
                       x64_mem(X64_REG_NONE, 0));
}
int x64_idiv_m(X64Module *m, int bits, X64Mem src)
{
    return unary_group(m, bits, 7u, "idiv", 1, X64_RAX, src);
}
int x64_cqo(X64Module *m)
{
    static const uint8_t b[2] = { 0x48u, 0x99u };
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    return text_emit_logged(m, b, sizeof b, "    cqo");
}

int x64_cdq(X64Module *m)
{
    static const uint8_t b[1] = { 0x99u };
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    return text_emit_logged(m, b, sizeof b, "    cdq");
}

int x64_neg_r(X64Module *m, int bits, X64Reg dst)
{
    return unary_group(m, bits, 3u, "neg", 0, dst,
                       x64_mem(X64_REG_NONE, 0));
}
int x64_neg_m(X64Module *m, int bits, X64Mem dst)
{
    return unary_group(m, bits, 3u, "neg", 1, X64_RAX, dst);
}
int x64_not_r(X64Module *m, int bits, X64Reg dst)
{
    return unary_group(m, bits, 2u, "not", 0, dst,
                       x64_mem(X64_REG_NONE, 0));
}
int x64_not_m(X64Module *m, int bits, X64Mem dst)
{
    return unary_group(m, bits, 2u, "not", 1, X64_RAX, dst);
}

/* ------------------------------------------------------------------ */
/* setcc                                                              */
/* ------------------------------------------------------------------ */

static int setcc_common(X64Module *m, X64CC cc, int is_mem, X64Reg reg,
                        X64Mem mem)
{
    if (m == NULL || (int)cc < 0 || (int)cc > 15) {
        return X64_ERR_INVALID;
    }
    if (!is_mem && ((int)reg < 0 || (int)reg > 15)) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_op2(&in, 0x0Fu, (uint8_t)(0x90u + (unsigned)cc));
    in.has_modrm = 1;
    X64Rm rm = is_mem ? rm_mem(mem) : rm_reg((int)reg);
    int rc = plan_modrm(m, &in.plan, 0, &rm, 0, is_mem ? 0 : 1);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    set%s ", k_cc[(int)cc]);
    if (is_mem) {
        fmt_mem(m, &line, &mem);
    } else {
        fmt_gpr(&line, (int)reg, 8);
    }
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_setcc_r(X64Module *m, X64CC cc, X64Reg dst)
{
    return setcc_common(m, cc, 0, dst, x64_mem(X64_REG_NONE, 0));
}
int x64_setcc_m(X64Module *m, X64CC cc, X64Mem dst)
{
    return setcc_common(m, cc, 1, X64_RAX, dst);
}

/* ------------------------------------------------------------------ */
/* Shifts                                                             */
/* ------------------------------------------------------------------ */

static int shift_common(X64Module *m, int bits, uint8_t digit,
                        int is_mem, X64Reg reg, X64Mem mem,
                        int mode, unsigned imm)
{
    /* mode: 0 = immediate, 1 = by CL */
    if (m == NULL || !gpr_bits_valid(bits)) {
        return X64_ERR_INVALID;
    }
    if (mode == 0 && imm > 255u) {
        return X64_ERR_RANGE;
    }
    if (!is_mem && ((int)reg < 0 || (int)reg > 15)) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_set_gpr(&in, bits);
    uint8_t opcode;
    int emit_imm = 0;
    if (mode == 1) {
        opcode = (uint8_t)(bits == 8 ? 0xD2 : 0xD3);
    } else if (imm == 1u) {
        opcode = (uint8_t)(bits == 8 ? 0xD0 : 0xD1);
    } else {
        opcode = (uint8_t)(bits == 8 ? 0xC0 : 0xC1);
        emit_imm = 1;
    }
    insn_op1(&in, opcode);
    in.has_modrm = 1;
    X64Rm rm = is_mem ? rm_mem(mem) : rm_reg((int)reg);
    int rc = plan_modrm(m, &in.plan, (int)digit, &rm, 0,
                        (!is_mem && bits == 8) ? 1 : 0);
    if (rc != X64_OK) {
        return rc;
    }
    if (emit_imm) {
        insn_imm_bytes(&in, (uint64_t)imm, 1u);
    }
    const char *name = digit == 4u ? "shl" : "shr";
    Str line;
    str_init(&line);
    str_addf(&line, "    %s%s ", name, suffix_for_bits(bits));
    if (mode == 1) {
        str_append(&line, "%cl, ");
    } else {
        str_addf(&line, "$%u, ", imm);
    }
    if (is_mem) {
        fmt_mem(m, &line, &mem);
    } else {
        fmt_gpr(&line, (int)reg, bits);
    }
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_shl_ri(X64Module *m, int bits, X64Reg dst, unsigned imm)
{ return shift_common(m, bits, 4u, 0, dst, x64_mem(X64_REG_NONE, 0), 0, imm); }
int x64_shl_mi(X64Module *m, int bits, X64Mem dst, unsigned imm)
{ return shift_common(m, bits, 4u, 1, X64_RAX, dst, 0, imm); }
int x64_shl_r_cl(X64Module *m, int bits, X64Reg dst)
{ return shift_common(m, bits, 4u, 0, dst, x64_mem(X64_REG_NONE, 0), 1, 1u); }
int x64_shl_m_cl(X64Module *m, int bits, X64Mem dst)
{ return shift_common(m, bits, 4u, 1, X64_RAX, dst, 1, 1u); }
int x64_shr_ri(X64Module *m, int bits, X64Reg dst, unsigned imm)
{ return shift_common(m, bits, 5u, 0, dst, x64_mem(X64_REG_NONE, 0), 0, imm); }
int x64_shr_mi(X64Module *m, int bits, X64Mem dst, unsigned imm)
{ return shift_common(m, bits, 5u, 1, X64_RAX, dst, 0, imm); }
int x64_shr_r_cl(X64Module *m, int bits, X64Reg dst)
{ return shift_common(m, bits, 5u, 0, dst, x64_mem(X64_REG_NONE, 0), 1, 1u); }
int x64_shr_m_cl(X64Module *m, int bits, X64Mem dst)
{ return shift_common(m, bits, 5u, 1, X64_RAX, dst, 1, 1u); }

/* ------------------------------------------------------------------ */
/* push / pop                                                         */
/* ------------------------------------------------------------------ */

int x64_push_r(X64Module *m, X64Reg reg)
{
    if (m == NULL || (int)reg < 0 || (int)reg > 15) {
        return X64_ERR_INVALID;
    }
    uint8_t bytes[2];
    size_t n = 0;
    int r = (int)reg;
    if (r >= 8) {
        bytes[n++] = 0x41u;
    }
    bytes[n++] = (uint8_t)(0x50u + (uint8_t)(r & 7));
    Str line;
    str_init(&line);
    str_addf(&line, "    pushq %s", gpr_name(r, 64));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    int rc = text_emit_logged(m, bytes, n, line.data);
    str_free(&line);
    return rc;
}

int x64_pop_r(X64Module *m, X64Reg reg)
{
    if (m == NULL || (int)reg < 0 || (int)reg > 15) {
        return X64_ERR_INVALID;
    }
    uint8_t bytes[2];
    size_t n = 0;
    int r = (int)reg;
    if (r >= 8) {
        bytes[n++] = 0x41u;
    }
    bytes[n++] = (uint8_t)(0x58u + (uint8_t)(r & 7));
    Str line;
    str_init(&line);
    str_addf(&line, "    popq %s", gpr_name(r, 64));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    int rc = text_emit_logged(m, bytes, n, line.data);
    str_free(&line);
    return rc;
}

static int push_pop_mem(X64Module *m, int is_pop, X64Mem mem)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_op1(&in, (uint8_t)(is_pop ? 0x8Fu : 0xFFu));
    in.has_modrm = 1;
    X64Rm rm = rm_mem(mem);
    int rc = plan_modrm(m, &in.plan, is_pop ? 0 : 6, &rm, 0, 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_append(&line, is_pop ? "    popq " : "    pushq ");
    fmt_mem(m, &line, &mem);
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_push_m(X64Module *m, X64Mem mem)
{
    return push_pop_mem(m, 0, mem);
}
int x64_pop_m(X64Module *m, X64Mem mem)
{
    return push_pop_mem(m, 1, mem);
}

/* ------------------------------------------------------------------ */
/* Control flow                                                       */
/* ------------------------------------------------------------------ */

static const char *label_lookup(const X64Module *m, int label)
{
    if (m == NULL || label < 0 || (size_t)label >= m->label_count) {
        return NULL;
    }
    return m->labels[(size_t)label].name;
}

static int emit_branch_label(X64Module *m, const uint8_t *bytes,
                             size_t len, size_t field_off, int label,
                             const char *line)
{
    size_t start = m->text.len;
    int rc = text_emit_logged(m, bytes, len, line);
    if (rc != X64_OK) {
        return rc;
    }
    return append_fixup(m, start + field_off, label, 0);
}

int x64_jcc(X64Module *m, X64CC cc, int label)
{
    if (m == NULL || (int)cc < 0 || (int)cc > 15) {
        return X64_ERR_INVALID;
    }
    const char *name = label_lookup(m, label);
    if (name == NULL) {
        return X64_ERR_INVALID;
    }
    uint8_t bytes[6] = { 0x0Fu, (uint8_t)(0x80u + (unsigned)cc),
                         0u, 0u, 0u, 0u };
    Str line;
    str_init(&line);
    str_addf(&line, "    j%s %s", k_cc[(int)cc], name);
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    int rc = emit_branch_label(m, bytes, sizeof bytes, 2u, label, line.data);
    str_free(&line);
    return rc;
}

int x64_jmp(X64Module *m, int label)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    const char *name = label_lookup(m, label);
    if (name == NULL) {
        return X64_ERR_INVALID;
    }
    uint8_t bytes[5] = { 0xE9u, 0u, 0u, 0u, 0u };
    Str line;
    str_init(&line);
    str_addf(&line, "    jmp %s", name);
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    int rc = emit_branch_label(m, bytes, sizeof bytes, 1u, label, line.data);
    str_free(&line);
    return rc;
}

int x64_call(X64Module *m, int label)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    const char *name = label_lookup(m, label);
    if (name == NULL) {
        return X64_ERR_INVALID;
    }
    uint8_t bytes[5] = { 0xE8u, 0u, 0u, 0u, 0u };
    Str line;
    str_init(&line);
    str_addf(&line, "    call %s", name);
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    int rc = emit_branch_label(m, bytes, sizeof bytes, 1u, label, line.data);
    str_free(&line);
    return rc;
}

static int direct_sym_branch(X64Module *m, int is_call, const char *symbol)
{
    if (m == NULL || symbol == NULL || symbol[0] == '\0') {
        return X64_ERR_INVALID;
    }
    uint8_t bytes[5] = { (uint8_t)(is_call ? 0xE8u : 0xE9u),
                         0u, 0u, 0u, 0u };
    Str line;
    str_init(&line);
    str_addf(&line, "    %s %s", is_call ? "call" : "jmp", symbol);
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    size_t start = m->text.len;
    int rc = text_emit_logged(m, bytes, sizeof bytes, line.data);
    str_free(&line);
    if (rc != X64_OK) {
        return rc;
    }
    rc = ensure_symbol_ref(m, symbol, X64_SYM_NOTYPE);
    if (rc != X64_OK) {
        return rc;
    }
    return append_reloc(m, 1, start + 1u, symbol, R_X86_64_PLT32_, -4, 4u);
}

int x64_jmp_sym(X64Module *m, const char *symbol)
{
    return direct_sym_branch(m, 0, symbol);
}
int x64_call_sym(X64Module *m, const char *symbol)
{
    return direct_sym_branch(m, 1, symbol);
}

static int indirect_branch(X64Module *m, int is_call, int is_mem,
                           X64Reg reg, X64Mem mem)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    if (!is_mem && ((int)reg < 0 || (int)reg > 15)) {
        return X64_ERR_INVALID;
    }
    Insn in;
    insn_init(&in);
    insn_op1(&in, 0xFFu);
    in.has_modrm = 1;
    X64Rm rm = is_mem ? rm_mem(mem) : rm_reg((int)reg);
    int rc = plan_modrm(m, &in.plan, is_call ? 2 : 4, &rm, 0, 0);
    if (rc != X64_OK) {
        return rc;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    %s *", is_call ? "call" : "jmp");
    if (is_mem) {
        fmt_mem(m, &line, &mem);
    } else {
        fmt_gpr(&line, (int)reg, 64);
    }
    if (line.err != X64_OK) {
        rc = line.err;
        str_free(&line);
        return rc;
    }
    rc = emit_insn(m, &in, line.data);
    str_free(&line);
    return rc;
}

int x64_jmp_r(X64Module *m, X64Reg reg)
{ return indirect_branch(m, 0, 0, reg, x64_mem(X64_REG_NONE, 0)); }
int x64_jmp_m(X64Module *m, X64Mem mem)
{ return indirect_branch(m, 0, 1, X64_RAX, mem); }
int x64_call_r(X64Module *m, X64Reg reg)
{ return indirect_branch(m, 1, 0, reg, x64_mem(X64_REG_NONE, 0)); }
int x64_call_m(X64Module *m, X64Mem mem)
{ return indirect_branch(m, 1, 1, X64_RAX, mem); }

static int emit_simple(X64Module *m, const uint8_t *bytes, size_t len,
                       const char *line)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    return text_emit_logged(m, bytes, len, line);
}

int x64_ret(X64Module *m)
{
    static const uint8_t b[1] = { 0xC3u };
    return emit_simple(m, b, sizeof b, "    ret");
}
int x64_nop(X64Module *m)
{
    static const uint8_t b[1] = { 0x90u };
    return emit_simple(m, b, sizeof b, "    nop");
}
int x64_syscall(X64Module *m)
{
    static const uint8_t b[2] = { 0x0Fu, 0x05u };
    return emit_simple(m, b, sizeof b, "    syscall");
}

/* ------------------------------------------------------------------ */
/* SSE2                                                               */
/* ------------------------------------------------------------------ */

static int emit_0f_modrm(X64Module *m, int legacy, uint8_t op, int rex_w,
                         int reg_field, X64Rm rm, const char *line)
{
    Insn in;
    insn_init(&in);
    if (legacy != 0) {
        in.legacy[in.legacy_len++] = (uint8_t)legacy;
    }
    in.rex_w = rex_w;
    insn_op2(&in, 0x0Fu, op);
    in.has_modrm = 1;
    int rc = plan_modrm(m, &in.plan, reg_field, &rm, 0, 0);
    if (rc != X64_OK) {
        return rc;
    }
    return emit_insn(m, &in, line);
}

int x64_cvtsi2sd_r(X64Module *m, X64Xmm dst, X64Reg src, int src_bits)
{
    if (m == NULL || (src_bits != 32 && src_bits != 64)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15 || (int)src < 0 || (int)src > 15) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    cvtsi2sd%s %s, %s", src_bits == 64 ? "q" : "l",
             gpr_name((int)src, src_bits), xmm_name((int)dst));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = rm_reg((int)src);
    int rc = emit_0f_modrm(m, 0xF2, 0x2Au, src_bits == 64 ? 1 : 0,
                           (int)dst, rm, line.data);
    str_free(&line);
    return rc;
}

int x64_cvtsi2sd_m(X64Module *m, X64Xmm dst, X64Mem src, int src_bits)
{
    if (m == NULL || (src_bits != 32 && src_bits != 64)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    cvtsi2sd%s ", src_bits == 64 ? "q" : "l");
    fmt_mem(m, &line, &src);
    str_addf(&line, ", %s", xmm_name((int)dst));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = rm_mem(src);
    int rc = emit_0f_modrm(m, 0xF2, 0x2Au, src_bits == 64 ? 1 : 0,
                           (int)dst, rm, line.data);
    str_free(&line);
    return rc;
}

int x64_cvttsd2si_r(X64Module *m, int dst_bits, X64Reg dst, X64Xmm src)
{
    if (m == NULL || (dst_bits != 32 && dst_bits != 64)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15 || (int)src < 0 || (int)src > 15) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    cvttsd2si%s %s, %s", dst_bits == 64 ? "q" : "l",
             xmm_name((int)src), gpr_name((int)dst, dst_bits));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = rm_reg((int)src);
    int rc = emit_0f_modrm(m, 0xF2, 0x2Cu, dst_bits == 64 ? 1 : 0,
                           (int)dst, rm, line.data);
    str_free(&line);
    return rc;
}

int x64_cvttsd2si_m(X64Module *m, int dst_bits, X64Reg dst, X64Mem src)
{
    if (m == NULL || (dst_bits != 32 && dst_bits != 64)) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    cvttsd2si%s ", dst_bits == 64 ? "q" : "l");
    fmt_mem(m, &line, &src);
    str_addf(&line, ", %s", gpr_name((int)dst, dst_bits));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = rm_mem(src);
    int rc = emit_0f_modrm(m, 0xF2, 0x2Cu, dst_bits == 64 ? 1 : 0,
                           (int)dst, rm, line.data);
    str_free(&line);
    return rc;
}

static int sse_arith(X64Module *m, uint8_t op, const char *name, X64Xmm dst,
                     int is_mem, X64Xmm src_xmm, X64Mem src_mem)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    if ((int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    if (!is_mem && ((int)src_xmm < 0 || (int)src_xmm > 15)) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    %s ", name);
    if (is_mem) {
        fmt_mem(m, &line, &src_mem);
    } else {
        str_append(&line, xmm_name((int)src_xmm));
    }
    str_addf(&line, ", %s", xmm_name((int)dst));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = is_mem ? rm_mem(src_mem) : rm_reg((int)src_xmm);
    int rc = emit_0f_modrm(m, 0xF2, op, 0, (int)dst, rm, line.data);
    str_free(&line);
    return rc;
}

int x64_addsd_rr(X64Module *m, X64Xmm dst, X64Xmm src)
{ return sse_arith(m, 0x58, "addsd", dst, 0, src, x64_mem(X64_REG_NONE, 0)); }
int x64_addsd_rm(X64Module *m, X64Xmm dst, X64Mem src)
{ return sse_arith(m, 0x58, "addsd", dst, 1, X64_XMM0, src); }
int x64_subsd_rr(X64Module *m, X64Xmm dst, X64Xmm src)
{ return sse_arith(m, 0x5C, "subsd", dst, 0, src, x64_mem(X64_REG_NONE, 0)); }
int x64_subsd_rm(X64Module *m, X64Xmm dst, X64Mem src)
{ return sse_arith(m, 0x5C, "subsd", dst, 1, X64_XMM0, src); }
int x64_mulsd_rr(X64Module *m, X64Xmm dst, X64Xmm src)
{ return sse_arith(m, 0x59, "mulsd", dst, 0, src, x64_mem(X64_REG_NONE, 0)); }
int x64_mulsd_rm(X64Module *m, X64Xmm dst, X64Mem src)
{ return sse_arith(m, 0x59, "mulsd", dst, 1, X64_XMM0, src); }
int x64_divsd_rr(X64Module *m, X64Xmm dst, X64Xmm src)
{ return sse_arith(m, 0x5E, "divsd", dst, 0, src, x64_mem(X64_REG_NONE, 0)); }
int x64_divsd_rm(X64Module *m, X64Xmm dst, X64Mem src)
{ return sse_arith(m, 0x5E, "divsd", dst, 1, X64_XMM0, src); }

static int ucomisd_common(X64Module *m, X64Xmm lhs, int is_mem,
                          X64Xmm rhs_xmm, X64Mem rhs_mem)
{
    if (m == NULL) {
        return X64_ERR_INVALID;
    }
    if ((int)lhs < 0 || (int)lhs > 15) {
        return X64_ERR_INVALID;
    }
    if (!is_mem && ((int)rhs_xmm < 0 || (int)rhs_xmm > 15)) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_append(&line, "    ucomisd ");
    if (is_mem) {
        fmt_mem(m, &line, &rhs_mem);
    } else {
        str_append(&line, xmm_name((int)rhs_xmm));
    }
    str_addf(&line, ", %s", xmm_name((int)lhs));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = is_mem ? rm_mem(rhs_mem) : rm_reg((int)rhs_xmm);
    int rc = emit_0f_modrm(m, 0x66, 0x2Eu, 0, (int)lhs, rm, line.data);
    str_free(&line);
    return rc;
}

int x64_ucomisd_rr(X64Module *m, X64Xmm lhs, X64Xmm rhs)
{ return ucomisd_common(m, lhs, 0, rhs, x64_mem(X64_REG_NONE, 0)); }
int x64_ucomisd_rm(X64Module *m, X64Xmm lhs, X64Mem rhs)
{ return ucomisd_common(m, lhs, 1, X64_XMM0, rhs); }

int x64_movsd_rr(X64Module *m, X64Xmm dst, X64Xmm src)
{
    if (m == NULL || (int)dst < 0 || (int)dst > 15 ||
        (int)src < 0 || (int)src > 15) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    movsd %s, %s", xmm_name((int)src),
             xmm_name((int)dst));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = rm_reg((int)src);
    int rc = emit_0f_modrm(m, 0xF2, 0x10, 0, (int)dst, rm, line.data);
    str_free(&line);
    return rc;
}

int x64_movsd_rm(X64Module *m, X64Xmm dst, X64Mem src)
{
    if (m == NULL || (int)dst < 0 || (int)dst > 15) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_append(&line, "    movsd ");
    fmt_mem(m, &line, &src);
    str_addf(&line, ", %s", xmm_name((int)dst));
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = rm_mem(src);
    int rc = emit_0f_modrm(m, 0xF2, 0x10, 0, (int)dst, rm, line.data);
    str_free(&line);
    return rc;
}

int x64_movsd_mr(X64Module *m, X64Mem dst, X64Xmm src)
{
    if (m == NULL || (int)src < 0 || (int)src > 15) {
        return X64_ERR_INVALID;
    }
    Str line;
    str_init(&line);
    str_addf(&line, "    movsd %s, ", xmm_name((int)src));
    fmt_mem(m, &line, &dst);
    if (line.err != X64_OK) {
        int rc = line.err;
        str_free(&line);
        return rc;
    }
    X64Rm rm = rm_mem(dst);
    int rc = emit_0f_modrm(m, 0xF2, 0x11, 0, (int)src, rm, line.data);
    str_free(&line);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Assembly rendering                                                 */
/* ------------------------------------------------------------------ */

enum {
    EV_SYM_END = 0,
    EV_SYM_START = 1,
    EV_LABEL = 2,
    EV_RELOC = 3,
    EV_INSN = 4
};

typedef struct {
    size_t offset;
    int priority;
    int kind;
    size_t idx;
    size_t seq;
} AsmEvent;

typedef struct {
    AsmEvent *items;
    size_t count;
    size_t cap;
} EventList;

static int event_push(EventList *ev, size_t offset, int kind, size_t idx)
{
    int rc = grow_array((void **)&ev->items, &ev->cap, ev->count + 1u,
                        sizeof(AsmEvent));
    if (rc != X64_OK) {
        return rc;
    }
    int prio = 1;
    switch (kind) {
    case EV_SYM_END:
        prio = 0;
        break;
    case EV_SYM_START:
        prio = 1;
        break;
    case EV_LABEL:
    case EV_RELOC:
        prio = 2;
        break;
    default:
        prio = 3;
        break;
    }
    ev->items[ev->count].offset = offset;
    ev->items[ev->count].priority = prio;
    ev->items[ev->count].kind = kind;
    ev->items[ev->count].idx = idx;
    ev->items[ev->count].seq = ev->count;
    ev->count++;
    return X64_OK;
}

static int event_cmp(const void *pa, const void *pb)
{
    const AsmEvent *a = (const AsmEvent *)pa;
    const AsmEvent *b = (const AsmEvent *)pb;
    if (a->offset < b->offset) {
        return -1;
    }
    if (a->offset > b->offset) {
        return 1;
    }
    if (a->priority < b->priority) {
        return -1;
    }
    if (a->priority > b->priority) {
        return 1;
    }
    if (a->seq < b->seq) {
        return -1;
    }
    if (a->seq > b->seq) {
        return 1;
    }
    return 0;
}

static int validate_module_ranges(const X64Module *m)
{
    for (size_t i = 0; i < m->sym_count; i++) {
        const Symbol *s = &m->syms[i];
        if (!s->defined) {
            continue;
        }
        uint64_t limit = 0;
        switch (s->sec) {
        case X64_SEC_TEXT:
            limit = (uint64_t)m->text.len;
            break;
        case X64_SEC_RODATA:
            limit = (uint64_t)m->rodata.len;
            break;
        case X64_SEC_DATA:
            limit = (uint64_t)m->data.len;
            break;
        case X64_SEC_BSS:
            limit = m->bss_size;
            break;
        default:
            return X64_ERR_INVALID;
        }
        if (s->offset > limit || s->size > limit - s->offset) {
            return X64_ERR_RANGE;
        }
    }
    for (size_t i = 0; i < m->data_reloc_count; i++) {
        const Reloc *r = &m->data_relocs[i];
        if (r->width != 4u && r->width != 8u) {
            return X64_ERR_INVALID;
        }
        if (r->offset > m->data.len ||
            (size_t)r->width > m->data.len - r->offset) {
            return X64_ERR_RANGE;
        }
    }
    return X64_OK;
}

static void render_sym_start(Str *out, const Symbol *s)
{
    if (s->binding == X64_BIND_GLOBAL) {
        str_addf(out, "    .globl %s\n", s->name);
    } else if (s->binding == X64_BIND_WEAK) {
        str_addf(out, "    .weak %s\n", s->name);
    }
    if (s->kind == X64_SYM_FUNC) {
        str_addf(out, "    .type %s, @function\n", s->name);
    } else if (s->kind == X64_SYM_OBJECT) {
        str_addf(out, "    .type %s, @object\n", s->name);
    }
    str_addf(out, "%s:\n", s->name);
}

static void render_sym_end(Str *out, const Symbol *s)
{
    if (s->size > 0u) {
        str_addf(out, "    .size %s, %" PRIu64 "\n", s->name, s->size);
    }
}

static int build_section_events(const X64Module *m, X64Section sec,
                                EventList *ev)
{
    for (size_t i = 0; i < m->sym_count; i++) {
        const Symbol *s = &m->syms[i];
        if (!s->defined || s->sec != sec) {
            continue;
        }
        int rc = event_push(ev, (size_t)s->offset, EV_SYM_START, i);
        if (rc != X64_OK) {
            return rc;
        }
        if (s->size > 0u) {
            rc = event_push(ev, (size_t)(s->offset + s->size),
                            EV_SYM_END, i);
            if (rc != X64_OK) {
                return rc;
            }
        }
    }
    if (sec == X64_SEC_DATA) {
        for (size_t i = 0; i < m->data_reloc_count; i++) {
            int rc = event_push(ev, m->data_relocs[i].offset, EV_RELOC, i);
            if (rc != X64_OK) {
                return rc;
            }
        }
    }
    return X64_OK;
}

static int render_text_events(X64Module *m, Str *out)
{
    EventList ev = { NULL, 0, 0 };
    int rc = X64_OK;
    for (size_t i = 0; i < m->insn_count && rc == X64_OK; i++) {
        rc = event_push(&ev, m->insns[i].offset, EV_INSN, i);
    }
    for (size_t i = 0; i < m->bound_count && rc == X64_OK; i++) {
        rc = event_push(&ev, m->bound[i].offset, EV_LABEL,
                        (size_t)m->bound[i].label);
    }
    for (size_t i = 0; i < m->sym_count && rc == X64_OK; i++) {
        const Symbol *s = &m->syms[i];
        if (!s->defined || s->sec != X64_SEC_TEXT) {
            continue;
        }
        rc = event_push(&ev, (size_t)s->offset, EV_SYM_START, i);
        if (rc == X64_OK && s->size > 0u) {
            rc = event_push(&ev, (size_t)(s->offset + s->size),
                            EV_SYM_END, i);
        }
    }
    if (rc != X64_OK) {
        free(ev.items);
        return rc;
    }
    if (ev.count > 1u) {
        qsort(ev.items, ev.count, sizeof(AsmEvent), event_cmp);
    }
    for (size_t i = 0; i < ev.count; i++) {
        const AsmEvent *e = &ev.items[i];
        if (e->kind == EV_SYM_START) {
            render_sym_start(out, &m->syms[e->idx]);
        } else if (e->kind == EV_SYM_END) {
            render_sym_end(out, &m->syms[e->idx]);
        } else if (e->kind == EV_LABEL) {
            str_addf(out, "%s:\n", m->labels[e->idx].name);
        } else {
            str_append(out, m->insns[e->idx].line);
            str_append(out, "\n");
        }
    }
    free(ev.items);
    return X64_OK;
}

static void render_reloc_directive(Str *out, const Reloc *r)
{
    str_append(out, r->width == 8u ? "    .quad " : "    .long ");
    str_append(out, r->symbol);
    if (r->addend > 0) {
        str_addf(out, "+%" PRId64, r->addend);
    } else if (r->addend < 0) {
        str_addf(out, "%" PRId64, r->addend);
    }
    str_append(out, "\n");
}

static int render_data_section(X64Module *m, X64Section sec, Str *out)
{
    const Buf *b = sec == X64_SEC_RODATA ? &m->rodata : &m->data;
    EventList ev = { NULL, 0, 0 };
    int rc = build_section_events(m, sec, &ev);
    if (rc != X64_OK) {
        free(ev.items);
        return rc;
    }
    if (ev.count > 1u) {
        qsort(ev.items, ev.count, sizeof(AsmEvent), event_cmp);
    }
    str_append(out, sec == X64_SEC_RODATA
                        ? "    .section .rodata,\"a\",@progbits\n"
                        : "    .section .data,\"aw\",@progbits\n");
    size_t cur = 0;
    size_t ei = 0;
    int err = X64_OK;
    while (cur < b->len) {
        size_t reloc_w = 0;
        while (ei < ev.count && ev.items[ei].offset == cur) {
            const AsmEvent *e = &ev.items[ei];
            if (e->kind == EV_SYM_START) {
                render_sym_start(out, &m->syms[e->idx]);
            } else if (e->kind == EV_SYM_END) {
                render_sym_end(out, &m->syms[e->idx]);
            } else if (e->kind == EV_RELOC) {
                render_reloc_directive(out, &m->data_relocs[e->idx]);
                reloc_w = m->data_relocs[e->idx].width;
            } else {
                err = X64_ERR_INVALID;
            }
            ei++;
        }
        if (err != X64_OK) {
            break;
        }
        if (reloc_w > 0u) {
            if (reloc_w > b->len - cur) {
                err = X64_ERR_RANGE;
                break;
            }
            cur += reloc_w;
            continue;
        }
        if (ei < ev.count && ev.items[ei].offset < cur) {
            err = X64_ERR_RANGE;
            break;
        }
        size_t next = b->len;
        if (ei < ev.count && ev.items[ei].offset < next) {
            next = ev.items[ei].offset;
        }
        if (next <= cur) {
            err = X64_ERR_RANGE;
            break;
        }
        while (cur < next) {
            size_t chunk = next - cur;
            if (chunk > 16u) {
                chunk = 16u;
            }
            str_append(out, "    .byte ");
            for (size_t k = 0; k < chunk; k++) {
                if (k > 0u) {
                    str_append(out, ", ");
                }
                str_addf(out, "0x%02x", (unsigned)b->data[cur + k]);
            }
            str_append(out, "\n");
            cur += chunk;
        }
    }
    while (err == X64_OK && ei < ev.count) {
        const AsmEvent *e = &ev.items[ei];
        if (e->offset != b->len) {
            err = X64_ERR_RANGE;
            break;
        }
        if (e->kind == EV_SYM_START) {
            render_sym_start(out, &m->syms[e->idx]);
        } else if (e->kind == EV_SYM_END) {
            render_sym_end(out, &m->syms[e->idx]);
        } else if (e->kind == EV_RELOC) {
            render_reloc_directive(out, &m->data_relocs[e->idx]);
        } else {
            err = X64_ERR_INVALID;
        }
        ei++;
    }
    free(ev.items);
    return err;
}

static int render_bss_section(X64Module *m, Str *out)
{
    size_t len = (size_t)m->bss_size;
    EventList ev = { NULL, 0, 0 };
    int rc = build_section_events(m, X64_SEC_BSS, &ev);
    if (rc != X64_OK) {
        free(ev.items);
        return rc;
    }
    if (ev.count > 1u) {
        qsort(ev.items, ev.count, sizeof(AsmEvent), event_cmp);
    }
    str_append(out, "    .section .bss,\"aw\",@nobits\n");
    size_t cur = 0;
    size_t ei = 0;
    int err = X64_OK;
    while (cur < len) {
        while (ei < ev.count && ev.items[ei].offset == cur) {
            const AsmEvent *e = &ev.items[ei];
            if (e->kind == EV_SYM_START) {
                render_sym_start(out, &m->syms[e->idx]);
            } else if (e->kind == EV_SYM_END) {
                render_sym_end(out, &m->syms[e->idx]);
            } else {
                err = X64_ERR_INVALID;
            }
            ei++;
        }
        if (err != X64_OK) {
            break;
        }
        if (ei < ev.count && ev.items[ei].offset < cur) {
            err = X64_ERR_RANGE;
            break;
        }
        size_t next = len;
        if (ei < ev.count && ev.items[ei].offset < next) {
            next = ev.items[ei].offset;
        }
        if (next <= cur) {
            err = X64_ERR_RANGE;
            break;
        }
        str_addf(out, "    .zero %zu\n", next - cur);
        cur = next;
    }
    while (err == X64_OK && ei < ev.count) {
        const AsmEvent *e = &ev.items[ei];
        if (e->offset != len) {
            err = X64_ERR_RANGE;
            break;
        }
        if (e->kind == EV_SYM_START) {
            render_sym_start(out, &m->syms[e->idx]);
        } else if (e->kind == EV_SYM_END) {
            render_sym_end(out, &m->syms[e->idx]);
        } else {
            err = X64_ERR_INVALID;
        }
        ei++;
    }
    free(ev.items);
    return err;
}

int x64_emit_asm(X64Module *m, char **out_buf, size_t *out_len)
{
    if (m == NULL || out_buf == NULL || out_len == NULL) {
        return X64_ERR_INVALID;
    }
    *out_buf = NULL;
    *out_len = 0;
    int rc = x64_finalize(m);
    if (rc != X64_OK) {
        return rc;
    }
    rc = validate_module_ranges(m);
    if (rc != X64_OK) {
        return rc;
    }
    Str out;
    str_init(&out);
    str_append(&out, "    .section .text,\"ax\",@progbits\n");
    rc = render_text_events(m, &out);
    if (rc == X64_OK) {
        rc = render_data_section(m, X64_SEC_RODATA, &out);
    }
    if (rc == X64_OK) {
        rc = render_data_section(m, X64_SEC_DATA, &out);
    }
    if (rc == X64_OK) {
        rc = render_bss_section(m, &out);
    }
    if (rc != X64_OK) {
        str_free(&out);
        return rc;
    }
    str_append(&out, "    .section .note.GNU-stack,\"\",@progbits\n");
    if (out.err != X64_OK) {
        rc = out.err;
        str_free(&out);
        return rc;
    }
    *out_buf = out.data;
    *out_len = out.len;
    out.data = NULL;
    str_free(&out);
    return X64_OK;
}

/* ------------------------------------------------------------------ */
/* ELF64 relocatable object writer                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    const Symbol *sym;
} SymRef;

static int symref_cmp(const void *pa, const void *pb)
{
    const SymRef *a = (const SymRef *)pa;
    const SymRef *b = (const SymRef *)pb;
    return strcmp(a->sym->name, b->sym->name);
}

typedef struct {
    const Reloc *r;
} RelocRef;

static int relocref_cmp(const void *pa, const void *pb)
{
    const RelocRef *a = (const RelocRef *)pa;
    const RelocRef *b = (const RelocRef *)pb;
    if (a->r->offset < b->r->offset) {
        return -1;
    }
    if (a->r->offset > b->r->offset) {
        return 1;
    }
    if (a->r->type < b->r->type) {
        return -1;
    }
    if (a->r->type > b->r->type) {
        return 1;
    }
    if (a->r->addend < b->r->addend) {
        return -1;
    }
    if (a->r->addend > b->r->addend) {
        return 1;
    }
    return strcmp(a->r->symbol, b->r->symbol);
}

static int64_t strtab_add(Buf *strtab, const char *s)
{
    size_t off = strtab->len;
    if (off > (size_t)UINT32_MAX) {
        return X64_ERR_OVERFLOW;
    }
    int rc = buf_put(strtab, s, strlen(s) + 1u);
    if (rc != X64_OK) {
        return (int64_t)rc;
    }
    return (int64_t)off;
}

static int build_rela_bytes(Buf *out, const X64Module *m,
                            const Reloc *rels, size_t count,
                            const size_t *sym_index)
{
    if (count == 0u) {
        return X64_OK;
    }
    RelocRef *refs = (RelocRef *)malloc(count * sizeof(RelocRef));
    if (refs == NULL) {
        return X64_ERR_NOMEM;
    }
    for (size_t i = 0; i < count; i++) {
        refs[i].r = &rels[i];
    }
    qsort(refs, count, sizeof(RelocRef), relocref_cmp);
    int rc = X64_OK;
    for (size_t i = 0; i < count; i++) {
        const Reloc *r = refs[i].r;
        int sidx = find_symbol(m, r->symbol);
        if (sidx < 0) {
            rc = X64_ERR_INVALID;
            break;
        }
        if (sym_index[(size_t)sidx] > (size_t)UINT32_MAX) {
            rc = X64_ERR_OVERFLOW;
            break;
        }
        uint64_t info = ((uint64_t)sym_index[(size_t)sidx] << 32) |
                        (uint64_t)r->type;
        rc = buf_u64(out, (uint64_t)r->offset);
        if (rc == X64_OK) {
            rc = buf_u64(out, info);
        }
        if (rc == X64_OK) {
            rc = buf_u64(out, (uint64_t)r->addend);
        }
        if (rc != X64_OK) {
            break;
        }
    }
    free(refs);
    return rc;
}

typedef struct {
    const char *name;
    uint32_t type;
    uint64_t flags;
    const uint8_t *content;
    size_t size;
    uint64_t align;
    uint32_t link;
    uint32_t info;
    uint64_t entsize;
    uint64_t offset;
    uint32_t name_off;
} SecDesc;

static void put_u16_at(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

int x64_emit_object(X64Module *m, uint8_t **out_buf, size_t *out_len)
{
    if (m == NULL || out_buf == NULL || out_len == NULL) {
        return X64_ERR_INVALID;
    }
    *out_buf = NULL;
    *out_len = 0;
    int rc = x64_finalize(m);
    if (rc != X64_OK) {
        return rc;
    }
    rc = validate_module_ranges(m);
    if (rc != X64_OK) {
        return rc;
    }
    if (m->sym_count > (size_t)UINT32_MAX / 2u) {
        return X64_ERR_OVERFLOW;
    }

    SymRef *locals = NULL;
    SymRef *globals = NULL;
    size_t *sym_index = NULL;
    size_t *order = NULL;
    Buf strtab = { NULL, 0, 0 };
    Buf symtab = { NULL, 0, 0 };
    Buf rela_text = { NULL, 0, 0 };
    Buf rela_data = { NULL, 0, 0 };
    Buf shstrtab = { NULL, 0, 0 };
    uint8_t *file = NULL;
    SecDesc *secs = NULL;

    size_t cap = m->sym_count ? m->sym_count : 1u;
    locals = (SymRef *)malloc(cap * sizeof(SymRef));
    globals = (SymRef *)malloc(cap * sizeof(SymRef));
    sym_index = (size_t *)malloc(cap * sizeof(size_t));
    order = (size_t *)malloc(cap * sizeof(size_t));
    if (locals == NULL || globals == NULL || sym_index == NULL ||
        order == NULL) {
        rc = X64_ERR_NOMEM;
        goto cleanup;
    }
    size_t local_n = 0;
    size_t global_n = 0;
    for (size_t i = 0; i < m->sym_count; i++) {
        if (m->syms[i].binding == X64_BIND_LOCAL) {
            locals[local_n++].sym = &m->syms[i];
        } else {
            globals[global_n++].sym = &m->syms[i];
        }
    }
    if (local_n > 1u) {
        qsort(locals, local_n, sizeof(SymRef), symref_cmp);
    }
    if (global_n > 1u) {
        qsort(globals, global_n, sizeof(SymRef), symref_cmp);
    }
    size_t pos = 0;
    for (size_t i = 0; i < local_n; i++) {
        size_t orig = (size_t)(locals[i].sym - m->syms);
        order[pos++] = orig;
    }
    for (size_t i = 0; i < global_n; i++) {
        size_t orig = (size_t)(globals[i].sym - m->syms);
        order[pos++] = orig;
    }
    for (size_t i = 0; i < pos; i++) {
        sym_index[order[i]] = i + 1u;
    }

    rc = buf_u8(&strtab, 0);
    if (rc != X64_OK) {
        goto cleanup;
    }
    rc = buf_pad(&symtab, 24u);
    if (rc != X64_OK) {
        goto cleanup;
    }
    for (size_t i = 0; i < pos; i++) {
        const Symbol *s = &m->syms[order[i]];
        int64_t noff = strtab_add(&strtab, s->name);
        if (noff < 0) {
            rc = (int)noff;
            goto cleanup;
        }
        uint8_t info = (uint8_t)(((unsigned)s->binding << 4) |
                                 (unsigned)s->kind);
        uint16_t shndx = 0;
        uint64_t value = 0;
        uint64_t size = 0;
        if (s->defined) {
            value = s->offset;
            size = s->size;
            switch (s->sec) {
            case X64_SEC_TEXT:
                shndx = 1u;
                break;
            case X64_SEC_RODATA:
                shndx = 2u;
                break;
            case X64_SEC_DATA:
                shndx = 3u;
                break;
            case X64_SEC_BSS:
                shndx = 4u;
                break;
            default:
                rc = X64_ERR_INVALID;
                goto cleanup;
            }
        }
        rc = buf_u32(&symtab, (uint32_t)noff);
        if (rc == X64_OK) {
            rc = buf_u8(&symtab, info);
        }
        if (rc == X64_OK) {
            rc = buf_u8(&symtab, 0);
        }
        if (rc == X64_OK) {
            rc = buf_u16(&symtab, shndx);
        }
        if (rc == X64_OK) {
            rc = buf_u64(&symtab, value);
        }
        if (rc == X64_OK) {
            rc = buf_u64(&symtab, size);
        }
        if (rc != X64_OK) {
            goto cleanup;
        }
    }
    if (strtab.len > (size_t)UINT32_MAX) {
        rc = X64_ERR_OVERFLOW;
        goto cleanup;
    }

    rc = build_rela_bytes(&rela_text, m, m->text_relocs,
                          m->text_reloc_count, sym_index);
    if (rc != X64_OK) {
        goto cleanup;
    }
    rc = build_rela_bytes(&rela_data, m, m->data_relocs,
                          m->data_reloc_count, sym_index);
    if (rc != X64_OK) {
        goto cleanup;
    }

    int has_rela_text = m->text_reloc_count > 0u;
    int has_rela_data = m->data_reloc_count > 0u;
    size_t nsec = 1u;
    size_t idx_text = nsec++;
    size_t idx_rodata = nsec++;
    size_t idx_data = nsec++;
    size_t idx_bss = nsec++;
    size_t idx_rela_text = 0;
    size_t idx_rela_data = 0;
    if (has_rela_text) {
        idx_rela_text = nsec++;
    }
    if (has_rela_data) {
        idx_rela_data = nsec++;
    }
    size_t idx_symtab = nsec++;
    size_t idx_strtab = nsec++;
    size_t idx_shstrtab = nsec++;
    size_t idx_gnustack = nsec++;
    if (nsec > (size_t)UINT16_MAX) {
        rc = X64_ERR_OVERFLOW;
        goto cleanup;
    }
    secs = (SecDesc *)calloc(nsec, sizeof(SecDesc));
    if (secs == NULL) {
        rc = X64_ERR_NOMEM;
        goto cleanup;
    }
    secs[idx_text].name = ".text";
    secs[idx_text].type = 1u;
    secs[idx_text].flags = 0x2u | 0x4u; /* SHF_ALLOC | SHF_EXECINSTR */
    secs[idx_text].content = m->text.data;
    secs[idx_text].size = m->text.len;
    secs[idx_text].align = 16u;

    secs[idx_rodata].name = ".rodata";
    secs[idx_rodata].type = 1u;
    secs[idx_rodata].flags = 0x2u; /* SHF_ALLOC */
    secs[idx_rodata].content = m->rodata.data;
    secs[idx_rodata].size = m->rodata.len;
    secs[idx_rodata].align = m->align_rodata ? (uint64_t)m->align_rodata
                                             : 1u;

    secs[idx_data].name = ".data";
    secs[idx_data].type = 1u;
    secs[idx_data].flags = 0x2u | 0x1u; /* SHF_ALLOC | SHF_WRITE */
    secs[idx_data].content = m->data.data;
    secs[idx_data].size = m->data.len;
    secs[idx_data].align = m->align_data ? (uint64_t)m->align_data : 1u;

    secs[idx_bss].name = ".bss";
    secs[idx_bss].type = 8u; /* SHT_NOBITS */
    secs[idx_bss].flags = 0x2u | 0x1u;
    secs[idx_bss].content = NULL;
    secs[idx_bss].size = (size_t)m->bss_size;
    secs[idx_bss].align = m->align_bss ? (uint64_t)m->align_bss : 1u;

    if (has_rela_text) {
        secs[idx_rela_text].name = ".rela.text";
        secs[idx_rela_text].type = 4u; /* SHT_RELA */
        secs[idx_rela_text].flags = 0;
        secs[idx_rela_text].content = rela_text.data;
        secs[idx_rela_text].size = rela_text.len;
        secs[idx_rela_text].align = 8u;
        secs[idx_rela_text].link = (uint32_t)idx_symtab;
        secs[idx_rela_text].info = (uint32_t)idx_text;
        secs[idx_rela_text].entsize = 24u;
    }
    if (has_rela_data) {
        secs[idx_rela_data].name = ".rela.data";
        secs[idx_rela_data].type = 4u;
        secs[idx_rela_data].flags = 0;
        secs[idx_rela_data].content = rela_data.data;
        secs[idx_rela_data].size = rela_data.len;
        secs[idx_rela_data].align = 8u;
        secs[idx_rela_data].link = (uint32_t)idx_symtab;
        secs[idx_rela_data].info = (uint32_t)idx_data;
        secs[idx_rela_data].entsize = 24u;
    }

    secs[idx_symtab].name = ".symtab";
    secs[idx_symtab].type = 2u; /* SHT_SYMTAB */
    secs[idx_symtab].flags = 0;
    secs[idx_symtab].content = symtab.data;
    secs[idx_symtab].size = symtab.len;
    secs[idx_symtab].align = 8u;
    secs[idx_symtab].link = (uint32_t)idx_strtab;
    secs[idx_symtab].info = (uint32_t)(1u + local_n);
    secs[idx_symtab].entsize = 24u;

    secs[idx_strtab].name = ".strtab";
    secs[idx_strtab].type = 3u; /* SHT_STRTAB */
    secs[idx_strtab].flags = 0;
    secs[idx_strtab].content = strtab.data;
    secs[idx_strtab].size = strtab.len;
    secs[idx_strtab].align = 1u;

    secs[idx_shstrtab].name = ".shstrtab";
    secs[idx_shstrtab].type = 3u;
    secs[idx_shstrtab].flags = 0;
    secs[idx_shstrtab].align = 1u;

    secs[idx_gnustack].name = ".note.GNU-stack";
    secs[idx_gnustack].type = 1u;
    secs[idx_gnustack].flags = 0;
    secs[idx_gnustack].content = NULL;
    secs[idx_gnustack].size = 0;
    secs[idx_gnustack].align = 1u;

    rc = buf_u8(&shstrtab, 0);
    if (rc != X64_OK) {
        goto cleanup;
    }
    for (size_t i = 1; i < nsec; i++) {
        int64_t noff = strtab_add(&shstrtab, secs[i].name);
        if (noff < 0) {
            rc = (int)noff;
            goto cleanup;
        }
        secs[i].name_off = (uint32_t)noff;
    }
    if (shstrtab.len > (size_t)UINT32_MAX) {
        rc = X64_ERR_OVERFLOW;
        goto cleanup;
    }
    secs[idx_shstrtab].content = shstrtab.data;
    secs[idx_shstrtab].size = shstrtab.len;

    uint64_t file_off = 64u;
    for (size_t i = 1; i < nsec; i++) {
        uint64_t align = secs[i].align ? secs[i].align : 1u;
        uint64_t aligned = 0;
        rc = align_up_u64(file_off, align, &aligned);
        if (rc != X64_OK) {
            goto cleanup;
        }
        secs[i].offset = aligned;
        if (secs[i].type != 8u) {
            if ((uint64_t)secs[i].size > UINT64_MAX - aligned) {
                rc = X64_ERR_OVERFLOW;
                goto cleanup;
            }
            file_off = aligned + (uint64_t)secs[i].size;
        }
    }
    uint64_t shoff = 0;
    rc = align_up_u64(file_off, 8u, &shoff);
    if (rc != X64_OK) {
        goto cleanup;
    }
    if ((uint64_t)nsec > (UINT64_MAX - shoff) / 64u) {
        rc = X64_ERR_OVERFLOW;
        goto cleanup;
    }
    uint64_t total = shoff + (uint64_t)nsec * 64u;
    if (total > (uint64_t)SIZE_MAX) {
        rc = X64_ERR_OVERFLOW;
        goto cleanup;
    }
    file = (uint8_t *)calloc((size_t)total, 1u);
    if (file == NULL) {
        rc = X64_ERR_NOMEM;
        goto cleanup;
    }
    for (size_t i = 1; i < nsec; i++) {
        if (secs[i].type == 8u || secs[i].size == 0u) {
            continue;
        }
        if (secs[i].content == NULL) {
            rc = X64_ERR_INVALID;
            goto cleanup;
        }
        memcpy(file + (size_t)secs[i].offset, secs[i].content,
               secs[i].size);
    }
    file[0] = 0x7fu;
    file[1] = (uint8_t)'E';
    file[2] = (uint8_t)'L';
    file[3] = (uint8_t)'F';
    file[4] = 2u; /* ELFCLASS64 */
    file[5] = 1u; /* ELFDATA2LSB */
    file[6] = 1u; /* EV_CURRENT */
    file[7] = 0u; /* ELFOSABI_NONE */
    put_u16_at(file + 16, 1u);          /* ET_REL */
    put_u16_at(file + 18, 62u);         /* EM_X86_64 */
    put_u32_le(file + 20, 1u);          /* EV_CURRENT */
    put_u64_le(file + 24, 0u);          /* e_entry */
    put_u64_le(file + 32, 0u);          /* e_phoff */
    put_u64_le(file + 40, shoff);       /* e_shoff */
    put_u32_le(file + 48, 0u);          /* e_flags */
    put_u16_at(file + 52, 64u);         /* e_ehsize */
    put_u16_at(file + 54, 0u);          /* e_phentsize */
    put_u16_at(file + 56, 0u);          /* e_phnum */
    put_u16_at(file + 58, 64u);         /* e_shentsize */
    put_u16_at(file + 60, (uint16_t)nsec);
    put_u16_at(file + 62, (uint16_t)idx_shstrtab);

    for (size_t i = 0; i < nsec; i++) {
        uint8_t *sh = file + (size_t)shoff + i * 64u;
        put_u32_le(sh + 0, secs[i].name_off);
        put_u32_le(sh + 4, secs[i].type);
        put_u64_le(sh + 8, secs[i].flags);
        put_u64_le(sh + 16, 0u);
        put_u64_le(sh + 24, secs[i].offset);
        put_u64_le(sh + 32, (uint64_t)secs[i].size);
        put_u32_le(sh + 40, secs[i].link);
        put_u32_le(sh + 44, secs[i].info);
        put_u64_le(sh + 48, secs[i].align);
        put_u64_le(sh + 56, secs[i].entsize);
    }
    *out_buf = file;
    *out_len = (size_t)total;
    file = NULL;
    rc = X64_OK;

cleanup:
    free(file);
    free(secs);
    free(locals);
    free(globals);
    free(sym_index);
    free(order);
    free(strtab.data);
    free(symtab.data);
    free(rela_text.data);
    free(rela_data.data);
    free(shstrtab.data);
    return rc;
}
