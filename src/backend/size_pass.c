/*
 * size_pass.c — deterministic freestanding --min-size optimization pass.
 *
 * Implements the API documented in backend/size_pass.h.  No external
 * libraries, no host-specific behavior, no timestamps or pointer values.
 */
#include "backend/size_pass.h"

#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Small allocation / arithmetic helpers                                  */
/* ---------------------------------------------------------------------- */

/* Zero-count allocations return NULL by design: an empty table needs no
 * storage and zero output counts are valid empty results, not OOM.  A NULL
 * return therefore only signals failure when count > 0; every call site is
 * required to guard its allocation with a count check (or a `count > 0`
 * `if`) before treating NULL as SP_ERR_NOMEM / allocation failure. */
static void *sp_calloc(size_t count, size_t size)
{
    if (count == 0u || size == 0u) {
        return NULL;
    }
    if (count > SIZE_MAX / size) {
        return NULL;
    }
    return calloc(count, size);
}

static void *sp_malloc(size_t count, size_t size)
{
    if (count == 0u || size == 0u) {
        return NULL;
    }
    if (count > SIZE_MAX / size) {
        return NULL;
    }
    return malloc(count * size);
}

static int sp_add_size(size_t a, size_t b, size_t *out)
{
    if (b > SIZE_MAX - a) {
        return SP_ERR_TOO_LARGE;
    }
    *out = a + b;
    return SP_OK;
}

static int valid_alignment(uint32_t alignment)
{
    if (alignment == 0u) {
        return 1;
    }
    return (alignment & (alignment - 1u)) == 0u;
}

static uint32_t normalized_alignment(uint32_t alignment)
{
    return alignment == 0u ? 1u : alignment;
}

static int align_up_size(size_t value, uint32_t alignment, size_t *out)
{
    size_t align = (size_t)alignment;
    if (align <= 1u) {
        *out = value;
        return SP_OK;
    }
    if (!valid_alignment(alignment)) {
        return SP_ERR_INVALID;
    }
    size_t rem = value % align;
    if (rem == 0u) {
        *out = value;
        return SP_OK;
    }
    size_t pad = align - rem;
    if (pad > SIZE_MAX - value) {
        return SP_ERR_TOO_LARGE;
    }
    *out = value + pad;
    return SP_OK;
}

/* ---------------------------------------------------------------------- */
/* Relocation normalization and validation                                */
/* ---------------------------------------------------------------------- */

static size_t reloc_width(SpRelocKind kind)
{
    switch (kind) {
    case SP_RELOC_ABS64:
        return 8u;
    case SP_RELOC_ABS32:
    case SP_RELOC_PC32:
        return 4u;
    default:
        return 0u;
    }
}

static int reloc_qsort_cmp(const void *pa, const void *pb)
{
    const SpReloc *a = (const SpReloc *)pa;
    const SpReloc *b = (const SpReloc *)pb;
    if (a->offset < b->offset) {
        return -1;
    }
    if (a->offset > b->offset) {
        return 1;
    }
    if (a->kind != b->kind) {
        return (int)a->kind < (int)b->kind ? -1 : 1;
    }
    if (a->target_kind != b->target_kind) {
        return (int)a->target_kind < (int)b->target_kind ? -1 : 1;
    }
    if (a->target_index < b->target_index) {
        return -1;
    }
    if (a->target_index > b->target_index) {
        return 1;
    }
    if (a->addend < b->addend) {
        return -1;
    }
    if (a->addend > b->addend) {
        return 1;
    }
    return 0;
}

/* Validate, copy, sort by offset and overlap-check a relocation list.
 * On success *out_relocs is a malloc'd copy owned by the caller (or NULL
 * when count == 0), sorted by offset. */
static int normalize_relocs(const SpReloc *src, size_t count, size_t owner_size,
                            size_t function_count, size_t constant_count,
                            SpReloc **out_relocs, size_t *out_count)
{
    *out_relocs = NULL;
    *out_count = 0u;
    if (count == 0u) {
        return SP_OK;
    }
    if (src == NULL) {
        return SP_ERR_INVALID;
    }
    SpReloc *copy = (SpReloc *)sp_malloc(count, sizeof *copy);
    if (copy == NULL) {
        return SP_ERR_NOMEM;
    }
    for (size_t i = 0; i < count; i++) {
        const SpReloc *r = &src[i];
        size_t width = reloc_width(r->kind);
        if (width == 0u ||
            (r->target_kind != SP_TARGET_FUNCTION &&
             r->target_kind != SP_TARGET_CONSTANT)) {
            free(copy);
            return SP_ERR_INVALID;
        }
        if (r->offset > owner_size || width > owner_size - r->offset) {
            free(copy);
            return SP_ERR_RANGE;
        }
        if (r->target_kind == SP_TARGET_FUNCTION) {
            if ((size_t)r->target_index >= function_count) {
                free(copy);
                return SP_ERR_RANGE;
            }
        } else {
            if ((size_t)r->target_index >= constant_count) {
                free(copy);
                return SP_ERR_RANGE;
            }
        }
        copy[i] = *r;
    }
    qsort(copy, count, sizeof *copy, reloc_qsort_cmp);
    for (size_t i = 1u; i < count; i++) {
        size_t prev_width = reloc_width(copy[i - 1u].kind);
        if (copy[i].offset < copy[i - 1u].offset + prev_width) {
            free(copy);
            return SP_ERR_OVERLAP;
        }
    }
    *out_relocs = copy;
    *out_count = count;
    return SP_OK;
}

static int validate_input(const SpInput *in)
{
    if (in->section_count > (size_t)SP_NO_INDEX ||
        in->function_count > (size_t)SP_NO_INDEX ||
        in->constant_count > (size_t)SP_NO_INDEX ||
        in->symbol_count > (size_t)SP_NO_INDEX) {
        return SP_ERR_TOO_LARGE;
    }
    size_t item_count = 0u;
    int rc = sp_add_size(in->function_count, in->constant_count, &item_count);
    if (rc != SP_OK || item_count > (size_t)SP_NO_INDEX - 1u) {
        return SP_ERR_TOO_LARGE;
    }
    if (in->section_count > 0u && in->sections == NULL) {
        return SP_ERR_INVALID;
    }
    if (in->function_count > 0u && in->functions == NULL) {
        return SP_ERR_INVALID;
    }
    if (in->constant_count > 0u && in->constants == NULL) {
        return SP_ERR_INVALID;
    }
    if (in->symbol_count > 0u && in->symbols == NULL) {
        return SP_ERR_INVALID;
    }

    for (size_t i = 0; i < in->section_count; i++) {
        const SpSection *s = &in->sections[i];
        if (s->name == NULL || !valid_alignment(s->alignment) ||
            (s->flags & ~SP_SECTION_F_RETAIN) != 0u) {
            return SP_ERR_INVALID;
        }
        if (s->kind != SP_SECTION_CODE && s->kind != SP_SECTION_RODATA &&
            s->kind != SP_SECTION_DATA) {
            return SP_ERR_INVALID;
        }
    }

    for (size_t i = 0; i < in->function_count; i++) {
        const SpFunction *f = &in->functions[i];
        if (f->name == NULL || (size_t)f->section >= in->section_count ||
            !valid_alignment(f->alignment)) {
            return SP_ERR_INVALID;
        }
        if (in->sections[f->section].kind != SP_SECTION_CODE) {
            return SP_ERR_INVALID;
        }
        if (f->code_len > 0u && f->code == NULL) {
            return SP_ERR_INVALID;
        }
        if (f->reloc_count > 0u && f->relocs == NULL) {
            return SP_ERR_INVALID;
        }
        SpReloc *tmp = NULL;
        size_t tmp_count = 0u;
        rc = normalize_relocs(f->relocs, f->reloc_count, f->code_len,
                              in->function_count, in->constant_count, &tmp,
                              &tmp_count);
        free(tmp);
        if (rc != SP_OK) {
            return rc;
        }
    }

    for (size_t i = 0; i < in->constant_count; i++) {
        const SpConstant *c = &in->constants[i];
        if ((size_t)c->section >= in->section_count ||
            !valid_alignment(c->alignment)) {
            return SP_ERR_INVALID;
        }
        if (c->kind != SP_CONST_STRING && c->kind != SP_CONST_BLOB) {
            return SP_ERR_INVALID;
        }
        SpSectionKind sk = in->sections[c->section].kind;
        if (sk != SP_SECTION_RODATA && sk != SP_SECTION_DATA) {
            return SP_ERR_INVALID;
        }
        if (c->len > 0u && c->data == NULL) {
            return SP_ERR_INVALID;
        }
        if (c->reloc_count > 0u && c->relocs == NULL) {
            return SP_ERR_INVALID;
        }
        SpReloc *tmp = NULL;
        size_t tmp_count = 0u;
        rc = normalize_relocs(c->relocs, c->reloc_count, c->len,
                              in->function_count, in->constant_count, &tmp,
                              &tmp_count);
        free(tmp);
        if (rc != SP_OK) {
            return rc;
        }
    }

    for (size_t i = 0; i < in->symbol_count; i++) {
        const SpSymbol *sym = &in->symbols[i];
        if (sym->name == NULL ||
            (sym->flags & ~SP_SYMBOL_F_ROOT) != 0u) {
            return SP_ERR_INVALID;
        }
        if (sym->target_kind == SP_TARGET_FUNCTION) {
            if ((size_t)sym->target_index >= in->function_count) {
                return SP_ERR_RANGE;
            }
        } else if (sym->target_kind == SP_TARGET_CONSTANT) {
            if ((size_t)sym->target_index >= in->constant_count) {
                return SP_ERR_RANGE;
            }
        } else {
            return SP_ERR_INVALID;
        }
    }

    if (in->entry_function != SP_NO_INDEX &&
        (size_t)in->entry_function >= in->function_count) {
        return SP_ERR_RANGE;
    }
    return SP_OK;
}

/* ---------------------------------------------------------------------- */
/* Reachability (GC)                                                      */
/* ---------------------------------------------------------------------- */

typedef struct {
    uint8_t is_const;
    uint32_t index;
} WorkItem;

static int enqueue_item(uint8_t is_const, uint32_t index, uint8_t *live_func,
                        uint8_t *live_const, WorkItem *queue,
                        size_t capacity, size_t *tail)
{
    if (is_const != 0u) {
        if (live_const[index] != 0u) {
            return SP_OK;
        }
        live_const[index] = 1u;
    } else {
        if (live_func[index] != 0u) {
            return SP_OK;
        }
        live_func[index] = 1u;
    }
    if (*tail >= capacity) {
        return SP_ERR_TOO_LARGE;
    }
    queue[*tail].is_const = is_const;
    queue[*tail].index = index;
    (*tail)++;
    return SP_OK;
}

static int compute_liveness(const SpInput *in, uint8_t *live_func,
                            uint8_t *live_const, WorkItem *queue,
                            size_t capacity)
{
    size_t tail = 0u;
    int rc = SP_OK;

    if (in->entry_function != SP_NO_INDEX) {
        rc = enqueue_item(0u, in->entry_function, live_func, live_const,
                          queue, capacity, &tail);
        if (rc != SP_OK) {
            return rc;
        }
    }
    for (size_t i = 0; i < in->function_count; i++) {
        uint32_t sec = in->functions[i].section;
        if ((in->sections[sec].flags & SP_SECTION_F_RETAIN) != 0u) {
            rc = enqueue_item(0u, (uint32_t)i, live_func, live_const, queue,
                              capacity, &tail);
            if (rc != SP_OK) {
                return rc;
            }
        }
    }
    for (size_t i = 0; i < in->constant_count; i++) {
        uint32_t sec = in->constants[i].section;
        if ((in->sections[sec].flags & SP_SECTION_F_RETAIN) != 0u) {
            rc = enqueue_item(1u, (uint32_t)i, live_func, live_const, queue,
                              capacity, &tail);
            if (rc != SP_OK) {
                return rc;
            }
        }
    }
    for (size_t i = 0; i < in->symbol_count; i++) {
        const SpSymbol *sym = &in->symbols[i];
        if ((sym->flags & SP_SYMBOL_F_ROOT) == 0u) {
            continue;
        }
        if (sym->target_kind == SP_TARGET_FUNCTION) {
            rc = enqueue_item(0u, sym->target_index, live_func, live_const,
                              queue, capacity, &tail);
        } else {
            rc = enqueue_item(1u, sym->target_index, live_func, live_const,
                              queue, capacity, &tail);
        }
        if (rc != SP_OK) {
            return rc;
        }
    }

    size_t head = 0u;
    while (head < tail) {
        WorkItem w = queue[head];
        head++;
        if (w.is_const == 0u) {
            const SpFunction *f = &in->functions[w.index];
            for (size_t r = 0; r < f->reloc_count; r++) {
                const SpReloc *rel = &f->relocs[r];
                if (rel->target_kind == SP_TARGET_FUNCTION) {
                    rc = enqueue_item(0u, rel->target_index, live_func,
                                      live_const, queue, capacity, &tail);
                } else {
                    rc = enqueue_item(1u, rel->target_index, live_func,
                                      live_const, queue, capacity, &tail);
                }
                if (rc != SP_OK) {
                    return rc;
                }
            }
        } else {
            const SpConstant *c = &in->constants[w.index];
            for (size_t r = 0; r < c->reloc_count; r++) {
                const SpReloc *rel = &c->relocs[r];
                if (rel->target_kind == SP_TARGET_FUNCTION) {
                    rc = enqueue_item(0u, rel->target_index, live_func,
                                      live_const, queue, capacity, &tail);
                } else {
                    rc = enqueue_item(1u, rel->target_index, live_func,
                                      live_const, queue, capacity, &tail);
                }
                if (rc != SP_OK) {
                    return rc;
                }
            }
        }
    }
    return SP_OK;
}

/* ---------------------------------------------------------------------- */
/* Canonical item representation and deterministic sorting                */
/* ---------------------------------------------------------------------- */

typedef struct {
    uint8_t is_const;
    uint8_t const_kind;
    uint8_t section_kind;
    uint32_t input_index;
    const char *name;
    uint32_t input_section;
    const uint8_t *bytes;
    size_t size;
    uint32_t alignment;
    SpReloc *relocs; /* normalized copy, sorted by offset */
    size_t reloc_count;
} Item;

typedef struct {
    uint32_t rep_item;
    uint32_t alignment;
    uint32_t member_count;
    uint32_t out_index;
    uint64_t digest;
    uint8_t is_const;
} ClassInfo;

typedef int (*IdCompare)(const void *ctx, uint32_t a, uint32_t b);

/* Stable merge sort over uint32_t ids with a context comparator. */
static void merge_sort_rec(const void *ctx, IdCompare cmp, uint32_t *ids,
                           uint32_t *tmp, size_t lo, size_t hi)
{
    if (hi - lo < 2u) {
        return;
    }
    size_t mid = lo + (hi - lo) / 2u;
    merge_sort_rec(ctx, cmp, ids, tmp, lo, mid);
    merge_sort_rec(ctx, cmp, ids, tmp, mid, hi);
    size_t i = lo;
    size_t j = mid;
    size_t k = lo;
    while (i < mid && j < hi) {
        if (cmp(ctx, ids[i], ids[j]) <= 0) {
            tmp[k] = ids[i];
            i++;
        } else {
            tmp[k] = ids[j];
            j++;
        }
        k++;
    }
    while (i < mid) {
        tmp[k] = ids[i];
        i++;
        k++;
    }
    while (j < hi) {
        tmp[k] = ids[j];
        j++;
        k++;
    }
    for (size_t t = lo; t < hi; t++) {
        ids[t] = tmp[t];
    }
}

static int sort_u32_ids(const void *ctx, IdCompare cmp, uint32_t *ids,
                        size_t count)
{
    if (count < 2u) {
        return SP_OK;
    }
    uint32_t *tmp = (uint32_t *)sp_malloc(count, sizeof *tmp);
    if (tmp == NULL) {
        return SP_ERR_NOMEM;
    }
    merge_sort_rec(ctx, cmp, ids, tmp, 0u, count);
    free(tmp);
    return SP_OK;
}

/* Skeleton equivalence: item kind, bytes, relocation positions/kinds/addends
 * and target categories, but not target identity. */
typedef struct {
    const Item *items;
} SkeletonCtx;

static int cmp_reloc_skeleton(const SpReloc *a, const SpReloc *b)
{
    if (a->offset != b->offset) {
        return a->offset < b->offset ? -1 : 1;
    }
    if (a->kind != b->kind) {
        return (int)a->kind < (int)b->kind ? -1 : 1;
    }
    if (a->target_kind != b->target_kind) {
        return (int)a->target_kind < (int)b->target_kind ? -1 : 1;
    }
    if (a->addend != b->addend) {
        return a->addend < b->addend ? -1 : 1;
    }
    return 0;
}

static int cmp_item_skeleton(const void *vctx, uint32_t ia, uint32_t ib)
{
    const SkeletonCtx *ctx = (const SkeletonCtx *)vctx;
    const Item *a = &ctx->items[ia];
    const Item *b = &ctx->items[ib];
    if (a->is_const != b->is_const) {
        return a->is_const < b->is_const ? -1 : 1;
    }
    if (a->is_const != 0u && a->const_kind != b->const_kind) {
        return a->const_kind < b->const_kind ? -1 : 1;
    }
    if (a->section_kind != b->section_kind) {
        return a->section_kind < b->section_kind ? -1 : 1;
    }
    if (a->size != b->size) {
        return a->size < b->size ? -1 : 1;
    }
    if (a->size > 0u) {
        int m = memcmp(a->bytes, b->bytes, a->size);
        if (m != 0) {
            return m;
        }
    }
    if (a->reloc_count != b->reloc_count) {
        return a->reloc_count < b->reloc_count ? -1 : 1;
    }
    for (size_t i = 0; i < a->reloc_count; i++) {
        int c = cmp_reloc_skeleton(&a->relocs[i], &b->relocs[i]);
        if (c != 0) {
            return c;
        }
    }
    return 0;
}

/* Partition refinement: classes may only split, based on target classes. */
typedef struct {
    const Item *items;
    const uint32_t *cls;
    const uint32_t *func_item;
    const uint32_t *const_item;
} RefineCtx;

static uint32_t refine_target_item(const RefineCtx *ctx, const SpReloc *r)
{
    if (r->target_kind == SP_TARGET_FUNCTION) {
        return ctx->func_item[r->target_index];
    }
    return ctx->const_item[r->target_index];
}

static int cmp_item_refine(const void *vctx, uint32_t ia, uint32_t ib)
{
    const RefineCtx *ctx = (const RefineCtx *)vctx;
    uint32_t ca = ctx->cls[ia];
    uint32_t cb = ctx->cls[ib];
    if (ca != cb) {
        return ca < cb ? -1 : 1;
    }
    const Item *a = &ctx->items[ia];
    const Item *b = &ctx->items[ib];
    if (a->reloc_count != b->reloc_count) {
        return a->reloc_count < b->reloc_count ? -1 : 1;
    }
    for (size_t i = 0; i < a->reloc_count; i++) {
        uint32_t ta = refine_target_item(ctx, &a->relocs[i]);
        uint32_t tb = refine_target_item(ctx, &b->relocs[i]);
        if (ta == tb) {
            continue;
        }
        if (ta == SP_NO_INDEX) {
            return -1;
        }
        if (tb == SP_NO_INDEX) {
            return 1;
        }
        uint32_t xa = ctx->cls[ta];
        uint32_t xb = ctx->cls[tb];
        if (xa != xb) {
            return xa < xb ? -1 : 1;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Digest (FNV-1a 64) over the canonical ICF record                       */
/* ---------------------------------------------------------------------- */

static void digest_bytes(uint64_t *h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        *h ^= (uint64_t)p[i];
        *h *= UINT64_C(1099511628211);
    }
}

static void digest_u32(uint64_t *h, uint32_t v)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)(v & 0xffu);
    bytes[1] = (uint8_t)((v >> 8) & 0xffu);
    bytes[2] = (uint8_t)((v >> 16) & 0xffu);
    bytes[3] = (uint8_t)((v >> 24) & 0xffu);
    digest_bytes(h, bytes, sizeof bytes);
}

static void digest_u64(uint64_t *h, uint64_t v)
{
    uint8_t bytes[8];
    for (unsigned i = 0u; i < 8u; i++) {
        bytes[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    }
    digest_bytes(h, bytes, sizeof bytes);
}

static uint64_t compute_class_digest(const Item *it, const uint32_t *cls,
                                     const uint32_t *func_item,
                                     const uint32_t *const_item)
{
    uint64_t h = UINT64_C(14695981039346656037);
    digest_u32(&h, it->is_const != 0u ? 2u : 1u);
    if (it->is_const != 0u) {
        digest_u32(&h, (uint32_t)it->const_kind);
    }
    digest_u32(&h, (uint32_t)it->section_kind);
    digest_u64(&h, (uint64_t)it->size);
    if (it->size > 0u) {
        digest_bytes(&h, it->bytes, it->size);
    }
    digest_u64(&h, (uint64_t)it->reloc_count);
    for (size_t i = 0; i < it->reloc_count; i++) {
        const SpReloc *r = &it->relocs[i];
        digest_u64(&h, (uint64_t)r->offset);
        digest_u32(&h, (uint32_t)r->kind);
        digest_u32(&h, (uint32_t)r->target_kind);
        digest_u64(&h, (uint64_t)r->addend);
        uint32_t target_item;
        if (r->target_kind == SP_TARGET_FUNCTION) {
            target_item = func_item[r->target_index];
        } else {
            target_item = const_item[r->target_index];
        }
        digest_u32(&h, cls[target_item]);
    }
    return h;
}

/* ---------------------------------------------------------------------- */
/* Section and layout ordering                                            */
/* ---------------------------------------------------------------------- */

static int section_rank(SpSectionKind kind)
{
    switch (kind) {
    case SP_SECTION_CODE:
        return 0;
    case SP_SECTION_RODATA:
        return 1;
    case SP_SECTION_DATA:
        return 2;
    default:
        return 3;
    }
}

static int cmp_section_ids(const void *vctx, uint32_t a, uint32_t b)
{
    const SpSection *sections = (const SpSection *)vctx;
    int ra = section_rank(sections[a].kind);
    int rb = section_rank(sections[b].kind);
    if (ra != rb) {
        return ra < rb ? -1 : 1;
    }
    if (a != b) {
        return a < b ? -1 : 1;
    }
    return 0;
}

typedef struct {
    const Item *items;
    const ClassInfo *classes;
} LayoutCtx;

static int cmp_opt_name(const char *a, const char *b)
{
    const char *sa = a != NULL ? a : "";
    const char *sb = b != NULL ? b : "";
    return strcmp(sa, sb);
}

/* Stable deterministic item order: (size, name, input index, class id). */
static int cmp_layout_class(const void *vctx, uint32_t ca, uint32_t cb)
{
    const LayoutCtx *ctx = (const LayoutCtx *)vctx;
    const Item *a = &ctx->items[ctx->classes[ca].rep_item];
    const Item *b = &ctx->items[ctx->classes[cb].rep_item];
    if (a->size != b->size) {
        return a->size < b->size ? -1 : 1;
    }
    int name_cmp = cmp_opt_name(a->name, b->name);
    if (name_cmp != 0) {
        return name_cmp;
    }
    if (a->input_index != b->input_index) {
        return a->input_index < b->input_index ? -1 : 1;
    }
    if (ca != cb) {
        return ca < cb ? -1 : 1;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

void size_pass_result_init(SpResult *result)
{
    if (result == NULL) {
        return;
    }
    memset(result, 0, sizeof *result);
    result->image_alignment = 1u;
    result->entry_output_function = SP_NO_INDEX;
}

void size_pass_result_free(SpResult *result)
{
    if (result == NULL) {
        return;
    }
    if (result->functions != NULL) {
        for (size_t i = 0; i < result->function_count; i++) {
            free(result->functions[i].relocs);
        }
        free(result->functions);
    }
    if (result->constants != NULL) {
        for (size_t i = 0; i < result->constant_count; i++) {
            free(result->constants[i].relocs);
        }
        free(result->constants);
    }
    free(result->sections);
    free(result->function_aliases);
    free(result->constant_aliases);
    free(result->symbols);
    size_pass_result_init(result);
}

int size_pass_run(const SpInput *input, SpResult *out)
{
    if (out == NULL) {
        return SP_ERR_INVALID;
    }
    size_pass_result_init(out);
    if (input == NULL) {
        return SP_ERR_INVALID;
    }
    int rc = validate_input(input);
    if (rc != SP_OK) {
        return rc;
    }

    uint8_t *live_func = NULL;
    uint8_t *live_const = NULL;
    WorkItem *queue = NULL;
    uint32_t *func_item = NULL;
    uint32_t *const_item = NULL;
    Item *items = NULL;
    uint32_t *order = NULL;
    uint32_t *cls = NULL;
    uint32_t *next_cls = NULL;
    ClassInfo *classes = NULL;
    uint8_t *sec_keep = NULL;
    uint32_t *sec_out = NULL;
    uint32_t *kept = NULL;
    size_t *sec_counts = NULL;
    size_t *sec_offsets = NULL;
    size_t *sec_pos = NULL;
    uint32_t *sec_classes = NULL;

    size_t live_total = 0u;
    size_t class_count = 0u;
    size_t live_func_count = 0u;
    size_t live_const_count = 0u;
    size_t input_code_bytes = 0u;
    size_t input_data_bytes = 0u;
    size_t live_code_bytes = 0u;
    size_t live_data_bytes = 0u;
    size_t output_code_bytes = 0u;
    size_t output_rodata_bytes = 0u;
    size_t output_data_bytes = 0u;
    size_t output_payload_bytes = 0u;
    size_t input_item_bytes = 0u;
    size_t live_item_bytes = 0u;
    size_t dead_bytes = 0u;
    size_t icf_saved_bytes = 0u;
    size_t merged_saved_bytes = 0u;
    size_t gross_saved_bytes = 0u;
    size_t total_input_items = 0u;
    rc = sp_add_size(input->function_count, input->constant_count,
                     &total_input_items);
    if (rc != SP_OK) {
        goto cleanup;
    }

    /* Input byte totals (all input items, before GC). */
    for (size_t i = 0; i < input->function_count; i++) {
        rc = sp_add_size(input_code_bytes, input->functions[i].code_len,
                         &input_code_bytes);
        if (rc != SP_OK) {
            goto cleanup;
        }
    }
    for (size_t i = 0; i < input->constant_count; i++) {
        rc = sp_add_size(input_data_bytes, input->constants[i].len,
                         &input_data_bytes);
        if (rc != SP_OK) {
            goto cleanup;
        }
    }
    rc = sp_add_size(input_code_bytes, input_data_bytes, &input_item_bytes);
    if (rc != SP_OK) {
        goto cleanup;
    }

    /* Liveness bitmaps and work queue. */
    if (input->function_count > 0u) {
        live_func = (uint8_t *)sp_calloc(input->function_count, sizeof *live_func);
        if (live_func == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
    }
    if (input->constant_count > 0u) {
        live_const = (uint8_t *)sp_calloc(input->constant_count,
                                          sizeof *live_const);
        if (live_const == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
    }
    if (total_input_items > 0u) {
        queue = (WorkItem *)sp_calloc(total_input_items, sizeof *queue);
        if (queue == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
    }
    rc = compute_liveness(input, live_func, live_const, queue,
                          total_input_items);
    if (rc != SP_OK) {
        goto cleanup;
    }

    for (size_t i = 0; i < input->function_count; i++) {
        if (live_func[i] != 0u) {
            live_func_count++;
        }
    }
    for (size_t i = 0; i < input->constant_count; i++) {
        if (live_const[i] != 0u) {
            live_const_count++;
        }
    }
    rc = sp_add_size(live_func_count, live_const_count, &live_total);
    if (rc != SP_OK) {
        goto cleanup;
    }

    /* Input index -> internal item id maps. */
    if (input->function_count > 0u) {
        func_item = (uint32_t *)sp_malloc(input->function_count,
                                          sizeof *func_item);
        if (func_item == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        for (size_t i = 0; i < input->function_count; i++) {
            func_item[i] = SP_NO_INDEX;
        }
    }
    if (input->constant_count > 0u) {
        const_item = (uint32_t *)sp_malloc(input->constant_count,
                                           sizeof *const_item);
        if (const_item == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        for (size_t i = 0; i < input->constant_count; i++) {
            const_item[i] = SP_NO_INDEX;
        }
    }
    if (live_total > 0u) {
        items = (Item *)sp_calloc(live_total, sizeof *items);
        if (items == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
    }

    size_t item_idx = 0u;
    for (size_t i = 0; i < input->function_count; i++) {
        if (live_func[i] == 0u) {
            continue;
        }
        const SpFunction *f = &input->functions[i];
        Item *it = &items[item_idx];
        it->is_const = 0u;
        it->const_kind = 0u;
        it->section_kind = (uint8_t)input->sections[f->section].kind;
        it->input_index = (uint32_t)i;
        it->name = f->name;
        it->input_section = f->section;
        it->bytes = f->code;
        it->size = f->code_len;
        it->alignment = normalized_alignment(f->alignment);
        rc = normalize_relocs(f->relocs, f->reloc_count, f->code_len,
                              input->function_count, input->constant_count,
                              &it->relocs, &it->reloc_count);
        if (rc != SP_OK) {
            goto cleanup;
        }
        rc = sp_add_size(live_code_bytes, f->code_len, &live_code_bytes);
        if (rc != SP_OK) {
            goto cleanup;
        }
        func_item[i] = (uint32_t)item_idx;
        item_idx++;
    }
    for (size_t i = 0; i < input->constant_count; i++) {
        if (live_const[i] == 0u) {
            continue;
        }
        const SpConstant *c = &input->constants[i];
        Item *it = &items[item_idx];
        it->is_const = 1u;
        it->const_kind = (uint8_t)c->kind;
        it->section_kind = (uint8_t)input->sections[c->section].kind;
        it->input_index = (uint32_t)i;
        it->name = c->name;
        it->input_section = c->section;
        it->bytes = c->data;
        it->size = c->len;
        it->alignment = normalized_alignment(c->alignment);
        rc = normalize_relocs(c->relocs, c->reloc_count, c->len,
                              input->function_count, input->constant_count,
                              &it->relocs, &it->reloc_count);
        if (rc != SP_OK) {
            goto cleanup;
        }
        rc = sp_add_size(live_data_bytes, c->len, &live_data_bytes);
        if (rc != SP_OK) {
            goto cleanup;
        }
        const_item[i] = (uint32_t)item_idx;
        item_idx++;
    }
    if (item_idx != live_total) {
        rc = SP_ERR_INVALID;
        goto cleanup;
    }
    rc = sp_add_size(live_code_bytes, live_data_bytes, &live_item_bytes);
    if (rc != SP_OK) {
        goto cleanup;
    }

    /* Partition refinement for ICF / constant merging. */
    if (live_total > 0u) {
        order = (uint32_t *)sp_malloc(live_total, sizeof *order);
        cls = (uint32_t *)sp_calloc(live_total, sizeof *cls);
        next_cls = (uint32_t *)sp_calloc(live_total, sizeof *next_cls);
        if (order == NULL || cls == NULL || next_cls == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        for (size_t i = 0; i < live_total; i++) {
            order[i] = (uint32_t)i;
        }
        SkeletonCtx skctx = { items };
        rc = sort_u32_ids(&skctx, cmp_item_skeleton, order, live_total);
        if (rc != SP_OK) {
            goto cleanup;
        }
        uint32_t next_id = 0u;
        cls[order[0]] = 0u;
        for (size_t pos = 1u; pos < live_total; pos++) {
            if (cmp_item_skeleton(&skctx, order[pos - 1u], order[pos]) != 0) {
                next_id++;
            }
            cls[order[pos]] = next_id;
        }
        class_count = (size_t)next_id + 1u;

        while (class_count < live_total) {
            RefineCtx rctx = { items, cls, func_item, const_item };
            rc = sort_u32_ids(&rctx, cmp_item_refine, order, live_total);
            if (rc != SP_OK) {
                goto cleanup;
            }
            uint32_t new_id = 0u;
            next_cls[order[0]] = 0u;
            for (size_t pos = 1u; pos < live_total; pos++) {
                if (cmp_item_refine(&rctx, order[pos - 1u], order[pos]) != 0) {
                    new_id++;
                }
                next_cls[order[pos]] = new_id;
            }
            size_t new_count = (size_t)new_id + 1u;
            memcpy(cls, next_cls, live_total * sizeof *cls);
            if (new_count == class_count) {
                break;
            }
            class_count = new_count;
        }

        classes = (ClassInfo *)sp_calloc(class_count, sizeof *classes);
        if (classes == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        for (size_t c = 0; c < class_count; c++) {
            classes[c].rep_item = SP_NO_INDEX;
            classes[c].alignment = 1u;
            classes[c].out_index = SP_NO_INDEX;
        }
        for (size_t id = 0; id < live_total; id++) {
            ClassInfo *ci = &classes[cls[id]];
            const Item *it = &items[id];
            if (ci->rep_item == SP_NO_INDEX ||
                it->input_index < items[ci->rep_item].input_index) {
                ci->rep_item = (uint32_t)id;
            }
            if (it->alignment > ci->alignment) {
                ci->alignment = it->alignment;
            }
            if (ci->member_count == 0u) {
                ci->is_const = it->is_const;
            }
            ci->member_count++;
        }
        for (size_t c = 0; c < class_count; c++) {
            const Item *rep = &items[classes[c].rep_item];
            classes[c].digest = compute_class_digest(rep, cls, func_item,
                                                     const_item);
        }
    } else {
        classes = NULL;
    }

    /* Determine which input sections survive: a retained section or the
     * section of at least one output representative. */
    size_t out_sec_count = 0u;
    if (input->section_count > 0u) {
        sec_keep = (uint8_t *)sp_calloc(input->section_count, sizeof *sec_keep);
        kept = (uint32_t *)sp_malloc(input->section_count, sizeof *kept);
        sec_out = (uint32_t *)sp_malloc(input->section_count, sizeof *sec_out);
        if (sec_keep == NULL || kept == NULL || sec_out == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        for (size_t s = 0; s < input->section_count; s++) {
            if ((input->sections[s].flags & SP_SECTION_F_RETAIN) != 0u) {
                sec_keep[s] = 1u;
            }
            sec_out[s] = SP_NO_INDEX;
        }
        for (size_t c = 0; c < class_count; c++) {
            uint32_t rep_sec = items[classes[c].rep_item].input_section;
            sec_keep[rep_sec] = 1u;
        }
        for (size_t s = 0; s < input->section_count; s++) {
            if (sec_keep[s] != 0u) {
                kept[out_sec_count] = (uint32_t)s;
                out_sec_count++;
            }
        }
        rc = sort_u32_ids(input->sections, cmp_section_ids, kept,
                          out_sec_count);
        if (rc != SP_OK) {
            goto cleanup;
        }
        /* Zero surviving sections is a valid empty result, not OOM. */
        if (out_sec_count > 0u) {
            out->sections = (SpOutputSection *)sp_calloc(
                out_sec_count, sizeof *out->sections);
            if (out->sections == NULL) {
                rc = SP_ERR_NOMEM;
                goto cleanup;
            }
        }
        out->section_count = out_sec_count;
        for (size_t j = 0; j < out_sec_count; j++) {
            uint32_t s = kept[j];
            SpOutputSection *os = &out->sections[j];
            os->input_index = s;
            os->name = input->sections[s].name;
            os->kind = input->sections[s].kind;
            os->alignment = normalized_alignment(input->sections[s].alignment);
            os->flags = input->sections[s].flags;
            sec_out[s] = (uint32_t)j;
        }
        for (size_t c = 0; c < class_count; c++) {
            uint32_t rep_sec = items[classes[c].rep_item].input_section;
            uint32_t oi = sec_out[rep_sec];
            if (oi == SP_NO_INDEX) {
                rc = SP_ERR_INVALID;
                goto cleanup;
            }
            if (classes[c].alignment > out->sections[oi].alignment) {
                out->sections[oi].alignment = classes[c].alignment;
            }
        }
    }

    /* Group classes by output section and sort each section's items. */
    if (out_sec_count > 0u) {
        sec_counts = (size_t *)sp_calloc(out_sec_count, sizeof *sec_counts);
        sec_offsets = (size_t *)sp_calloc(out_sec_count + 1u,
                                          sizeof *sec_offsets);
        sec_pos = (size_t *)sp_calloc(out_sec_count, sizeof *sec_pos);
        if (sec_counts == NULL || sec_offsets == NULL || sec_pos == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
    }
    if (class_count > 0u) {
        sec_classes = (uint32_t *)sp_malloc(class_count,
                                            sizeof *sec_classes);
        if (sec_classes == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
    }
    if (class_count > 0u && (sec_out == NULL || out_sec_count == 0u)) {
        rc = SP_ERR_INVALID;
        goto cleanup;
    }
    /* Zero output sections/items is a valid empty result: skip all
     * sec_offsets/sec_counts/sec_pos accesses when nothing survived. */
    if (out_sec_count > 0u) {
        for (size_t c = 0; c < class_count; c++) {
            uint32_t rep_sec = items[classes[c].rep_item].input_section;
            uint32_t oi = sec_out[rep_sec];
            if (oi >= out_sec_count) {
                rc = SP_ERR_INVALID;
                goto cleanup;
            }
            sec_counts[oi]++;
        }
        sec_offsets[0] = 0u;
        for (size_t i = 0; i < out_sec_count; i++) {
            rc = sp_add_size(sec_offsets[i], sec_counts[i],
                             &sec_offsets[i + 1u]);
            if (rc != SP_OK) {
                goto cleanup;
            }
        }
        for (size_t c = 0; c < class_count; c++) {
            uint32_t rep_sec = items[classes[c].rep_item].input_section;
            uint32_t oi = sec_out[rep_sec];
            size_t pos = sec_offsets[oi] + sec_pos[oi];
            sec_pos[oi]++;
            sec_classes[pos] = (uint32_t)c;
        }
    }
    LayoutCtx layout_ctx = { items, classes };
    for (size_t i = 0; i < out_sec_count; i++) {
        if (sec_counts[i] > 1u) {
            rc = sort_u32_ids(&layout_ctx, cmp_layout_class,
                              sec_classes + sec_offsets[i], sec_counts[i]);
            if (rc != SP_OK) {
                goto cleanup;
            }
        }
    }

    size_t out_func_count = 0u;
    size_t out_const_count = 0u;
    for (size_t c = 0; c < class_count; c++) {
        if (classes[c].is_const != 0u) {
            out_const_count++;
        } else {
            out_func_count++;
        }
    }
    if (out_func_count > 0u) {
        out->functions = (SpOutputFunction *)sp_calloc(out_func_count,
                                                       sizeof *out->functions);
        if (out->functions == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
    }
    if (out_const_count > 0u) {
        out->constants = (SpOutputConstant *)sp_calloc(out_const_count,
                                                       sizeof *out->constants);
        if (out->constants == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
    }

    /* Packed layout: sections in sorted order, items sorted inside each. */
    size_t cursor = 0u;
    uint32_t max_align = 1u;
    for (size_t si = 0; si < out_sec_count; si++) {
        SpOutputSection *os = &out->sections[si];
        size_t aligned = 0u;
        rc = align_up_size(cursor, os->alignment, &aligned);
        if (rc != SP_OK) {
            goto cleanup;
        }
        cursor = aligned;
        os->offset = cursor;
        for (size_t pos = sec_offsets[si]; pos < sec_offsets[si + 1u];
             pos++) {
            uint32_t c = sec_classes[pos];
            const Item *rep = &items[classes[c].rep_item];
            rc = align_up_size(cursor, classes[c].alignment, &aligned);
            if (rc != SP_OK) {
                goto cleanup;
            }
            size_t pad = aligned - cursor;
            cursor = aligned;
            rc = sp_add_size(os->padding_bytes, pad, &os->padding_bytes);
            if (rc != SP_OK) {
                goto cleanup;
            }
            size_t sec_off = cursor - os->offset;
            size_t img_off = cursor;
            if (classes[c].is_const == 0u) {
                size_t idx = out->function_count;
                SpOutputFunction *of = &out->functions[idx];
                of->input_index = rep->input_index;
                of->name = rep->name;
                of->input_section = rep->input_section;
                of->output_section = (uint32_t)si;
                of->offset = sec_off;
                of->image_offset = img_off;
                of->size = rep->size;
                of->alignment = classes[c].alignment;
                of->relocs = NULL;
                of->reloc_count = rep->reloc_count;
                of->digest = classes[c].digest;
                of->alias_count = classes[c].member_count;
                classes[c].out_index = (uint32_t)idx;
                out->function_count++;
                os->function_count++;
            } else {
                size_t idx = out->constant_count;
                SpOutputConstant *oc = &out->constants[idx];
                oc->input_index = rep->input_index;
                oc->name = rep->name;
                oc->input_section = rep->input_section;
                oc->output_section = (uint32_t)si;
                oc->offset = sec_off;
                oc->image_offset = img_off;
                oc->size = rep->size;
                oc->alignment = classes[c].alignment;
                oc->kind = (SpConstantKind)rep->const_kind;
                oc->relocs = NULL;
                oc->reloc_count = rep->reloc_count;
                oc->digest = classes[c].digest;
                oc->alias_count = classes[c].member_count;
                classes[c].out_index = (uint32_t)idx;
                out->constant_count++;
                os->constant_count++;
            }
            rc = sp_add_size(os->payload_bytes, rep->size,
                             &os->payload_bytes);
            if (rc != SP_OK) {
                goto cleanup;
            }
            rc = sp_add_size(cursor, rep->size, &cursor);
            if (rc != SP_OK) {
                goto cleanup;
            }
        }
        os->size = cursor - os->offset;
        if (os->alignment > max_align) {
            max_align = os->alignment;
        }
    }
    out->image_size = cursor;
    out->image_alignment = max_align;

    /* Materialize remapped relocation lists on output items. */
    for (size_t i = 0; i < out->function_count; i++) {
        SpOutputFunction *of = &out->functions[i];
        uint32_t item_id = func_item[of->input_index];
        if (item_id == SP_NO_INDEX) {
            rc = SP_ERR_INVALID;
            goto cleanup;
        }
        const Item *rep = &items[item_id];
        if (rep->reloc_count == 0u) {
            continue;
        }
        SpReloc *remapped = (SpReloc *)sp_malloc(rep->reloc_count,
                                                 sizeof *remapped);
        if (remapped == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        for (size_t r = 0; r < rep->reloc_count; r++) {
            const SpReloc *src = &rep->relocs[r];
            uint32_t tid = src->target_kind == SP_TARGET_FUNCTION
                               ? func_item[src->target_index]
                               : const_item[src->target_index];
            if (tid == SP_NO_INDEX) {
                free(remapped);
                rc = SP_ERR_INVALID;
                goto cleanup;
            }
            uint32_t tclass = cls[tid];
            uint32_t out_target = classes[tclass].out_index;
            if (out_target == SP_NO_INDEX) {
                free(remapped);
                rc = SP_ERR_INVALID;
                goto cleanup;
            }
            remapped[r].offset = src->offset;
            remapped[r].kind = src->kind;
            remapped[r].target_kind = src->target_kind;
            remapped[r].target_index = out_target;
            remapped[r].addend = src->addend;
        }
        of->relocs = remapped;
    }
    for (size_t i = 0; i < out->constant_count; i++) {
        SpOutputConstant *oc = &out->constants[i];
        uint32_t item_id = const_item[oc->input_index];
        if (item_id == SP_NO_INDEX) {
            rc = SP_ERR_INVALID;
            goto cleanup;
        }
        const Item *rep = &items[item_id];
        if (rep->reloc_count == 0u) {
            continue;
        }
        SpReloc *remapped = (SpReloc *)sp_malloc(rep->reloc_count,
                                                 sizeof *remapped);
        if (remapped == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        for (size_t r = 0; r < rep->reloc_count; r++) {
            const SpReloc *src = &rep->relocs[r];
            uint32_t tid = src->target_kind == SP_TARGET_FUNCTION
                               ? func_item[src->target_index]
                               : const_item[src->target_index];
            if (tid == SP_NO_INDEX) {
                free(remapped);
                rc = SP_ERR_INVALID;
                goto cleanup;
            }
            uint32_t tclass = cls[tid];
            uint32_t out_target = classes[tclass].out_index;
            if (out_target == SP_NO_INDEX) {
                free(remapped);
                rc = SP_ERR_INVALID;
                goto cleanup;
            }
            remapped[r].offset = src->offset;
            remapped[r].kind = src->kind;
            remapped[r].target_kind = src->target_kind;
            remapped[r].target_index = out_target;
            remapped[r].addend = src->addend;
        }
        oc->relocs = remapped;
    }

    /* Alias tables (input -> output item). */
    if (input->function_count > 0u) {
        out->function_aliases = (SpFunctionAlias *)sp_calloc(
            input->function_count, sizeof *out->function_aliases);
        if (out->function_aliases == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        out->function_alias_count = input->function_count;
    }
    for (size_t i = 0; i < input->function_count; i++) {
        SpFunctionAlias *a = &out->function_aliases[i];
        a->input_index = (uint32_t)i;
        uint32_t item_id = func_item[i];
        if (item_id == SP_NO_INDEX) {
            a->output_index = SP_NO_INDEX;
            a->representative_input = SP_NO_INDEX;
            a->alive = 0u;
            a->folded = 0u;
        } else {
            uint32_t c = cls[item_id];
            uint32_t rep_input = items[classes[c].rep_item].input_index;
            a->output_index = classes[c].out_index;
            a->representative_input = rep_input;
            a->alive = 1u;
            a->folded = rep_input != (uint32_t)i ? 1u : 0u;
        }
    }
    if (input->constant_count > 0u) {
        out->constant_aliases = (SpConstantAlias *)sp_calloc(
            input->constant_count, sizeof *out->constant_aliases);
        if (out->constant_aliases == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        out->constant_alias_count = input->constant_count;
    }
    for (size_t i = 0; i < input->constant_count; i++) {
        SpConstantAlias *a = &out->constant_aliases[i];
        a->input_index = (uint32_t)i;
        uint32_t item_id = const_item[i];
        if (item_id == SP_NO_INDEX) {
            a->output_index = SP_NO_INDEX;
            a->representative_input = SP_NO_INDEX;
            a->alive = 0u;
            a->merged = 0u;
        } else {
            uint32_t c = cls[item_id];
            uint32_t rep_input = items[classes[c].rep_item].input_index;
            a->output_index = classes[c].out_index;
            a->representative_input = rep_input;
            a->alive = 1u;
            a->merged = rep_input != (uint32_t)i ? 1u : 0u;
        }
    }

    /* Rewritten symbol table: folded/dead targets never leave stale refs. */
    if (input->symbol_count > 0u) {
        out->symbols = (SpOutputSymbol *)sp_calloc(input->symbol_count,
                                                   sizeof *out->symbols);
        if (out->symbols == NULL) {
            rc = SP_ERR_NOMEM;
            goto cleanup;
        }
        out->symbol_count = input->symbol_count;
    }
    for (size_t i = 0; i < input->symbol_count; i++) {
        const SpSymbol *isym = &input->symbols[i];
        SpOutputSymbol *osym = &out->symbols[i];
        osym->name = isym->name;
        osym->target_kind = isym->target_kind;
        osym->input_target = isym->target_index;
        osym->is_root = (isym->flags & SP_SYMBOL_F_ROOT) != 0u ? 1u : 0u;
        uint32_t item_id = isym->target_kind == SP_TARGET_FUNCTION
                               ? func_item[isym->target_index]
                               : const_item[isym->target_index];
        if (item_id == SP_NO_INDEX) {
            osym->output_index = SP_NO_INDEX;
            osym->representative_input = SP_NO_INDEX;
            osym->alive = 0u;
            osym->folded = 0u;
        } else {
            uint32_t c = cls[item_id];
            uint32_t rep_input = items[classes[c].rep_item].input_index;
            osym->output_index = classes[c].out_index;
            osym->representative_input = rep_input;
            osym->alive = 1u;
            osym->folded = rep_input != isym->target_index ? 1u : 0u;
        }
    }

    /* Entry mapping. */
    if (input->entry_function != SP_NO_INDEX) {
        uint32_t item_id = func_item[input->entry_function];
        if (item_id == SP_NO_INDEX) {
            rc = SP_ERR_INVALID;
            goto cleanup;
        }
        uint32_t c = cls[item_id];
        out->entry_output_function = classes[c].out_index;
    } else {
        out->entry_output_function = SP_NO_INDEX;
    }

    /* Size breakdown. */
    for (size_t i = 0; i < out->function_count; i++) {
        rc = sp_add_size(output_code_bytes, out->functions[i].size,
                         &output_code_bytes);
        if (rc != SP_OK) {
            goto cleanup;
        }
    }
    for (size_t i = 0; i < out->constant_count; i++) {
        const SpOutputConstant *oc = &out->constants[i];
        SpSectionKind sk = out->sections[oc->output_section].kind;
        if (sk == SP_SECTION_RODATA) {
            rc = sp_add_size(output_rodata_bytes, oc->size,
                             &output_rodata_bytes);
        } else {
            rc = sp_add_size(output_data_bytes, oc->size,
                             &output_data_bytes);
        }
        if (rc != SP_OK) {
            goto cleanup;
        }
    }
    rc = sp_add_size(output_code_bytes, output_rodata_bytes,
                     &output_payload_bytes);
    if (rc != SP_OK) {
        goto cleanup;
    }
    rc = sp_add_size(output_payload_bytes, output_data_bytes,
                     &output_payload_bytes);
    if (rc != SP_OK) {
        goto cleanup;
    }
    if (out->image_size < output_payload_bytes ||
        live_code_bytes < output_code_bytes ||
        live_data_bytes < output_rodata_bytes + output_data_bytes ||
        input_code_bytes < live_code_bytes ||
        input_data_bytes < live_data_bytes) {
        rc = SP_ERR_INVALID;
        goto cleanup;
    }
    rc = sp_add_size(input_code_bytes - live_code_bytes,
                     input_data_bytes - live_data_bytes, &dead_bytes);
    if (rc != SP_OK) {
        goto cleanup;
    }
    icf_saved_bytes = live_code_bytes - output_code_bytes;
    merged_saved_bytes =
        live_data_bytes - (output_rodata_bytes + output_data_bytes);
    rc = sp_add_size(dead_bytes, icf_saved_bytes, &gross_saved_bytes);
    if (rc != SP_OK) {
        goto cleanup;
    }
    rc = sp_add_size(gross_saved_bytes, merged_saved_bytes,
                     &gross_saved_bytes);
    if (rc != SP_OK) {
        goto cleanup;
    }

    SpSizeReport *rep = &out->report;
    rep->input_section_count = input->section_count;
    rep->output_section_count = out->section_count;
    rep->dead_section_count = input->section_count - out->section_count;
    rep->input_function_count = input->function_count;
    rep->live_function_count = live_func_count;
    rep->dead_function_count = input->function_count - live_func_count;
    rep->output_function_count = out->function_count;
    rep->folded_function_count = live_func_count - out->function_count;
    rep->input_constant_count = input->constant_count;
    rep->live_constant_count = live_const_count;
    rep->dead_constant_count = input->constant_count - live_const_count;
    rep->output_constant_count = out->constant_count;
    rep->merged_constant_count = live_const_count - out->constant_count;
    rep->input_code_bytes = input_code_bytes;
    rep->input_data_bytes = input_data_bytes;
    rep->input_item_bytes = input_item_bytes;
    rep->live_code_bytes = live_code_bytes;
    rep->live_data_bytes = live_data_bytes;
    rep->live_item_bytes = live_item_bytes;
    rep->dead_bytes = dead_bytes;
    rep->icf_saved_bytes = icf_saved_bytes;
    rep->merged_saved_bytes = merged_saved_bytes;
    rep->gross_saved_bytes = gross_saved_bytes;
    rep->output_code_bytes = output_code_bytes;
    rep->output_rodata_bytes = output_rodata_bytes;
    rep->output_data_bytes = output_data_bytes;
    rep->output_payload_bytes = output_payload_bytes;
    rep->layout_padding_bytes = out->image_size - output_payload_bytes;
    rep->output_image_bytes = out->image_size;

cleanup:
    if (items != NULL) {
        for (size_t i = 0; i < live_total; i++) {
            free(items[i].relocs);
        }
        free(items);
    }
    free(live_func);
    free(live_const);
    free(queue);
    free(func_item);
    free(const_item);
    free(order);
    free(cls);
    free(next_cls);
    free(classes);
    free(sec_keep);
    free(sec_out);
    free(kept);
    free(sec_counts);
    free(sec_offsets);
    free(sec_pos);
    free(sec_classes);
    if (rc != SP_OK) {
        size_pass_result_free(out);
    }
    return rc;
}
