/*
 * dwarf_info.c — deterministic minimal DWARF v4 .debug_info/.debug_abbrev/
 * .debug_str and .eh_frame CIE/FDE builder for direct/ARM64 outputs.
 */
#include "dwarf_info.h"

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Growable byte buffer and LEB128 helpers                                */
/* ---------------------------------------------------------------------- */

typedef struct Buf {
    uint8_t *data;
    size_t len;
    size_t cap;
    int oom;
    DwarfRelocList *relocs; /* relocation sink; NULL = do not record */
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

static int reloc_list_add(DwarfRelocList *l, size_t offset, uint8_t size,
                          DwarfRelocTarget target, uint64_t addend)
{
    if (l->n == l->cap) {
        size_t nc = l->cap == 0u ? 32u : l->cap * 2u;
        if (nc < l->cap || nc > SIZE_MAX / sizeof(DwarfReloc)) {
            return -1;
        }
        DwarfReloc *grown =
            (DwarfReloc *)realloc(l->v, nc * sizeof(DwarfReloc));
        if (grown == NULL) {
            return -1;
        }
        l->v = grown;
        l->cap = nc;
    }
    DwarfReloc *r = &l->v[l->n++];
    r->offset = offset;
    r->size = size;
    r->target = target;
    r->addend = addend;
    return 0;
}

/* 8-byte code address. */
static int buf_addr(Buf *b, uint64_t v)
{
    if (b->relocs != NULL &&
        reloc_list_add(b->relocs, b->len, 8u, DWARF_RELOC_TEXT, v) != 0) {
        b->oom = 1;
        return -1;
    }
    return buf_u64(b, v);
}

/* 4-byte offset into another debug section. */
static int buf_secoff(Buf *b, uint32_t v, DwarfRelocTarget target)
{
    if (b->relocs != NULL &&
        reloc_list_add(b->relocs, b->len, 4u, target, v) != 0) {
        b->oom = 1;
        return -1;
    }
    return buf_u32(b, v);
}

static int buf_strp(Buf *b, uint32_t v)
{
    return buf_secoff(b, v, DWARF_RELOC_STR);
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

static void buf_patch64(Buf *b, size_t off, uint64_t v)
{
    if (b->oom || off > b->len || b->len - off < 8u) {
        b->oom = 1;
        return;
    }
    for (size_t i = 0u; i < 8u; i++) {
        b->data[off + i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    }
}

/* ---------------------------------------------------------------------- */
/* Type descriptor pool                                                    */
/* ---------------------------------------------------------------------- */

typedef struct PoolField {
    char *name;
    uint32_t type;
    uint64_t byte_offset;
} PoolField;

typedef struct PoolValue {
    char *name;
    int64_t value;
} PoolValue;

typedef struct PoolEntry {
    DwarfTypeKind kind;
    char *name;
    uint32_t target; /* POINTER */
    uint32_t elem;   /* ARRAY */
    int64_t len;     /* ARRAY */
    uint32_t underlying; /* ENUM */
    uint64_t byte_size; /* explicit aggregate size; 0 = legacy default */
    uint8_t scalar_size; /* explicit basic-type byte size; 0 = kind default */
    uint8_t scalar_encoding; /* explicit DW_ATE encoding; 0 = kind default */
    PoolField *fields;
    size_t n_fields;
    PoolValue *values;
    size_t n_values;
} PoolEntry;

struct DwarfTypePool {
    PoolEntry *v;
    size_t n;
    size_t cap;
};

static char *pool_strdup(const char *s)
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

static void pool_entry_clear(PoolEntry *e)
{
    free(e->name);
    for (size_t i = 0u; i < e->n_fields; i++) {
        free(e->fields[i].name);
    }
    free(e->fields);
    for (size_t i = 0u; i < e->n_values; i++) {
        free(e->values[i].name);
    }
    free(e->values);
    memset(e, 0, sizeof(*e));
}

DwarfTypePool *dwarf_type_pool_new(void)
{
    return (DwarfTypePool *)calloc(1u, sizeof(DwarfTypePool));
}

void dwarf_type_pool_free(DwarfTypePool *pool)
{
    if (pool == NULL) {
        return;
    }
    for (size_t i = 0u; i < pool->n; i++) {
        pool_entry_clear(&pool->v[i]);
    }
    free(pool->v);
    free(pool);
}

size_t dwarf_type_pool_count(const DwarfTypePool *pool)
{
    return pool == NULL ? 0u : pool->n;
}

uint32_t dwarf_type_pool_alloc(DwarfTypePool *pool, DwarfTypeKind kind,
                               const char *name)
{
    if (pool == NULL || pool->n >= UINT32_MAX - 1u) {
        return 0u;
    }
    if (pool->n == pool->cap) {
        size_t nc = pool->cap == 0u ? 16u : pool->cap * 2u;
        PoolEntry *grown =
            (PoolEntry *)realloc(pool->v, nc * sizeof(PoolEntry));
        if (grown == NULL) {
            return 0u;
        }
        pool->v = grown;
        pool->cap = nc;
    }
    PoolEntry *e = &pool->v[pool->n];
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    if (name != NULL && name[0] != '\0') {
        e->name = pool_strdup(name);
        if (e->name == NULL) {
            return 0u;
        }
    }
    pool->n++;
    return (uint32_t)pool->n;
}

static int pool_valid_index(const DwarfTypePool *pool, uint32_t index)
{
    return pool != NULL && index >= 1u && (size_t)index <= pool->n;
}

int dwarf_type_pool_set_pointer(DwarfTypePool *pool, uint32_t index,
                                uint32_t target)
{
    if (!pool_valid_index(pool, index)) {
        return -1;
    }
    if (target != 0u && !pool_valid_index(pool, target)) {
        return -1;
    }
    PoolEntry *e = &pool->v[index - 1u];
    e->kind = DWARF_TYPE_POINTER;
    e->target = target;
    return 0;
}

int dwarf_type_pool_set_array(DwarfTypePool *pool, uint32_t index,
                              uint32_t elem, int64_t len)
{
    if (!pool_valid_index(pool, index) || !pool_valid_index(pool, elem)) {
        return -1;
    }
    PoolEntry *e = &pool->v[index - 1u];
    e->kind = DWARF_TYPE_ARRAY;
    e->elem = elem;
    e->len = len;
    return 0;
}

int dwarf_type_pool_set_fields(DwarfTypePool *pool, uint32_t index,
                               const DwarfFieldInfo *fields,
                               size_t n_fields)
{
    if (!pool_valid_index(pool, index)) {
        return -1;
    }
    if (n_fields > 0u && fields == NULL) {
        return -1;
    }
    for (size_t i = 0u; i < n_fields; i++) {
        if (fields[i].type != 0u && !pool_valid_index(pool, fields[i].type)) {
            return -1;
        }
    }
    PoolEntry *e = &pool->v[index - 1u];
    PoolField *copy = NULL;
    if (n_fields > 0u) {
        copy = (PoolField *)calloc(n_fields, sizeof(PoolField));
        if (copy == NULL) {
            return -1;
        }
        for (size_t i = 0u; i < n_fields; i++) {
            copy[i].type = fields[i].type;
            copy[i].byte_offset = fields[i].byte_offset;
            copy[i].name = fields[i].name != NULL
                               ? pool_strdup(fields[i].name)
                               : NULL;
            if (fields[i].name != NULL && copy[i].name == NULL) {
                for (size_t j = 0u; j < i; j++) {
                    free(copy[j].name);
                }
                free(copy);
                return -1;
            }
        }
    }
    for (size_t i = 0u; i < e->n_fields; i++) {
        free(e->fields[i].name);
    }
    free(e->fields);
    e->fields = copy;
    e->n_fields = n_fields;
    e->kind = DWARF_TYPE_STRUCT;
    return 0;
}

int dwarf_type_pool_set_enum(DwarfTypePool *pool, uint32_t index,
                             uint32_t underlying,
                             const DwarfEnumValueInfo *values,
                             size_t n_values)
{
    if (!pool_valid_index(pool, index)) {
        return -1;
    }
    if (underlying != 0u && !pool_valid_index(pool, underlying)) {
        return -1;
    }
    if (n_values > 0u && values == NULL) {
        return -1;
    }
    PoolEntry *e = &pool->v[index - 1u];
    PoolValue *copy = NULL;
    if (n_values > 0u) {
        copy = (PoolValue *)calloc(n_values, sizeof(PoolValue));
        if (copy == NULL) {
            return -1;
        }
        for (size_t i = 0u; i < n_values; i++) {
            copy[i].value = values[i].value;
            copy[i].name = values[i].name != NULL
                               ? pool_strdup(values[i].name)
                               : NULL;
            if (values[i].name != NULL && copy[i].name == NULL) {
                for (size_t j = 0u; j < i; j++) {
                    free(copy[j].name);
                }
                free(copy);
                return -1;
            }
        }
    }
    for (size_t i = 0u; i < e->n_values; i++) {
        free(e->values[i].name);
    }
    free(e->values);
    e->values = copy;
    e->n_values = n_values;
    e->underlying = underlying;
    e->kind = DWARF_TYPE_ENUM;
    return 0;
}

int dwarf_type_pool_set_size(DwarfTypePool *pool, uint32_t index,
                             uint64_t byte_size)
{
    if (!pool_valid_index(pool, index)) {
        return -1;
    }
    pool->v[index - 1u].byte_size = byte_size;
    return 0;
}

uint32_t dwarf_type_pool_add_int(DwarfTypePool *pool, uint8_t bytes,
                                 int is_signed)
{
    if (bytes == 0u || bytes > 8u || (bytes & (bytes - 1u)) != 0u) {
        return 0u;
    }
    char name[16];
    (void)snprintf(name, sizeof(name), "%c%u", is_signed ? 'i' : 'u',
                   (unsigned)bytes * 8u);
    uint32_t idx = dwarf_type_pool_alloc(
        pool, is_signed ? DWARF_TYPE_I32 : DWARF_TYPE_U32, name);
    if (idx == 0u) {
        return 0u;
    }
    PoolEntry *e = &pool->v[idx - 1u];
    e->scalar_size = bytes;
    e->scalar_encoding = is_signed ? 0x05u : 0x07u;
    return idx;
}

uint32_t dwarf_type_pool_add_pointer(DwarfTypePool *pool, uint32_t target)
{
    uint32_t idx = dwarf_type_pool_alloc(pool, DWARF_TYPE_POINTER, NULL);
    if (idx != 0u && dwarf_type_pool_set_pointer(pool, idx, target) != 0) {
        return 0u;
    }
    return idx;
}

uint32_t dwarf_type_pool_add_array(DwarfTypePool *pool, uint32_t elem,
                                   int64_t len)
{
    uint32_t idx = dwarf_type_pool_alloc(pool, DWARF_TYPE_ARRAY, NULL);
    if (idx != 0u && dwarf_type_pool_set_array(pool, idx, elem, len) != 0) {
        return 0u;
    }
    return idx;
}

uint32_t dwarf_type_pool_add_struct(DwarfTypePool *pool, const char *name,
                                    const DwarfFieldInfo *fields,
                                    size_t n_fields)
{
    uint32_t idx = dwarf_type_pool_alloc(pool, DWARF_TYPE_STRUCT, name);
    if (idx != 0u &&
        dwarf_type_pool_set_fields(pool, idx, fields, n_fields) != 0) {
        return 0u;
    }
    return idx;
}

uint32_t dwarf_type_pool_add_enum(DwarfTypePool *pool, const char *name,
                                  uint32_t underlying,
                                  const DwarfEnumValueInfo *values,
                                  size_t n_values)
{
    uint32_t idx = dwarf_type_pool_alloc(pool, DWARF_TYPE_ENUM, name);
    if (idx != 0u &&
        dwarf_type_pool_set_enum(pool, idx, underlying, values, n_values) != 0) {
        return 0u;
    }
    return idx;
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
#define DW_TAG_BASE_TYPE 0x24u
#define DW_TAG_FORMAL_PARAMETER 0x05u
#define DW_TAG_VARIABLE 0x34u
#define DW_TAG_LEXICAL_BLOCK 0x0bu
#define DW_TAG_STRUCTURE_TYPE 0x13u
#define DW_TAG_MEMBER 0x0du
#define DW_TAG_ARRAY_TYPE 0x01u
#define DW_TAG_SUBRANGE_TYPE 0x21u
#define DW_TAG_ENUMERATION_TYPE 0x04u
#define DW_TAG_ENUMERATOR 0x28u
#define DW_TAG_POINTER_TYPE 0x0fu
#define DW_AT_NAME 0x03u
#define DW_AT_STMT_LIST 0x10u
#define DW_AT_LOW_PC 0x11u
#define DW_AT_HIGH_PC 0x12u
#define DW_AT_LANGUAGE 0x13u
#define DW_AT_COMP_DIR 0x1bu
#define DW_AT_PRODUCER 0x25u
#define DW_AT_BYTE_SIZE 0x0bu
#define DW_AT_ENCODING 0x3eu
#define DW_AT_DECL_FILE 0x3au
#define DW_AT_DECL_LINE 0x3bu
#define DW_AT_LOCATION 0x02u
#define DW_AT_TYPE 0x49u
#define DW_AT_FRAME_BASE 0x40u
#define DW_AT_DATA_MEMBER_LOCATION 0x38u
#define DW_AT_COUNT 0x37u
#define DW_AT_CONST_VALUE 0x1cu
#define DW_AT_BYTE_STRIDE 0x51u

#define DW_FORM_ADDR 0x01u
#define DW_FORM_DATA8 0x07u
#define DW_FORM_DATA1 0x0bu
#define DW_FORM_STRP 0x0eu
#define DW_FORM_UDATA 0x0fu
#define DW_FORM_SDATA 0x0du
#define DW_FORM_REF4 0x13u
#define DW_FORM_SEC_OFFSET 0x17u
#define DW_FORM_EXPRLOC 0x18u

#define DW_ATE_ADDRESS 0x01u
#define DW_ATE_BOOLEAN 0x02u
#define DW_ATE_FLOAT 0x04u
#define DW_ATE_SIGNED 0x05u
#define DW_ATE_SIGNED_CHAR 0x06u
#define DW_ATE_UNSIGNED 0x07u
#define DW_ATE_UNSIGNED_CHAR 0x08u

#define DW_OP_FBREG 0x91u
#define DW_OP_REG0 0x50u
#define DW_OP_REGX 0x90u

#define DWARF_ABBREV_CU 1u
#define DWARF_ABBREV_SUBPROGRAM_TYPE 2u
#define DWARF_ABBREV_SUBPROGRAM_NO_TYPE 3u
#define DWARF_ABBREV_BASE_TYPE 4u
#define DWARF_ABBREV_PARAM_LOC 5u
#define DWARF_ABBREV_PARAM_NO_LOC 6u
#define DWARF_ABBREV_VAR_LOC 7u
#define DWARF_ABBREV_VAR_NO_LOC 8u
#define DWARF_ABBREV_LEXICAL_BLOCK 9u
#define DWARF_ABBREV_STRUCT_TYPE 10u
#define DWARF_ABBREV_MEMBER 11u
#define DWARF_ABBREV_ARRAY_TYPE 12u
#define DWARF_ABBREV_SUBRANGE 13u
#define DWARF_ABBREV_SUBRANGE_EMPTY 17u
#define DWARF_ABBREV_ENUM_TYPE 14u
#define DWARF_ABBREV_ENUM_TYPE_NO_UNDER 19u
#define DWARF_ABBREV_ENUMERATOR 15u
#define DWARF_ABBREV_POINTER_TYPE 16u
#define DWARF_ABBREV_POINTER_TYPE_NO_TARGET 18u
#define DWARF_ABBREV_CU_NO_RANGE 20u /* DWARF_INFO_RELOCATABLE only */
#define DWARF_ABBREV_VAR_LOCLIST 21u /* DWARF_INFO_LOC_LISTS only */

static const char *dwarf_type_name(const DwarfType *t)
{
    if (t == NULL) {
        return "opaque";
    }
    switch (t->kind) {
    case DWARF_TYPE_NONE:
    case DWARF_TYPE_VOID:
        return NULL;
    case DWARF_TYPE_BOOL:
        return "bool";
    case DWARF_TYPE_I32:
        return "i32";
    case DWARF_TYPE_I64:
        return "i64";
    case DWARF_TYPE_U32:
        return "u32";
    case DWARF_TYPE_U64:
        return "u64";
    case DWARF_TYPE_F64:
        return "f64";
    case DWARF_TYPE_STR:
        return "str";
    case DWARF_TYPE_ARRAY:
        return (t->name != NULL && t->name[0] != '\0') ? t->name : "array";
    case DWARF_TYPE_STRUCT:
        return (t->name != NULL && t->name[0] != '\0') ? t->name : "struct";
    case DWARF_TYPE_ENUM:
        return (t->name != NULL && t->name[0] != '\0') ? t->name : "enum";
    case DWARF_TYPE_CHAR:
        return "char";
    case DWARF_TYPE_POINTER:
        return (t->name != NULL && t->name[0] != '\0') ? t->name : "ptr";
    case DWARF_TYPE_OPAQUE:
    default:
        return (t->name != NULL && t->name[0] != '\0') ? t->name : "opaque";
    }
}

static int dwarf_type_is_emitted(const DwarfType *t)
{
    if (t == NULL) {
        return 0;
    }
    if (t->type_index != 0u) {
        return t->kind != DWARF_TYPE_NONE && t->kind != DWARF_TYPE_VOID;
    }
    return t->kind != DWARF_TYPE_NONE &&
           t->kind != DWARF_TYPE_VOID && dwarf_type_name(t) != NULL;
}

static uint8_t dwarf_type_encoding(DwarfTypeKind kind)
{
    switch (kind) {
    case DWARF_TYPE_BOOL:
        return DW_ATE_BOOLEAN;
    case DWARF_TYPE_I32:
    case DWARF_TYPE_I64:
        return DW_ATE_SIGNED;
    case DWARF_TYPE_U32:
    case DWARF_TYPE_U64:
        return DW_ATE_UNSIGNED;
    case DWARF_TYPE_F64:
        return DW_ATE_FLOAT;
    case DWARF_TYPE_CHAR:
        return DW_ATE_SIGNED_CHAR;
    case DWARF_TYPE_POINTER:
        return DW_ATE_ADDRESS;
    case DWARF_TYPE_STR:
    case DWARF_TYPE_ARRAY:
    case DWARF_TYPE_STRUCT:
    case DWARF_TYPE_ENUM:
    case DWARF_TYPE_OPAQUE:
    default:
        return DW_ATE_ADDRESS;
    }
}

static uint8_t dwarf_type_size(DwarfTypeKind kind)
{
    switch (kind) {
    case DWARF_TYPE_BOOL:
    case DWARF_TYPE_CHAR:
        return 1u;
    case DWARF_TYPE_I32:
    case DWARF_TYPE_U32:
        return 4u;
    case DWARF_TYPE_I64:
    case DWARF_TYPE_U64:
    case DWARF_TYPE_F64:
    case DWARF_TYPE_POINTER:
        return 8u;
    case DWARF_TYPE_STR:
    case DWARF_TYPE_ARRAY:
    case DWARF_TYPE_STRUCT:
    case DWARF_TYPE_ENUM:
    case DWARF_TYPE_OPAQUE:
    default:
        return 8u;
    }
}

typedef struct {
    DwarfTypeKind kind;
    const char *name; /* canonical non-NULL name */
} DwarfTypeEntry;

typedef struct {
    DwarfTypeEntry *v;
    size_t n;
    size_t cap;
    int oom;
} DwarfTypeList;

static void type_list_free(DwarfTypeList *tl)
{
    free(tl->v);
    tl->v = NULL;
    tl->n = 0u;
    tl->cap = 0u;
    tl->oom = 0;
}

static int type_list_add(DwarfTypeList *tl, DwarfType t)
{
    if (!dwarf_type_is_emitted(&t)) {
        return 0;
    }
    const char *name = dwarf_type_name(&t);
    if (name == NULL) {
        return 0;
    }
    if (tl->n == tl->cap) {
        size_t nc = tl->cap == 0u ? 16u : tl->cap * 2u;
        DwarfTypeEntry *grown =
            (DwarfTypeEntry *)realloc(tl->v, nc * sizeof(DwarfTypeEntry));
        if (grown == NULL) {
            tl->oom = 1;
            return -1;
        }
        tl->v = grown;
        tl->cap = nc;
    }
    tl->v[tl->n].kind = t.kind;
    tl->v[tl->n].name = name;
    tl->n++;
    return 0;
}

static int type_entry_cmp(const void *a, const void *b)
{
    const DwarfTypeEntry *ta = (const DwarfTypeEntry *)a;
    const DwarfTypeEntry *tb = (const DwarfTypeEntry *)b;
    if (ta->kind < tb->kind) {
        return -1;
    }
    if (ta->kind > tb->kind) {
        return 1;
    }
    return strcmp(ta->name, tb->name);
}

static void type_list_sort_unique(DwarfTypeList *tl)
{
    if (tl->n > 1u) {
        qsort(tl->v, tl->n, sizeof(DwarfTypeEntry), type_entry_cmp);
    }
    size_t out = 0u;
    for (size_t i = 0u; i < tl->n; i++) {
        if (out > 0u && tl->v[out - 1u].kind == tl->v[i].kind &&
            strcmp(tl->v[out - 1u].name, tl->v[i].name) == 0) {
            continue;
        }
        tl->v[out++] = tl->v[i];
    }
    tl->n = out;
}

static int type_list_find(const DwarfTypeList *tl, const DwarfType *t,
                          size_t *out_idx)
{
    if (!dwarf_type_is_emitted(t)) {
        return -1;
    }
    const char *name = dwarf_type_name(t);
    for (size_t i = 0u; i < tl->n; i++) {
        if (tl->v[i].kind == t->kind &&
            strcmp(tl->v[i].name, name) == 0) {
            *out_idx = i;
            return 0;
        }
    }
    return -1;
}

static int add_abbrev_attr(Buf *b, uint32_t at, uint32_t form)
{
    if (buf_uleb(b, at) != 0) {
        return -1;
    }
    return buf_uleb(b, form);
}

static int abbrev_begin(Buf *out, uint32_t code, uint32_t tag, uint8_t children)
{
    if (buf_uleb(out, code) != 0) return -1;
    if (buf_uleb(out, tag) != 0) return -1;
    return buf_u8(out, children);
}

static int abbrev_end(Buf *out)
{
    if (buf_uleb(out, 0u) != 0) return -1;
    return buf_uleb(out, 0u);
}

static int build_abbrev(Buf *out, unsigned flags)
{
    /* Abbrev 1: DW_TAG_compile_unit with children. */
    if (abbrev_begin(out, DWARF_ABBREV_CU, DW_TAG_COMPILE_UNIT, 1u) != 0)
        return -1;
    if (add_abbrev_attr(out, DW_AT_PRODUCER, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_LANGUAGE, DW_FORM_DATA1) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_COMP_DIR, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_LOW_PC, DW_FORM_ADDR) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_HIGH_PC, DW_FORM_DATA8) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_STMT_LIST, DW_FORM_SEC_OFFSET) != 0)
        return -1;
    if (abbrev_end(out) != 0) return -1;

    /* Abbrev 2/3: DW_TAG_subprogram with children and optional return type. */
    for (int with_type = 1; with_type >= 0; with_type--) {
        uint32_t code = with_type ? DWARF_ABBREV_SUBPROGRAM_TYPE
                                  : DWARF_ABBREV_SUBPROGRAM_NO_TYPE;
        if (abbrev_begin(out, code, DW_TAG_SUBPROGRAM, 1u) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_LOW_PC, DW_FORM_ADDR) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_HIGH_PC, DW_FORM_DATA8) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_DECL_FILE, DW_FORM_UDATA) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_DECL_LINE, DW_FORM_UDATA) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_FRAME_BASE, DW_FORM_EXPRLOC) != 0)
            return -1;
        if (with_type &&
            add_abbrev_attr(out, DW_AT_TYPE, DW_FORM_REF4) != 0) {
            return -1;
        }
        if (abbrev_end(out) != 0) return -1;
    }

    /* Abbrev 4: DW_TAG_base_type (opaque representation for aggregates). */
    if (abbrev_begin(out, DWARF_ABBREV_BASE_TYPE, DW_TAG_BASE_TYPE, 0u) != 0)
        return -1;
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_ENCODING, DW_FORM_DATA1) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_BYTE_SIZE, DW_FORM_DATA1) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    /* Abbrevs 5/6: formal parameters with/without location. */
    for (int with_loc = 1; with_loc >= 0; with_loc--) {
        uint32_t code = with_loc ? DWARF_ABBREV_PARAM_LOC
                                 : DWARF_ABBREV_PARAM_NO_LOC;
        if (abbrev_begin(out, code, DW_TAG_FORMAL_PARAMETER, 0u) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_DECL_FILE, DW_FORM_UDATA) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_DECL_LINE, DW_FORM_UDATA) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_TYPE, DW_FORM_REF4) != 0) return -1;
        if (with_loc &&
            add_abbrev_attr(out, DW_AT_LOCATION, DW_FORM_EXPRLOC) != 0) {
            return -1;
        }
        if (abbrev_end(out) != 0) return -1;
    }

    /* Abbrevs 7/8: local variables with/without location. */
    for (int with_loc = 1; with_loc >= 0; with_loc--) {
        uint32_t code = with_loc ? DWARF_ABBREV_VAR_LOC
                                 : DWARF_ABBREV_VAR_NO_LOC;
        if (abbrev_begin(out, code, DW_TAG_VARIABLE, 0u) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_DECL_FILE, DW_FORM_UDATA) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_DECL_LINE, DW_FORM_UDATA) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_TYPE, DW_FORM_REF4) != 0) return -1;
        if (with_loc &&
            add_abbrev_attr(out, DW_AT_LOCATION, DW_FORM_EXPRLOC) != 0) {
            return -1;
        }
        if (abbrev_end(out) != 0) return -1;
    }

    /* Abbrev 9: lexical block with children and its PC range. */
    if (abbrev_begin(out, DWARF_ABBREV_LEXICAL_BLOCK, DW_TAG_LEXICAL_BLOCK,
                     1u) != 0) {
        return -1;
    }
    if (add_abbrev_attr(out, DW_AT_LOW_PC, DW_FORM_ADDR) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_HIGH_PC, DW_FORM_DATA8) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    /* Abbrev 10: DW_TAG_structure_type with member children. */
    if (abbrev_begin(out, DWARF_ABBREV_STRUCT_TYPE, DW_TAG_STRUCTURE_TYPE,
                     1u) != 0) {
        return -1;
    }
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_BYTE_SIZE, DW_FORM_UDATA) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    /* Abbrev 11: DW_TAG_member (name, type, byte offset). */
    if (abbrev_begin(out, DWARF_ABBREV_MEMBER, DW_TAG_MEMBER, 0u) != 0)
        return -1;
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_TYPE, DW_FORM_REF4) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_DATA_MEMBER_LOCATION, DW_FORM_UDATA) != 0)
        return -1;
    if (abbrev_end(out) != 0) return -1;

    /* Abbrev 12/17: DW_TAG_array_type with children and optional subrange. */
    if (abbrev_begin(out, DWARF_ABBREV_ARRAY_TYPE, DW_TAG_ARRAY_TYPE, 1u) != 0)
        return -1;
    if (add_abbrev_attr(out, DW_AT_TYPE, DW_FORM_REF4) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_BYTE_SIZE, DW_FORM_UDATA) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_BYTE_STRIDE, DW_FORM_UDATA) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    if (abbrev_begin(out, DWARF_ABBREV_SUBRANGE, DW_TAG_SUBRANGE_TYPE, 0u) !=
        0) {
        return -1;
    }
    if (add_abbrev_attr(out, DW_AT_COUNT, DW_FORM_UDATA) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    if (abbrev_begin(out, DWARF_ABBREV_SUBRANGE_EMPTY, DW_TAG_SUBRANGE_TYPE,
                     0u) != 0) {
        return -1;
    }
    if (abbrev_end(out) != 0) return -1;

    /* Abbrevs 14/19: DW_TAG_enumeration_type with enumerator children. */
    if (abbrev_begin(out, DWARF_ABBREV_ENUM_TYPE, DW_TAG_ENUMERATION_TYPE,
                     1u) != 0) {
        return -1;
    }
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_BYTE_SIZE, DW_FORM_UDATA) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_TYPE, DW_FORM_REF4) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    if (abbrev_begin(out, DWARF_ABBREV_ENUM_TYPE_NO_UNDER,
                     DW_TAG_ENUMERATION_TYPE, 1u) != 0) {
        return -1;
    }
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_BYTE_SIZE, DW_FORM_UDATA) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    /* Abbrev 15: DW_TAG_enumerator (name, signed const value). */
    if (abbrev_begin(out, DWARF_ABBREV_ENUMERATOR, DW_TAG_ENUMERATOR, 0u) != 0)
        return -1;
    if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_CONST_VALUE, DW_FORM_SDATA) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    /* Abbrevs 16/18: DW_TAG_pointer_type with optional target type. */
    if (abbrev_begin(out, DWARF_ABBREV_POINTER_TYPE, DW_TAG_POINTER_TYPE,
                     0u) != 0) {
        return -1;
    }
    if (add_abbrev_attr(out, DW_AT_BYTE_SIZE, DW_FORM_UDATA) != 0) return -1;
    if (add_abbrev_attr(out, DW_AT_TYPE, DW_FORM_REF4) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    if (abbrev_begin(out, DWARF_ABBREV_POINTER_TYPE_NO_TARGET,
                     DW_TAG_POINTER_TYPE, 0u) != 0) {
        return -1;
    }
    if (add_abbrev_attr(out, DW_AT_BYTE_SIZE, DW_FORM_UDATA) != 0) return -1;
    if (abbrev_end(out) != 0) return -1;

    /* Abbrev 20: compile unit without a PC range (relocatable objects). */
    if ((flags & (unsigned)DWARF_INFO_RELOCATABLE) != 0u) {
        if (abbrev_begin(out, DWARF_ABBREV_CU_NO_RANGE, DW_TAG_COMPILE_UNIT,
                         1u) != 0) {
            return -1;
        }
        if (add_abbrev_attr(out, DW_AT_PRODUCER, DW_FORM_STRP) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_LANGUAGE, DW_FORM_DATA1) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_COMP_DIR, DW_FORM_STRP) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_STMT_LIST, DW_FORM_SEC_OFFSET) != 0)
            return -1;
        if (abbrev_end(out) != 0) return -1;
    }

    /* Abbrev 21: local variable with a .debug_loc location list. */
    if ((flags & (unsigned)DWARF_INFO_LOC_LISTS) != 0u) {
        if (abbrev_begin(out, DWARF_ABBREV_VAR_LOCLIST, DW_TAG_VARIABLE,
                         0u) != 0) {
            return -1;
        }
        if (add_abbrev_attr(out, DW_AT_NAME, DW_FORM_STRP) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_DECL_FILE, DW_FORM_UDATA) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_DECL_LINE, DW_FORM_UDATA) != 0)
            return -1;
        if (add_abbrev_attr(out, DW_AT_TYPE, DW_FORM_REF4) != 0) return -1;
        if (add_abbrev_attr(out, DW_AT_LOCATION, DW_FORM_SEC_OFFSET) != 0)
            return -1;
        if (abbrev_end(out) != 0) return -1;
    }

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
    if (arch == DWARF_ARCH_RISCV64) {
        return "Lang direct backend (riscv64)";
    }
    return "Lang direct backend (x86-64)";
}

static int dwarf_arch_supported(DwarfArch arch)
{
    return arch == DWARF_ARCH_X86_64 || arch == DWARF_ARCH_AARCH64 ||
           arch == DWARF_ARCH_RISCV64;
}

static int sleb128_size(int64_t v)
{
    size_t n = 0u;
    for (;;) {
        uint8_t byte = (uint8_t)((uint64_t)v & 0x7fu);
        v >>= 7;
        int sign = (byte & 0x40u) != 0u;
        n++;
        if ((v == 0 && !sign) || (v == -1 && sign)) {
            return (int)n;
        }
    }
}

static int uleb128_size(uint64_t v)
{
    size_t n = 0u;
    do {
        v >>= 7;
        n++;
    } while (v != 0u);
    return (int)n;
}

static int write_location_expr(Buf *out, const DwarfLoc *loc)
{
    if (loc == NULL || loc->kind == DWARF_LOC_NONE) {
        return -1;
    }
    if (loc->kind == DWARF_LOC_FBREG) {
        uint64_t len = 1u + (uint64_t)sleb128_size(loc->offset);
        if (buf_uleb(out, len) != 0) return -1;
        if (buf_u8(out, DW_OP_FBREG) != 0) return -1;
        return buf_sleb(out, loc->offset);
    }
    if (loc->kind == DWARF_LOC_REG) {
        if (loc->reg <= 31u) {
            if (buf_uleb(out, 1u) != 0) return -1;
            return buf_u8(out, (uint8_t)(DW_OP_REG0 + loc->reg));
        }
        uint64_t len = 1u + (uint64_t)uleb128_size(loc->reg);
        if (buf_uleb(out, len) != 0) return -1;
        if (buf_u8(out, DW_OP_REGX) != 0) return -1;
        return buf_uleb(out, loc->reg);
    }
    return -1;
}

/* Append one location-list range entry: two address offsets relative to the
 * list base followed by a 2-byte expression length and the expression. */
static int write_location_entry(Buf *out, uint64_t low, uint64_t high,
                                const DwarfLoc *loc, uint64_t fn_low)
{
    if (low < fn_low || high <= low || loc == NULL ||
        loc->kind == DWARF_LOC_NONE) {
        return -1;
    }
    if (buf_u64(out, low - fn_low) != 0) return -1;
    if (buf_u64(out, high - fn_low) != 0) return -1;
    /* A list entry stores its expression length as a 2-byte field instead of
     * the exprloc ULEB128; every expression built here is under 128 bytes,
     * so the ULEB128 length is the low byte. */
    size_t len_off = out->len;
    if (write_location_expr(out, loc) != 0) return -1;
    size_t expr_len = out->len - len_off - 1u;
    if (expr_len > 127u) return -1;
    if (buf_u8(out, 0u) != 0) return -1;
    memmove(out->data + len_off + 2u, out->data + len_off + 1u, expr_len);
    out->data[len_off + 1u] = 0u;
    return 0;
}

/* Append one DWARF v4 location list to .debug_loc.  A base address selection
 * entry makes the list independent of the compile unit's base address, which
 * relocatable units do not have.  Multi-range lists are validated and emitted
 * in order; an empty/malformed range fails closed. */
static int write_location_list(Buf *out, const DwarfVarInfo *v,
                               uint64_t fn_low, uint32_t *out_off)
{
    if (out->len > UINT32_MAX) {
        return -1;
    }
    *out_off = (uint32_t)out->len;
    if (buf_u64(out, UINT64_MAX) != 0) return -1;
    if (buf_addr(out, fn_low) != 0) return -1;
    if (v->n_loc_ranges > 0u) {
        if (v->loc_ranges == NULL) {
            return -1;
        }
        uint64_t prev_high = 0u;
        int have_prev = 0;
        for (size_t i = 0u; i < v->n_loc_ranges; i++) {
            const DwarfLocRange *r = &v->loc_ranges[i];
            if (r->low_pc < fn_low || r->high_pc <= r->low_pc ||
                r->loc.kind == DWARF_LOC_NONE) {
                return -1;
            }
            if (have_prev && r->low_pc < prev_high) {
                return -1; /* unsorted or overlapping ranges */
            }
            if (write_location_entry(out, r->low_pc, r->high_pc, &r->loc,
                                     fn_low) != 0) {
                return -1;
            }
            prev_high = r->high_pc;
            have_prev = 1;
        }
    } else if (write_location_entry(out, v->loc_low, v->loc_high, &v->loc,
                                    fn_low) != 0) {
        return -1;
    }
    if (buf_u64(out, 0u) != 0) return -1;
    return buf_u64(out, 0u);
}

static void collect_var_type(DwarfTypeList *types, const DwarfType *t)
{
    if (dwarf_type_is_emitted(t)) {
        (void)type_list_add(types, *t);
    } else {
        DwarfType opaque;
        memset(&opaque, 0, sizeof(opaque));
        opaque.kind = DWARF_TYPE_OPAQUE;
        opaque.name = "void";
        (void)type_list_add(types, opaque);
    }
}

typedef struct {
    size_t off;
    uint32_t target;
} TypePatch;

typedef struct {
    TypePatch *v;
    size_t n;
    size_t cap;
    int oom;
} PatchList;

static void patch_list_free(PatchList *pl)
{
    free(pl->v);
    memset(pl, 0, sizeof(*pl));
}

static int patch_list_add(PatchList *pl, size_t off, uint32_t target)
{
    if (pl->n == pl->cap) {
        size_t nc = pl->cap == 0u ? 16u : pl->cap * 2u;
        TypePatch *grown =
            (TypePatch *)realloc(pl->v, nc * sizeof(TypePatch));
        if (grown == NULL) {
            pl->oom = 1;
            return -1;
        }
        pl->v = grown;
        pl->cap = nc;
    }
    pl->v[pl->n].off = off;
    pl->v[pl->n].target = target;
    pl->n++;
    return 0;
}

typedef struct {
    const DwarfTypePool *pool;
    const uint32_t *pool_offsets; /* 1-based, size pool count + 1 */
    const DwarfTypeList *legacy;
    const uint32_t *legacy_offsets;
    Buf *loc;        /* .debug_loc sink; NULL = exprloc only */
    uint64_t fn_low; /* low_pc of the function being emitted */
} TypeEmitCtx;

static int type_pool_has(const TypeEmitCtx *ctx, const DwarfType *t)
{
    if (ctx->pool == NULL || t == NULL || t->type_index == 0u) {
        return 0;
    }
    return (size_t)t->type_index <= dwarf_type_pool_count(ctx->pool);
}

static int type_ctx_lookup(const TypeEmitCtx *ctx, const DwarfType *t,
                           uint32_t *out_off)
{
    if (type_pool_has(ctx, t)) {
        uint32_t off = ctx->pool_offsets[t->type_index];
        if (off == UINT32_MAX) {
            return -1;
        }
        *out_off = off;
        return 0;
    }
    if (ctx->legacy != NULL && ctx->legacy_offsets != NULL) {
        size_t tidx = 0u;
        if (type_list_find(ctx->legacy, t, &tidx) != 0) {
            return -1;
        }
        uint32_t off = ctx->legacy_offsets[tidx];
        if (off == UINT32_MAX) {
            return -1;
        }
        *out_off = off;
        return 0;
    }
    return -1;
}

static int emit_info_var(Buf *out, const StrTable *st,
                         const TypeEmitCtx *ctx,
                         const DwarfVarInfo *v, uint32_t decl_file,
                         uint32_t fallback_line, int is_param)
{
    if (v == NULL || v->name == NULL || v->name[0] == '\0') {
        return 0;
    }
    uint32_t off_name = 0u;
    if (strtable_offset(st, v->name, &off_name) != 0) {
        return -1;
    }
    DwarfType t = v->type;
    if (!dwarf_type_is_emitted(&t)) {
        memset(&t, 0, sizeof(t));
        t.kind = DWARF_TYPE_OPAQUE;
        t.name = "void";
    }
    uint32_t type_off = 0u;
    if (type_ctx_lookup(ctx, &t, &type_off) != 0) {
        return -1;
    }
    uint32_t line = v->decl_line == 0u ? fallback_line : v->decl_line;
    if (line == 0u) {
        line = 1u;
    }
    int has_ranges = v->n_loc_ranges > 0u;
    if ((has_ranges || (ctx->loc != NULL && v->loc_high > v->loc_low)) &&
        is_param) {
        return -1; /* formal parameters use expression locations only */
    }
    int with_loc = v->loc.kind != DWARF_LOC_NONE || has_ranges;
    int with_list = ctx->loc != NULL &&
                    (has_ranges || (v->loc.kind != DWARF_LOC_NONE &&
                                    v->loc_high > v->loc_low));
    uint32_t list_off = 0u;
    if (with_list &&
        write_location_list(ctx->loc, v, ctx->fn_low, &list_off) != 0) {
        return -1;
    }
    uint32_t abbrev;
    if (with_list) {
        abbrev = DWARF_ABBREV_VAR_LOCLIST;
    } else if (is_param) {
        abbrev = with_loc ? DWARF_ABBREV_PARAM_LOC
                          : DWARF_ABBREV_PARAM_NO_LOC;
    } else {
        abbrev = with_loc ? DWARF_ABBREV_VAR_LOC
                          : DWARF_ABBREV_VAR_NO_LOC;
    }
    if (buf_uleb(out, abbrev) != 0) return -1;
    if (buf_strp(out, off_name) != 0) return -1;
    if (buf_uleb(out, decl_file) != 0) return -1;
    if (buf_uleb(out, line) != 0) return -1;
    if (buf_u32(out, type_off) != 0) return -1;
    if (with_list) {
        return buf_secoff(out, list_off, DWARF_RELOC_LOC);
    }
    if (with_loc && write_location_expr(out, &v->loc) != 0) return -1;
    return 0;
}

static const char *pool_entry_name(const PoolEntry *e)
{
    if (e->name != NULL && e->name[0] != '\0') {
        return e->name;
    }
    switch (e->kind) {
    case DWARF_TYPE_BOOL:
        return "bool";
    case DWARF_TYPE_I32:
        return "i32";
    case DWARF_TYPE_I64:
        return "i64";
    case DWARF_TYPE_U32:
        return "u32";
    case DWARF_TYPE_U64:
        return "u64";
    case DWARF_TYPE_F64:
        return "f64";
    case DWARF_TYPE_CHAR:
        return "char";
    case DWARF_TYPE_STR:
        return "str";
    case DWARF_TYPE_STRUCT:
        return "struct";
    case DWARF_TYPE_ARRAY:
        return "array";
    case DWARF_TYPE_ENUM:
        return "enum";
    case DWARF_TYPE_POINTER:
        return "ptr";
    case DWARF_TYPE_OPAQUE:
    default:
        return "opaque";
    }
}

static uint32_t pool_entry_str(const StrTable *st, const PoolEntry *e)
{
    uint32_t off = 0u;
    if (strtable_offset(st, pool_entry_name(e), &off) != 0) {
        return UINT32_MAX;
    }
    return off;
}

static uint32_t member_name_str(const StrTable *st, const char *name)
{
    uint32_t off = 0u;
    if (name == NULL || name[0] == '\0') {
        return 0u;
    }
    if (strtable_offset(st, name, &off) != 0) {
        return UINT32_MAX;
    }
    return off;
}

/* Emit a DW_TAG_member child referencing a pool type, patched later. */
static int emit_member_ref(Buf *out, PatchList *patches, uint32_t type_idx)
{
    if (type_idx == 0u) {
        return -1;
    }
    size_t off = out->len;
    if (buf_u32(out, 0u) != 0) {
        return -1;
    }
    return patch_list_add(patches, off, type_idx);
}

static int emit_pool_types(const DwarfInfoModule *mod, const StrTable *st,
                           Buf *out, size_t unit_start,
                           uint32_t *pool_offsets)
{
    const DwarfTypePool *pool = mod->type_pool;
    size_t n = dwarf_type_pool_count(pool);
    PatchList patches;
    memset(&patches, 0, sizeof(patches));
    int rc = 0;
    for (size_t i = 0u; i < n && rc == 0; i++) {
        const PoolEntry *e = &pool->v[i];
        uint32_t idx = (uint32_t)(i + 1u);
        size_t die_off = out->len;
        if (die_off - unit_start > UINT32_MAX) {
            rc = -1;
            break;
        }
        pool_offsets[idx] = (uint32_t)(die_off - unit_start);
        switch (e->kind) {
        case DWARF_TYPE_STRUCT: {
            uint32_t off_name = pool_entry_str(st, e);
            if (off_name == UINT32_MAX) {
                rc = -1;
                break;
            }
            uint64_t bytes = e->byte_size != 0u
                                 ? e->byte_size
                                 : (e->n_fields == 0u
                                        ? 8u
                                        : 8u * (uint64_t)e->n_fields);
            if (buf_uleb(out, DWARF_ABBREV_STRUCT_TYPE) != 0 ||
                buf_strp(out, off_name) != 0 || buf_uleb(out, bytes) != 0) {
                rc = -1;
                break;
            }
            for (size_t k = 0u; k < e->n_fields && rc == 0; k++) {
                const PoolField *f = &e->fields[k];
                uint32_t foff = member_name_str(st, f->name);
                if (foff == UINT32_MAX ||
                    buf_uleb(out, DWARF_ABBREV_MEMBER) != 0 ||
                    buf_strp(out, foff) != 0 ||
                    emit_member_ref(out, &patches, f->type) != 0 ||
                    buf_uleb(out, f->byte_offset) != 0) {
                    rc = -1;
                    break;
                }
            }
            if (rc == 0 && buf_u8(out, 0u) != 0) {
                rc = -1;
            }
            break;
        }
        case DWARF_TYPE_ARRAY: {
            uint64_t bytes = e->byte_size != 0u
                                 ? e->byte_size
                                 : (e->len > 0 ? 8u * (uint64_t)e->len : 8u);
            if (buf_uleb(out, DWARF_ABBREV_ARRAY_TYPE) != 0 ||
                emit_member_ref(out, &patches, e->elem) != 0 ||
                buf_uleb(out, bytes) != 0 || buf_uleb(out, 8u) != 0) {
                rc = -1;
                break;
            }
            if (e->len >= 0) {
                if (buf_uleb(out, DWARF_ABBREV_SUBRANGE) != 0 ||
                    buf_uleb(out, (uint64_t)e->len) != 0) {
                    rc = -1;
                    break;
                }
            } else if (buf_uleb(out, DWARF_ABBREV_SUBRANGE_EMPTY) != 0) {
                rc = -1;
                break;
            }
            if (rc == 0 && buf_u8(out, 0u) != 0) {
                rc = -1;
            }
            break;
        }
        case DWARF_TYPE_ENUM: {
            uint32_t off_name = pool_entry_str(st, e);
            if (off_name == UINT32_MAX) {
                rc = -1;
                break;
            }
            uint32_t abbrev = e->underlying != 0u
                                  ? DWARF_ABBREV_ENUM_TYPE
                                  : DWARF_ABBREV_ENUM_TYPE_NO_UNDER;
            if (buf_uleb(out, abbrev) != 0 || buf_strp(out, off_name) != 0 ||
                buf_uleb(out, 8u) != 0) {
                rc = -1;
                break;
            }
            if (e->underlying != 0u &&
                emit_member_ref(out, &patches, e->underlying) != 0) {
                rc = -1;
                break;
            }
            for (size_t k = 0u; k < e->n_values && rc == 0; k++) {
                const PoolValue *ev = &e->values[k];
                uint32_t evoff = member_name_str(st, ev->name);
                if (evoff == UINT32_MAX ||
                    buf_uleb(out, DWARF_ABBREV_ENUMERATOR) != 0 ||
                    buf_strp(out, evoff) != 0 ||
                    buf_sleb(out, ev->value) != 0) {
                    rc = -1;
                    break;
                }
            }
            if (rc == 0 && buf_u8(out, 0u) != 0) {
                rc = -1;
            }
            break;
        }
        case DWARF_TYPE_POINTER: {
            if (e->target != 0u) {
                if (buf_uleb(out, DWARF_ABBREV_POINTER_TYPE) != 0 ||
                    buf_uleb(out, 8u) != 0 ||
                    emit_member_ref(out, &patches, e->target) != 0) {
                    rc = -1;
                    break;
                }
            } else if (buf_uleb(out, DWARF_ABBREV_POINTER_TYPE_NO_TARGET) !=
                           0 ||
                       buf_uleb(out, 8u) != 0) {
                rc = -1;
                break;
            }
            break;
        }
        default: {
            uint32_t off_name = pool_entry_str(st, e);
            if (off_name == UINT32_MAX) {
                rc = -1;
                break;
            }
            uint8_t enc = e->scalar_encoding != 0u
                              ? e->scalar_encoding
                              : dwarf_type_encoding(e->kind);
            uint8_t siz = e->scalar_size != 0u
                              ? e->scalar_size
                              : dwarf_type_size(e->kind);
            if (buf_uleb(out, DWARF_ABBREV_BASE_TYPE) != 0 ||
                buf_strp(out, off_name) != 0 ||
                buf_u8(out, enc) != 0 ||
                buf_u8(out, siz) != 0) {
                rc = -1;
                break;
            }
            break;
        }
        }
    }
    for (size_t i = 0u; rc == 0 && i < patches.n; i++) {
        uint32_t target = patches.v[i].target;
        if (target == 0u || (size_t)target > n ||
            pool_offsets[target] == UINT32_MAX) {
            rc = -1;
            break;
        }
        buf_patch32(out, patches.v[i].off, pool_offsets[target]);
        if (out->oom) {
            rc = -1;
        }
    }
    if (patches.oom) {
        rc = -1;
    }
    patch_list_free(&patches);
    return rc;
}

static int emit_legacy_types(const StrTable *st, const DwarfTypeList *types,
                             Buf *out, size_t unit_start,
                             uint32_t *type_offsets)
{
    for (size_t i = 0u; i < types->n; i++) {
        const DwarfTypeEntry *te = &types->v[i];
        uint32_t off_name = 0u;
        if (strtable_offset(st, te->name, &off_name) != 0) {
            return -1;
        }
        size_t die_off = out->len;
        if (die_off - unit_start > UINT32_MAX) {
            return -1;
        }
        type_offsets[i] = (uint32_t)(die_off - unit_start);
        if (buf_uleb(out, DWARF_ABBREV_BASE_TYPE) != 0 ||
            buf_strp(out, off_name) != 0 ||
            buf_u8(out, dwarf_type_encoding(te->kind)) != 0 ||
            buf_u8(out, dwarf_type_size(te->kind)) != 0) {
            return -1;
        }
    }
    return 0;
}

static int emit_lex_blocks(Buf *out, const StrTable *st,
                           const TypeEmitCtx *ctx,
                           const DwarfLexBlock *blocks, size_t n_blocks,
                           uint32_t decl_file, uint32_t decl_line)
{
    for (size_t i = 0u; i < n_blocks; i++) {
        const DwarfLexBlock *b = &blocks[i];
        if (b == NULL || b->high_pc <= b->low_pc) {
            continue;
        }
        if (buf_uleb(out, DWARF_ABBREV_LEXICAL_BLOCK) != 0 ||
            buf_addr(out, b->low_pc) != 0 ||
            buf_u64(out, b->high_pc - b->low_pc) != 0) {
            return -1;
        }
        for (size_t k = 0u; k < b->n_vars; k++) {
            DwarfVarInfo var = b->vars[k];
            if (var.n_loc_ranges == 0u &&
                var.loc_low <= b->low_pc && var.loc_high >= b->high_pc) {
                /* Valid throughout the block: a plain expression is exact. */
                var.loc_low = 0u;
                var.loc_high = 0u;
            }
            if (emit_info_var(out, st, ctx, &var, decl_file,
                              decl_line, 0) != 0) {
                return -1;
            }
        }
        if (emit_lex_blocks(out, st, ctx, b->children, b->n_children,
                            decl_file, decl_line) != 0) {
            return -1;
        }
        if (buf_u8(out, 0u) != 0) {
            return -1;
        }
    }
    return 0;
}

static int build_info(const DwarfInfoModule *mod, const StrTable *st,
                      const DwarfTypeList *types, unsigned flags, Buf *out,
                      Buf *loc)
{
    int relocatable = (flags & (unsigned)DWARF_INFO_RELOCATABLE) != 0u;
    size_t unit_start = out->len;
    if (buf_u32(out, 0u) != 0) return -1; /* unit_length placeholder */
    if (buf_u16(out, 4u) != 0) return -1; /* DWARF version 4 */
    /* debug_abbrev_offset */
    if (buf_secoff(out, 0u, DWARF_RELOC_ABBREV) != 0) return -1;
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

    /* Compile-unit DIE (abbrev 1, or 20 without a PC range). */
    if (buf_uleb(out, relocatable ? DWARF_ABBREV_CU_NO_RANGE
                                  : DWARF_ABBREV_CU) != 0) {
        return -1;
    }
    if (buf_strp(out, off_producer) != 0) return -1;
    if (buf_u8(out, 0x0cu) != 0) return -1; /* DW_LANG_C99 */
    if (buf_strp(out, off_source) != 0) return -1;
    if (buf_strp(out, off_comp) != 0) return -1;
    if (!relocatable) {
        if (buf_u64(out, mod->text_low) != 0) return -1;
        uint64_t cu_len = mod->text_high > mod->text_low
                              ? mod->text_high - mod->text_low
                              : 0u;
        if (buf_u64(out, cu_len) != 0) return -1;
    }
    /* stmt_list = .debug_line+0 */
    if (buf_secoff(out, 0u, DWARF_RELOC_LINE) != 0) return -1;

    /* Emit deterministic type DIEs and record their CU-relative offsets. */
    size_t n_pool = dwarf_type_pool_count(mod->type_pool);
    uint32_t *pool_offsets = NULL;
    int rc = 0;
    if (n_pool > 0u) {
        pool_offsets = (uint32_t *)malloc((n_pool + 1u) * sizeof(uint32_t));
        if (pool_offsets == NULL) {
            return -1;
        }
        for (size_t i = 0u; i <= n_pool; i++) {
            pool_offsets[i] = UINT32_MAX;
        }
        if (emit_pool_types(mod, st, out, unit_start, pool_offsets) != 0) {
            rc = -1;
        }
    }
    uint32_t *type_offsets = NULL;
    if (rc == 0 && types->n > 0u) {
        type_offsets = (uint32_t *)malloc(types->n * sizeof(uint32_t));
        if (type_offsets == NULL) {
            rc = -1;
        } else if (emit_legacy_types(st, types, out, unit_start,
                                     type_offsets) != 0) {
            rc = -1;
        }
    }
    TypeEmitCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.pool = mod->type_pool;
    ctx.pool_offsets = pool_offsets;
    ctx.legacy = types;
    ctx.legacy_offsets = type_offsets;
    ctx.loc = (flags & (unsigned)DWARF_INFO_LOC_LISTS) != 0u ? loc : NULL;

    for (size_t i = 0u; rc == 0 && i < mod->n_funcs; i++) {
        const DwarfFuncInfo *f = &mod->funcs[i];
        if (f == NULL || f->high_pc <= f->low_pc) {
            continue;
        }
        const char *name = (f->name != NULL && f->name[0] != '\0')
                               ? f->name
                               : "?";
        uint32_t off_name = 0u;
        if (strtable_offset(st, name, &off_name) != 0) {
            rc = -1;
            break;
        }
        ctx.fn_low = f->low_pc;
        uint32_t decl_file = f->decl_file == 0u ? 1u : f->decl_file;
        uint32_t decl_line = f->decl_line == 0u ? 1u : f->decl_line;
        int has_ret = dwarf_type_is_emitted(&f->ret_type);
        uint32_t ret_off = 0u;
        if (has_ret && type_ctx_lookup(&ctx, &f->ret_type, &ret_off) != 0) {
            rc = -1;
            break;
        }
        if (buf_uleb(out, has_ret ? DWARF_ABBREV_SUBPROGRAM_TYPE
                                  : DWARF_ABBREV_SUBPROGRAM_NO_TYPE) != 0 ||
            buf_strp(out, off_name) != 0 ||
            buf_addr(out, f->low_pc) != 0 ||
            buf_u64(out, f->high_pc - f->low_pc) != 0 ||
            buf_uleb(out, decl_file) != 0 ||
            buf_uleb(out, decl_line) != 0) {
            rc = -1;
            break;
        }
        /* DW_AT_frame_base: DW_OP_call_frame_cfa (1-byte exprloc). */
        if (buf_uleb(out, 1u) != 0 || buf_u8(out, 0x9cu) != 0) {
            rc = -1;
            break;
        }
        if (has_ret && buf_u32(out, ret_off) != 0) {
            rc = -1;
            break;
        }
        for (size_t k = 0u; k < f->n_params; k++) {
            if (emit_info_var(out, st, &ctx, &f->params[k], decl_file,
                              decl_line, 1) != 0) {
                rc = -1;
                break;
            }
        }
        if (rc != 0) {
            break;
        }
        if (f->n_locals > 0u &&
            (f->blocks == NULL || f->n_blocks == 0u)) {
            if (buf_uleb(out, DWARF_ABBREV_LEXICAL_BLOCK) != 0 ||
                buf_addr(out, f->low_pc) != 0 ||
                buf_u64(out, f->high_pc - f->low_pc) != 0) {
                rc = -1;
                break;
            }
            for (size_t k = 0u; k < f->n_locals; k++) {
                if (emit_info_var(out, st, &ctx, &f->locals[k], decl_file,
                                  decl_line, 0) != 0) {
                    rc = -1;
                    break;
                }
            }
            if (rc != 0 || buf_u8(out, 0u) != 0) {
                rc = -1;
                break;
            }
        }
        if (f->blocks != NULL && f->n_blocks > 0u) {
            if (emit_lex_blocks(out, st, &ctx, f->blocks, f->n_blocks,
                                decl_file, decl_line) != 0) {
                rc = -1;
                break;
            }
        }
        if (buf_u8(out, 0u) != 0) { /* end subprogram children */
            rc = -1;
            break;
        }
    }
    free(type_offsets);
    free(pool_offsets);
    if (rc != 0) {
        return -1;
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

static int cfi_validate_func(const DwarfFuncInfo *f, DwarfArch arch)
{
    if (f == NULL || f->high_pc <= f->low_pc) {
        return 0;
    }
    if (f->body_pc < f->low_pc || f->body_pc > f->high_pc) {
        return -1;
    }
    uint64_t range = f->high_pc - f->low_pc;
    if (range < 4u) {
        return -1;
    }
    if (arch == DWARF_ARCH_X86_64) {
        if (f->body_pc > f->low_pc + 4u &&
            f->body_pc - (f->low_pc + 4u) > range - 4u) {
            return -1;
        }
        if (f->n_saved > 0u && f->saved_regs == NULL) {
            return -1;
        }
        for (size_t r = 0u; r < f->n_saved; r++) {
            if (f->saved_regs[r] >= 64u) {
                return -1;
            }
            uint64_t factored = f->saved_factored != NULL
                                    ? f->saved_factored[r]
                                    : (uint64_t)r + 3u;
            if (factored > (UINT64_MAX - 16u) / 8u) {
                return -1;
            }
        }
    } else if (arch == DWARF_ARCH_RISCV64) {
        /* RV64I prologue is addi sp,sp,-16; sd ra,8(sp); sd s0,0(sp);
         * mv s0,sp; [frame adjustment...] (16 bytes before body). */
        if (range < 16u || f->body_pc < f->low_pc + 16u ||
            f->body_pc - f->low_pc > range) {
            return -1;
        }
    } else {
        if (f->body_pc > f->low_pc + 4u &&
            f->body_pc - (f->low_pc + 4u) > range) {
            return -1;
        }
    }
    return 0;
}

static int cfi_emit_fde_ops(const DwarfFuncInfo *f, DwarfArch arch, Buf *out)
{
    if (cfi_validate_func(f, arch) != 0) {
        return -1;
    }
    if (arch == DWARF_ARCH_X86_64) {
        /* push %rbp; mov %rsp,%rbp; sub $imm,%rsp (optional). */
        if (cfi_advance(out, 1u) != 0) return -1;
        if (cfi_def_cfa_offset(out, 16u) != 0) return -1;
        if (cfi_offset(out, 6u, 2u) != 0) return -1; /* rbp at CFA-16 */
        if (cfi_advance(out, 3u) != 0) return -1;
        if (cfi_def_cfa_register(out, 6u) != 0) return -1;
        uint64_t body_delta = 0u;
        if (f->body_pc > f->low_pc + 4u) {
            body_delta = f->body_pc - (f->low_pc + 4u);
        }
        if (body_delta != 0u && cfi_advance(out, body_delta) != 0)
            return -1;
        /* Callee-saved registers are stored at CFA - 16 - 8*k. */
        for (size_t r = 0u; r < f->n_saved; r++) {
            uint64_t factored = f->saved_factored != NULL
                                    ? f->saved_factored[r]
                                    : (uint64_t)r + 3u;
            if (cfi_offset(out, f->saved_regs[r], factored) != 0) {
                return -1;
            }
        }
    } else if (arch == DWARF_ARCH_RISCV64) {
        /* addi sp,sp,-16 -> CFA = sp+16; save ra(x1) at CFA-8 and
         * s0(x8) at CFA-16.  After mv s0,sp at offset 12 (PC 16) the
         * stable body CFA is s0+16. */
        if (cfi_advance(out, 4u) != 0) return -1;
        if (cfi_def_cfa_offset(out, 16u) != 0) return -1;
        if (cfi_offset(out, 1u, 1u) != 0) return -1;
        if (cfi_offset(out, 8u, 2u) != 0) return -1;
        if (cfi_advance(out, 12u) != 0) return -1;
        if (cfi_def_cfa_register(out, 8u) != 0) return -1;
        uint64_t body_delta = 0u;
        if (f->body_pc > f->low_pc + 16u) {
            body_delta = f->body_pc - (f->low_pc + 16u);
        }
        if (body_delta != 0u && cfi_advance(out, body_delta) != 0)
            return -1;
    } else {
        /* stp x29,x30,[sp,#-16]!; then optional stack adjustment. */
        if (cfi_advance(out, 4u) != 0) return -1;
        if (cfi_def_cfa_offset(out, 16u) != 0) return -1;
        if (cfi_offset(out, 29u, 2u) != 0) return -1; /* x29 at CFA-16 */
        if (cfi_offset(out, 30u, 1u) != 0) return -1; /* x30 at CFA-8 */
        uint64_t body_delta = 0u;
        if (f->body_pc > f->low_pc + 4u) {
            body_delta = f->body_pc - (f->low_pc + 4u);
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
    return out->oom ? -1 : 0;
}

static int build_eh_frame(const DwarfInfoModule *mod, Buf *out)
{
    DwarfArch arch = mod->arch;
    uint8_t ra_reg = arch == DWARF_ARCH_X86_64
                         ? 16u
                         : (arch == DWARF_ARCH_RISCV64 ? 1u : 30u);
    size_t cie_start = out->len;

    /* CIE record. */
    if (buf_u32(out, 0u) != 0) return -1; /* length placeholder */
    if (buf_u32(out, 0u) != 0) return -1; /* CIE_id = 0 */
    if (buf_u8(out, 1u) != 0) return -1;  /* version 1 */
    if (buf_u8(out, 0u) != 0) return -1;  /* augmentation "" */
    if (buf_uleb(out, 1u) != 0) return -1; /* code alignment factor */
    if (buf_sleb(out, -8) != 0) return -1; /* data alignment factor */
    if (buf_u8(out, ra_reg) != 0) return -1;
    if (arch == DWARF_ARCH_X86_64) {
        /* CFA = rsp+8; return address at CFA-8. */
        if (cfi_def_cfa(out, 7u, 8u) != 0) return -1;
        if (cfi_offset(out, 16u, 1u) != 0) return -1;
    } else if (arch == DWARF_ARCH_RISCV64) {
        /* At entry CFA = sp+0; ra(x1) holds the return address. */
        if (cfi_def_cfa(out, 2u, 0u) != 0) return -1;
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
        if (buf_addr(out, f->low_pc) != 0) return -1;
        if (buf_u64(out, f->high_pc - f->low_pc) != 0) return -1;

        if (cfi_emit_fde_ops(f, arch, out) != 0) return -1;
        if (eh_finish_record(out, fde_start) != 0) return -1;
    }
    return out->oom ? -1 : 0;
}

/* ---------------------------------------------------------------------- */
/* Runtime backtrace metadata (`LBT1`)                                    */
/* ---------------------------------------------------------------------- */

#define BT_META_MAGIC 0x3154424cu /* "LBT1" little-endian */
#define BT_META_VERSION 1u
#define BT_META_HEADER_SIZE 32u
#define BT_META_ENTRY_SIZE 48u

int dwarf_bt_meta_build(const DwarfInfoModule *mod, DwarfBtMeta *out)
{
    if (out == NULL) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (mod == NULL || mod->funcs == NULL || mod->n_funcs == 0u) {
        /* Still emit an empty, self-describing header so the runtime can
         * distinguish "compiler metadata, zero functions" from no table. */
        Buf empty;
        memset(&empty, 0, sizeof empty);
        if (buf_u32(&empty, BT_META_MAGIC) != 0 ||
            buf_u16(&empty, BT_META_VERSION) != 0 ||
            buf_u16(&empty, 0u) != 0 ||
            buf_u32(&empty, 0u) != 0 ||
            buf_u32(&empty, 0u) != 0 ||
            buf_u32(&empty, 0u) != 0 ||
            buf_u32(&empty, 0u) != 0 ||
            buf_u64(&empty, 0u) != 0 || empty.oom) {
            buf_free(&empty);
            return -1;
        }
        buf_patch64(&empty, 24u, (uint64_t)empty.len);
        if (empty.oom) {
            buf_free(&empty);
            return -1;
        }
        out->data = empty.data;
        out->len = empty.len;
        return 0;
    }
    size_t n = 0u;
    for (size_t i = 0u; i < mod->n_funcs; i++) {
        if (mod->funcs[i].high_pc > mod->funcs[i].low_pc) {
            n++;
        }
    }
    Buf b;
    memset(&b, 0, sizeof b);
    if (buf_u32(&b, BT_META_MAGIC) != 0 ||
        buf_u16(&b, BT_META_VERSION) != 0 ||
        buf_u16(&b, 0u) != 0 ||
        buf_u32(&b, (uint32_t)n) != 0 ||
        buf_u32(&b, 0u) != 0 ||
        buf_u32(&b, 0u) != 0 || /* cie_off patched below */
        buf_u32(&b, 0u) != 0 || /* cie_len patched below */
        buf_u64(&b, 0u) != 0) {
        buf_free(&b);
        return -1;
    }
    uint32_t *reloc_offsets = NULL;
    size_t *func_indices = NULL;
    if (n > 0u) {
        reloc_offsets = (uint32_t *)calloc(n, sizeof(uint32_t));
        func_indices = (size_t *)calloc(n, sizeof(size_t));
        if (reloc_offsets == NULL || func_indices == NULL) {
            free(reloc_offsets);
            free(func_indices);
            buf_free(&b);
            return -1;
        }
    }
    for (size_t i = 0u; i < n; i++) {
        if (buf_u64(&b, 0u) != 0 ||      /* start (placeholder) */
            buf_u64(&b, 0u) != 0 ||      /* size */
            buf_u32(&b, 0u) != 0 ||      /* name_off */
            buf_u32(&b, 0u) != 0 ||      /* file_off */
            buf_u32(&b, 0u) != 0 ||      /* line */
            buf_u32(&b, 0u) != 0 ||      /* col */
            buf_u32(&b, 0u) != 0 ||      /* cfi_off */
            buf_u32(&b, 0u) != 0 ||      /* cfi_len */
            buf_u32(&b, 0u) != 0 ||
            buf_u32(&b, 0u) != 0) {
            goto fail;
        }
    }
    DwarfArch arch = mod->arch;
    size_t cie_off = b.len;
    if (arch == DWARF_ARCH_X86_64) {
        if (cfi_def_cfa(&b, 7u, 8u) != 0 ||
            cfi_offset(&b, 16u, 1u) != 0) {
            goto fail;
        }
    } else if (arch == DWARF_ARCH_RISCV64) {
        if (cfi_def_cfa(&b, 2u, 0u) != 0) {
            goto fail;
        }
    } else {
        if (cfi_def_cfa(&b, 31u, 0u) != 0) {
            goto fail;
        }
    }
    size_t cie_len = b.len - cie_off;
    uint32_t file_off = 0u;
    int have_file = 0;
    size_t k = 0u;
    for (size_t i = 0u; i < mod->n_funcs; i++) {
        const DwarfFuncInfo *f = &mod->funcs[i];
        if (f->high_pc <= f->low_pc) {
            continue;
        }
        size_t ent = BT_META_HEADER_SIZE + k * BT_META_ENTRY_SIZE;
        func_indices[k] = i;
        reloc_offsets[k] = (uint32_t)ent;
        uint64_t size = f->high_pc - f->low_pc;
        buf_patch64(&b, ent + 8u, size);
        size_t cfi_off = b.len;
        if (cfi_emit_fde_ops(f, arch, &b) != 0) {
            goto fail;
        }
        size_t cfi_len = b.len - cfi_off;
        if (cfi_off > UINT32_MAX || cfi_len > UINT32_MAX) {
            goto fail;
        }
        buf_patch32(&b, ent + 32u, (uint32_t)cfi_off);
        buf_patch32(&b, ent + 36u, (uint32_t)cfi_len);
        uint32_t line = f->decl_line == 0u ? 1u : f->decl_line;
        buf_patch32(&b, ent + 24u, line);
        buf_patch32(&b, ent + 28u, 1u);
        if (!have_file) {
            const char *src = mod->source_name == NULL ||
                              mod->source_name[0] == '\0'
                                  ? "input.lore"
                                  : mod->source_name;
            file_off = (uint32_t)b.len;
            if (buf_put(&b, src, strlen(src) + 1u) != 0) {
                goto fail;
            }
            have_file = 1;
        }
        buf_patch32(&b, ent + 20u, file_off);
        const char *nm = f->name == NULL || f->name[0] == '\0'
                             ? "?"
                             : f->name;
        uint32_t name_off = (uint32_t)b.len;
        if (buf_put(&b, nm, strlen(nm) + 1u) != 0) {
            goto fail;
        }
        buf_patch32(&b, ent + 16u, name_off);
        k++;
    }
    if (cie_off > UINT32_MAX || cie_len > UINT32_MAX) {
        goto fail;
    }
    buf_patch32(&b, 16u, (uint32_t)cie_off);
    buf_patch32(&b, 20u, (uint32_t)cie_len);
    buf_patch64(&b, 24u, (uint64_t)b.len);
    if (b.oom) {
        goto fail;
    }
    out->data = b.data;
    out->len = b.len;
    out->count = n;
    out->reloc_offsets = reloc_offsets;
    out->func_indices = func_indices;
    return 0;
fail:
    free(reloc_offsets);
    free(func_indices);
    buf_free(&b);
    return -1;
}

void dwarf_bt_meta_free(DwarfBtMeta *m)
{
    if (m == NULL) return;
    free(m->data);
    free(m->reloc_offsets);
    free(m->func_indices);
    memset(m, 0, sizeof(*m));
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

void dwarf_info_free_buffer(uint8_t *buf)
{
    free(buf);
}

static int type_is_pool_backed(const DwarfInfoModule *mod,
                               const DwarfType *t)
{
    if (mod->type_pool == NULL || t == NULL || t->type_index == 0u) {
        return 0;
    }
    return (size_t)t->type_index <= dwarf_type_pool_count(mod->type_pool);
}

static void collect_module_type(const DwarfInfoModule *mod,
                                DwarfTypeList *types, const DwarfType *t)
{
    if (type_is_pool_backed(mod, t) && dwarf_type_is_emitted(t)) {
        return; /* emitted from the type pool */
    }
    collect_var_type(types, t);
}

static void collect_block_types(const DwarfInfoModule *mod,
                                DwarfTypeList *types,
                                const DwarfLexBlock *blocks, size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        const DwarfLexBlock *b = &blocks[i];
        if (b == NULL) {
            continue;
        }
        for (size_t k = 0u; k < b->n_vars; k++) {
            collect_module_type(mod, types, &b->vars[k].type);
        }
        collect_block_types(mod, types, b->children, b->n_children);
    }
}

static int strtable_add_blocks(StrTable *st, const DwarfLexBlock *blocks,
                               size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        const DwarfLexBlock *b = &blocks[i];
        if (b == NULL) {
            continue;
        }
        for (size_t k = 0u; k < b->n_vars; k++) {
            if (strtable_add(st, b->vars[k].name) != 0) {
                return -1;
            }
        }
        if (strtable_add_blocks(st, b->children, b->n_children) != 0) {
            return -1;
        }
    }
    return 0;
}

void dwarf_info_images_free(DwarfInfoImages *images)
{
    if (images == NULL) {
        return;
    }
    free(images->info);
    free(images->abbrev);
    free(images->str);
    free(images->eh_frame);
    free(images->loc);
    free(images->info_relocs.v);
    free(images->eh_frame_relocs.v);
    free(images->loc_relocs.v);
    memset(images, 0, sizeof(*images));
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
    DwarfInfoImages images;
    if (dwarf_info_build_ex(mod, 0u, &images) != 0) {
        return -1;
    }
    /* flags == 0 produces neither .debug_loc nor relocation lists. */
    *out_info = images.info;
    *out_info_len = images.info_len;
    *out_abbrev = images.abbrev;
    *out_abbrev_len = images.abbrev_len;
    *out_str = images.str;
    *out_str_len = images.str_len;
    *out_eh_frame = images.eh_frame;
    *out_eh_frame_len = images.eh_frame_len;
    return 0;
}

int dwarf_info_build_ex(const DwarfInfoModule *mod, unsigned flags,
                        DwarfInfoImages *out)
{
    if (out == NULL) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (mod == NULL || (mod->n_funcs > 0u && mod->funcs == NULL)) {
        return -1;
    }
    if (!dwarf_arch_supported(mod->arch)) {
        return -1;
    }

    StrTable st;
    memset(&st, 0, sizeof(st));
    DwarfTypeList types;
    memset(&types, 0, sizeof(types));
    Buf info, abbrev, str, eh, loc;
    memset(&info, 0, sizeof(info));
    memset(&abbrev, 0, sizeof(abbrev));
    memset(&str, 0, sizeof(str));
    memset(&eh, 0, sizeof(eh));
    memset(&loc, 0, sizeof(loc));
    if ((flags & (unsigned)DWARF_INFO_RELOCATABLE) != 0u) {
        info.relocs = &out->info_relocs;
        eh.relocs = &out->eh_frame_relocs;
        loc.relocs = &out->loc_relocs;
    }
    int rc = 0;

    for (size_t i = 0u; i < mod->n_funcs; i++) {
        const DwarfFuncInfo *f = &mod->funcs[i];
        if (f == NULL || f->high_pc <= f->low_pc) {
            continue;
        }
        if (dwarf_type_is_emitted(&f->ret_type) &&
            !type_is_pool_backed(mod, &f->ret_type)) {
            if (type_list_add(&types, f->ret_type) != 0) rc = -1;
        }
        for (size_t k = 0u; rc == 0 && k < f->n_params; k++) {
            collect_module_type(mod, &types, &f->params[k].type);
        }
        for (size_t k = 0u; rc == 0 && k < f->n_locals; k++) {
            collect_module_type(mod, &types, &f->locals[k].type);
        }
        if (rc == 0) {
            collect_block_types(mod, &types, f->blocks, f->n_blocks);
        }
    }
    if (rc == 0 && types.oom) rc = -1;
    if (rc == 0) {
        type_list_sort_unique(&types);
    }

    if (strtable_add(&st, producer_for(mod->arch)) != 0) rc = -1;
    if (rc == 0 && strtable_add(&st, mod->source_name) != 0) rc = -1;
    if (rc == 0 && strtable_add(&st, mod->comp_dir) != 0) rc = -1;
    size_t pool_n = dwarf_type_pool_count(mod->type_pool);
    for (size_t i = 0u; rc == 0 && i < pool_n; i++) {
        const PoolEntry *e = &mod->type_pool->v[i];
        if (strtable_add(&st, pool_entry_name(e)) != 0) rc = -1;
        for (size_t k = 0u; rc == 0 && k < e->n_fields; k++) {
            if (strtable_add(&st, e->fields[k].name) != 0) rc = -1;
        }
        for (size_t k = 0u; rc == 0 && k < e->n_values; k++) {
            if (strtable_add(&st, e->values[k].name) != 0) rc = -1;
        }
    }
    for (size_t i = 0u; rc == 0 && i < types.n; i++) {
        if (strtable_add(&st, types.v[i].name) != 0) rc = -1;
    }
    for (size_t i = 0u; rc == 0 && i < mod->n_funcs; i++) {
        const DwarfFuncInfo *f = &mod->funcs[i];
        if (f == NULL || f->high_pc <= f->low_pc) {
            continue;
        }
        const char *fn_name = (f->name != NULL && f->name[0] != '\0')
                                  ? f->name
                                  : "?";
        if (strtable_add(&st, fn_name) != 0) rc = -1;
        for (size_t k = 0u; rc == 0 && k < f->n_params; k++) {
            if (strtable_add(&st, f->params[k].name) != 0) rc = -1;
        }
        for (size_t k = 0u; rc == 0 && k < f->n_locals; k++) {
            if (strtable_add(&st, f->locals[k].name) != 0) rc = -1;
        }
        if (rc == 0 && strtable_add_blocks(&st, f->blocks, f->n_blocks) != 0) {
            rc = -1;
        }
    }
    if (rc == 0 && strtable_finalize(&st, &str) != 0) rc = -1;
    if (rc == 0 && build_abbrev(&abbrev, flags) != 0) rc = -1;
    if (rc == 0 && build_info(mod, &st, &types, flags, &info, &loc) != 0)
        rc = -1;
    if (rc == 0 && build_eh_frame(mod, &eh) != 0) rc = -1;

    if (rc != 0 || info.oom || abbrev.oom || str.oom || eh.oom || loc.oom) {
        buf_free(&info);
        buf_free(&abbrev);
        buf_free(&str);
        buf_free(&eh);
        buf_free(&loc);
        strtable_free(&st);
        type_list_free(&types);
        dwarf_info_images_free(out);
        return -1;
    }

    out->info = info.data;
    out->info_len = info.len;
    out->abbrev = abbrev.data;
    out->abbrev_len = abbrev.len;
    out->str = str.data;
    out->str_len = str.len;
    out->eh_frame = eh.data;
    out->eh_frame_len = eh.len;
    out->loc = loc.data;
    out->loc_len = loc.len;
    strtable_free(&st);
    type_list_free(&types);
    return 0;
}

/* ---------------------------------------------------------------------- */
/* .eh_frame_hdr binary-search table                                      */
/* ---------------------------------------------------------------------- */

typedef struct {
    int64_t low;
    int64_t fde_addr;
} EhHdrEntry;

typedef struct {
    uint64_t off;
    uint8_t fde_enc;
} EhCieInfo;

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p)
{
    uint64_t v = 0u;
    for (size_t i = 0u; i < 8u; i++) {
        v |= (uint64_t)p[i] << (8u * i);
    }
    return v;
}

static int read_uleb(const uint8_t *p, size_t end, size_t *pos,
                     uint64_t *out)
{
    uint64_t v = 0u;
    unsigned shift = 0u;
    while (*pos < end) {
        uint8_t byte = p[(*pos)++];
        if (shift < 64u) {
            v |= (uint64_t)(byte & 0x7fu) << shift;
        } else if ((byte & 0x7fu) != 0u) {
            return -1;
        }
        shift += 7u;
        if ((byte & 0x80u) == 0u) {
            *out = v;
            return 0;
        }
    }
    return -1;
}

static int read_sleb(const uint8_t *p, size_t end, size_t *pos,
                     int64_t *out)
{
    uint64_t v = 0u;
    unsigned shift = 0u;
    while (*pos < end) {
        uint8_t byte = p[(*pos)++];
        if (shift < 64u) {
            v |= (uint64_t)(byte & 0x7fu) << shift;
        } else if ((byte & 0x7fu) != 0u &&
                   !(byte == 0x7fu && (v >> 63) != 0u)) {
            return -1;
        }
        shift += 7u;
        if ((byte & 0x80u) == 0u) {
            if (shift < 64u && (byte & 0x40u) != 0u) {
                v |= (~UINT64_C(0)) << shift;
            }
            *out = (int64_t)v;
            return 0;
        }
    }
    return -1;
}

int dwarf_line_collect_relocs(const uint8_t *line, size_t len,
                              DwarfRelocList *out)
{
    if (out == NULL || (line == NULL && len > 0u)) {
        return -1;
    }
    size_t unit = 0u;
    while (unit < len) {
        if (len - unit < 10u) {
            return -1;
        }
        uint32_t unit_len = read_u32_le(line + unit);
        if (unit_len < 6u || (size_t)unit_len > len - unit - 4u) {
            return -1; /* also rejects the 64-bit DWARF escape */
        }
        size_t end = unit + 4u + (size_t)unit_len;
        unsigned version =
            (unsigned)line[unit + 4u] | ((unsigned)line[unit + 5u] << 8);
        if (version < 2u || version > 4u) {
            return -1;
        }
        uint32_t header_len = read_u32_le(line + unit + 6u);
        size_t header = unit + 10u;
        if ((size_t)header_len > end - header) {
            return -1;
        }
        size_t pos = header + (size_t)header_len;
        /* opcode_base follows min_inst_length, (v4) max_ops_per_inst,
         * default_is_stmt, line_base and line_range. */
        size_t base_at = header + (version >= 4u ? 5u : 4u);
        if (base_at >= pos) {
            return -1;
        }
        unsigned opcode_base = line[base_at];
        if (opcode_base == 0u || (size_t)opcode_base > pos - base_at) {
            return -1;
        }
        const uint8_t *std_lens = line + base_at; /* indexed by opcode */
        while (pos < end) {
            unsigned op = line[pos++];
            uint64_t v = 0u;
            if (op >= opcode_base) {
                continue; /* special opcode: no operands */
            }
            if (op == 0u) { /* extended opcode */
                if (read_uleb(line, end, &pos, &v) != 0 || v == 0u ||
                    v > (uint64_t)(end - pos)) {
                    return -1;
                }
                if (line[pos] == 0x02u) { /* DW_LNE_set_address */
                    if (v != 9u ||
                        reloc_list_add(out, pos + 1u, 8u, DWARF_RELOC_TEXT,
                                       read_u64_le(line + pos + 1u)) != 0) {
                        return -1;
                    }
                }
                pos += (size_t)v;
            } else if (op == 9u) { /* DW_LNS_fixed_advance_pc: uhalf */
                if (end - pos < 2u) {
                    return -1;
                }
                pos += 2u;
            } else {
                for (unsigned k = 0u; k < std_lens[op]; k++) {
                    if (read_uleb(line, end, &pos, &v) != 0) {
                        return -1;
                    }
                }
            }
        }
        unit = end;
    }
    return 0;
}

/* Format part of a DW_EH_PE_* encoding.  Returns byte width for fixed-size
 * formats, 0 for ULEB/SLEB, or -1 for reserved/unsupported encodings. */
static int eh_enc_width(unsigned fmt)
{
    switch (fmt) {
    case 0x00u: return 8u; /* absptr */
    case 0x01u: return 0u; /* uleb128 */
    case 0x02u: return 2u;
    case 0x03u: return 4u;
    case 0x04u: return 8u;
    case 0x09u: return 0u; /* sleb128 */
    case 0x0au: return 2u;
    case 0x0bu: return 4u;
    case 0x0cu: return 8u;
    default: return -1;
    }
}

static int eh_enc_signed(unsigned fmt)
{
    return fmt == 0x09u || fmt == 0x0au || fmt == 0x0bu ||
           fmt == 0x0cu;
}

static int eh_enc_uleb(unsigned fmt)
{
    return fmt == 0x01u;
}

static int eh_read_encoded(const uint8_t *p, size_t end, size_t *pos,
                           uint8_t enc, int64_t field_vaddr,
                           int64_t *out)
{
    if ((enc & 0x80u) != 0u || enc == 0xffu) {
        return -1; /* indirect/omit not supported */
    }
    unsigned fmt = enc & 0x0fu;
    unsigned app = enc & 0x70u;
    if (app != 0x00u && app != 0x10u) {
        return -1; /* only absolute and PC-relative values are supported */
    }
    int width = eh_enc_width(fmt);
    if (width < 0) {
        return -1;
    }
    uint64_t raw = 0u;
    int64_t sval = 0;
    int is_signed = eh_enc_signed(fmt) || eh_enc_uleb(fmt);
    if (width == 0) {
        if (fmt == 0x01u) {
            if (read_uleb(p, end, pos, &raw) != 0 ||
                raw > (uint64_t)INT64_MAX) {
                return -1;
            }
            sval = (int64_t)raw;
        } else {
            if (read_sleb(p, end, pos, &sval) != 0) {
                return -1;
            }
            raw = (uint64_t)sval;
        }
    } else {
        if ((size_t)width > end - *pos) {
            return -1;
        }
        for (int i = 0; i < width; i++) {
            raw |= (uint64_t)p[*pos + (size_t)i] << (8u * (unsigned)i);
        }
        *pos += (size_t)width;
        if (is_signed && width < 8) {
            unsigned shift = (unsigned)(64 - 8 * width);
            int64_t tmp = 0;
            memcpy(&tmp, &raw, sizeof tmp);
            tmp = (tmp << shift) >> shift;
            sval = tmp;
        } else if (is_signed) {
            sval = (int64_t)raw;
        } else {
            if (raw > (uint64_t)INT64_MAX) {
                return -1;
            }
            sval = (int64_t)raw;
        }
    }
    (void)is_signed;
    if (app == 0x10u) {
        if ((sval > 0 && field_vaddr > INT64_MAX - sval) ||
            (sval < 0 && field_vaddr < INT64_MIN - sval)) {
            return -1;
        }
        *out = field_vaddr + sval;
    } else {
        *out = sval;
    }
    return 0;
}

static int eh_skip_encoded(const uint8_t *p, size_t end, size_t *pos,
                           uint8_t enc)
{
    unsigned fmt = enc & 0x0fu;
    if ((enc & 0x80u) != 0u && enc != 0xffu) {
        return -1;
    }
    int width = eh_enc_width(fmt);
    if (width < 0) {
        return -1;
    }
    if (width == 0) {
        uint64_t u = 0u;
        int64_t sv = 0;
        return fmt == 0x01u ? read_uleb(p, end, pos, &u)
                            : read_sleb(p, end, pos, &sv);
    }
    if ((size_t)width > end - *pos) {
        return -1;
    }
    *pos += (size_t)width;
    return 0;
}

static int eh_parse_cie(const uint8_t *eh, size_t eh_len, size_t off,
                        size_t end, EhCieInfo *out)
{
    size_t pos = off + 8u;
    if (pos >= end) {
        return -1;
    }
    unsigned version = eh[pos++];
    if (version != 1u && version != 3u) {
        return -1;
    }
    size_t aug_start = pos;
    while (pos < end && eh[pos] != 0u) {
        pos++;
    }
    if (pos >= end) {
        return -1;
    }
    const char *aug = (const char *)(eh + aug_start);
    size_t aug_len = pos - aug_start;
    pos++; /* NUL */
    if (aug_len > 0u && aug[0] != 'z') {
        return -1;
    }
    for (size_t i = 1u; i < aug_len; i++) {
        char c = aug[i];
        if (c != 'R' && c != 'L' && c != 'P' && c != 'S') {
            return -1;
        }
    }
    uint64_t code_align = 0u;
    int64_t data_align = 0;
    if (read_uleb(eh, end, &pos, &code_align) != 0 ||
        read_sleb(eh, end, &pos, &data_align) != 0) {
        return -1;
    }
    if (pos >= end) {
        return -1;
    }
    if (version == 1u) {
        pos++; /* return address register: one byte */
    } else {
        uint64_t ra = 0u;
        if (read_uleb(eh, end, &pos, &ra) != 0 || ra >= 64u) {
            return -1;
        }
    }
    uint8_t fde_enc = 0u; /* DW_EH_PE_absptr default */
    if (aug_len > 0u) {
        uint64_t alen = 0u;
        if (read_uleb(eh, end, &pos, &alen) != 0 ||
            (uint64_t)(end - pos) < alen) {
            return -1;
        }
        size_t aug_end = pos + (size_t)alen;
        for (size_t i = 1u; i < aug_len; i++) {
            char c = aug[i];
            if (c == 'R') {
                if (pos >= aug_end) {
                    return -1;
                }
                fde_enc = eh[pos++];
                if (eh_enc_width(fde_enc & 0x0fu) < 0 ||
                    (fde_enc & 0x80u) != 0u || fde_enc == 0xffu) {
                    return -1;
                }
            } else if (c == 'L') {
                if (pos >= aug_end) {
                    return -1;
                }
                pos++;
            } else if (c == 'P') {
                if (pos >= aug_end) {
                    return -1;
                }
                uint8_t penc = eh[pos++];
                if (eh_skip_encoded(eh, aug_end, &pos, penc) != 0) {
                    return -1;
                }
            } else if (c == 'S') {
                /* signal frame marker: no augmentation bytes */
            }
        }
        if (pos != aug_end) {
            return -1;
        }
    }
    (void)eh_len;
    out->off = (uint64_t)off;
    out->fde_enc = fde_enc;
    return 0;
}

static int eh_hdr_entry_cmp(const void *a, const void *b)
{
    const EhHdrEntry *ea = (const EhHdrEntry *)a;
    const EhHdrEntry *eb = (const EhHdrEntry *)b;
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

static int eh_s32_delta(int64_t target, int64_t base, uint32_t *out)
{
    if (target >= base) {
        uint64_t d = (uint64_t)target - (uint64_t)base;
        if (d > (uint64_t)INT32_MAX) {
            return -1;
        }
        *out = (uint32_t)d;
        return 0;
    }
    uint64_t d = (uint64_t)base - (uint64_t)target;
    if (d > (uint64_t)INT32_MAX + 1u) {
        return -1;
    }
    if (d == (uint64_t)INT32_MAX + 1u) {
        *out = (uint32_t)INT32_MIN;
        return 0;
    }
    *out = (uint32_t)(-(int32_t)d);
    return 0;
}

int dwarf_eh_frame_hdr_build(const uint8_t *eh_frame, size_t eh_frame_len,
                             uint64_t eh_frame_vaddr, uint64_t hdr_vaddr,
                             uint8_t **out_buf, size_t *out_len)
{
    if (out_buf == NULL || out_len == NULL) {
        return -1;
    }
    *out_buf = NULL;
    *out_len = 0u;
    if (eh_frame == NULL || eh_frame_len == 0u) {
        return -1;
    }

    EhHdrEntry *entries = NULL;
    size_t n_entries = 0u;
    size_t cap_entries = 0u;
    EhCieInfo *cies = NULL;
    size_t n_cies = 0u;
    size_t cap_cies = 0u;
    int malformed = 0;
    size_t off = 0u;
    while (off + 4u <= eh_frame_len && !malformed) {
        uint32_t length = read_u32_le(eh_frame + off);
        if (length == 0u) {
            break; /* terminator record */
        }
        if ((size_t)length > eh_frame_len - off - 4u || length < 4u) {
            malformed = 1;
            break;
        }
        size_t end = off + 4u + (size_t)length;
        uint32_t cie_id = read_u32_le(eh_frame + off + 4u);
        if (cie_id == 0u) {
            if (n_cies == cap_cies) {
                size_t nc = cap_cies == 0u ? 4u : cap_cies * 2u;
                EhCieInfo *grown =
                    (EhCieInfo *)realloc(cies, nc * sizeof(EhCieInfo));
                if (grown == NULL) {
                    malformed = 1;
                    break;
                }
                cies = grown;
                cap_cies = nc;
            }
            if (eh_parse_cie(eh_frame, eh_frame_len, off, end,
                             &cies[n_cies]) != 0) {
                malformed = 1;
                break;
            }
            n_cies++;
        } else {
            if (cie_id > off + 4u) {
                malformed = 1;
                break;
            }
            uint64_t cie_off = (uint64_t)(off + 4u) - (uint64_t)cie_id;
            const EhCieInfo *cie = NULL;
            for (size_t c = 0u; c < n_cies; c++) {
                if (cies[c].off == cie_off) {
                    cie = &cies[c];
                    break;
                }
            }
            if (cie == NULL) {
                malformed = 1;
                break;
            }
            size_t pos = off + 8u;
            int64_t field_vaddr =
                (int64_t)(eh_frame_vaddr + (uint64_t)(pos));
            int64_t low = 0;
            if (eh_read_encoded(eh_frame, end, &pos, cie->fde_enc,
                                field_vaddr, &low) != 0) {
                malformed = 1;
                break;
            }
            /* The address-range field uses the same format with relative
             * application bits cleared. */
            uint8_t range_enc = (uint8_t)(cie->fde_enc & 0x0fu);
            int64_t range = 0;
            if (eh_read_encoded(eh_frame, end, &pos, range_enc, 0,
                                &range) != 0 ||
                range < 0) {
                malformed = 1;
                break;
            }
            if (range > 0) {
                if (n_entries == cap_entries) {
                    size_t nc = cap_entries == 0u ? 8u : cap_entries * 2u;
                    EhHdrEntry *grown = (EhHdrEntry *)realloc(
                        entries, nc * sizeof(EhHdrEntry));
                    if (grown == NULL) {
                        malformed = 1;
                        break;
                    }
                    entries = grown;
                    cap_entries = nc;
                }
                entries[n_entries].low = low;
                entries[n_entries].fde_addr =
                    (int64_t)(eh_frame_vaddr + (uint64_t)off);
                n_entries++;
            }
        }
        off = end;
    }
    free(cies);
    if (malformed || n_entries > UINT32_MAX) {
        free(entries);
        return -1;
    }
    if (n_entries > 1u) {
        qsort(entries, n_entries, sizeof(EhHdrEntry), eh_hdr_entry_cmp);
    }

    Buf hdr;
    memset(&hdr, 0, sizeof(hdr));
    int rc = 0;
    if (buf_u8(&hdr, 1u) != 0 ||          /* version */
        buf_u8(&hdr, 0x1bu) != 0 ||       /* pcrel | sdata4 */
        buf_u8(&hdr, 0x03u) != 0 ||       /* udata4 */
        buf_u8(&hdr, 0x3bu) != 0) {       /* datarel | sdata4 */
        rc = -1;
    }
    uint32_t rel_ptr = 0u;
    if (rc == 0 &&
        eh_s32_delta((int64_t)eh_frame_vaddr, (int64_t)hdr_vaddr + 4,
                     &rel_ptr) != 0) {
        rc = -1;
    }
    if (rc == 0 && buf_u32(&hdr, rel_ptr) != 0) rc = -1;
    if (rc == 0 && buf_u32(&hdr, (uint32_t)n_entries) != 0) rc = -1;
    for (size_t i = 0u; rc == 0 && i < n_entries; i++) {
        uint32_t low_rel = 0u, fde_rel = 0u;
        if (eh_s32_delta(entries[i].low, (int64_t)hdr_vaddr, &low_rel) != 0 ||
            eh_s32_delta(entries[i].fde_addr, (int64_t)hdr_vaddr,
                         &fde_rel) != 0) {
            rc = -1;
            break;
        }
        if (buf_u32(&hdr, low_rel) != 0 ||
            buf_u32(&hdr, fde_rel) != 0) {
            rc = -1;
            break;
        }
    }
    free(entries);
    if (rc != 0 || hdr.oom) {
        buf_free(&hdr);
        return -1;
    }
    *out_buf = hdr.data;
    *out_len = hdr.len;
    return 0;
}
