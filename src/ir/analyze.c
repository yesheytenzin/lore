#include "ir/analyze.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>


#include "common/util.h"
#include "ir/builtins.h"
#include "sema/sema.h"

/* Bounds for bounded compile-time analysis. Functions larger than these get
 * no proof facts (and therefore keep all runtime checks). */
#define ANALYZE_MAX_STATE_VALUES 2000000u
#define ANALYZE_MAX_STACK 64u
#define ANALYZE_MAX_LOCALS 512u
#define ANALYZE_MAX_ITERS 512u

typedef enum ArgKind {
    AK_NONE = 0,
    AK_I32,
    AK_I64,
    AK_U32,
    AK_U64
} ArgKind;

typedef struct Interval {
    uint64_t lo;
    uint64_t hi;
} Interval;

#define ANALYZE_MAX_COND_BOUNDS 8u
#define ANALYZE_MAX_RELS 16u
#define ANALYZE_MAX_FIELD_FACTS 16u
#define ANALYZE_MAX_PLACES 4096u
#define ANALYZE_PLACE_HASH 8192u

typedef struct CondBound {
    uint32_t slot;
    uint32_t ver;
    Interval iv;
} CondBound;

/* A path-sensitive strict comparison between two non-escaped integer locals.
 * Relations carry both slots' versions so a store invalidates them, and are
 * intersected at CFG joins just like intervals. */
enum {
    REL_NONE = 0,
    REL_LT,
    REL_LE,
    REL_GT,
    REL_GE,
    REL_EQ,
    REL_NE
};

#define ANALYZE_ORIGIN_NONE 0u
#define ANALYZE_ORIGIN_LOCAL 1u
#define ANALYZE_ORIGIN_CELL 2u
#define ANALYZE_PLACE_NONE UINT32_MAX

typedef struct Origin {
    uint8_t kind; /* ANALYZE_ORIGIN_* */
    uint32_t id;  /* local slot or place id */
    uint32_t ver; /* local version; 0 for cells */
} Origin;

typedef struct RelFact {
    Origin lhs;
    Origin rhs;
    uint8_t rel;
    uint8_t kind; /* ArgKind */
} RelFact;

/* Abstract place identity for memory-location tracking. Root places identify
 * local/parameter/global objects; field places extend a parent place and
 * intern (parent, struct, field) so repeated field accesses share one cell. */
enum {
    PLACE_LOCAL = 1,
    PLACE_REF_PARAM,
    PLACE_GLOBAL,
    PLACE_FIELD,
    PLACE_DEREF
};

typedef struct PlaceNode {
    uint8_t kind;
    uint32_t parent;
    uint32_t root_id;
    uint32_t struct_id;
    uint32_t field;
} PlaceNode;

typedef struct FieldFact {
    uint32_t place;
    uint32_t kind; /* ArgKind */
    Interval iv;
} FieldFact;

typedef struct Val {
    TypeId type;
    Interval iv;
    uint32_t place; /* abstract location of aggregate/reference value, or cell */
    bool has_origin;
    uint32_t origin_slot;
    uint32_t origin_ver;
    bool has_cell;
    uint32_t cell;
    bool has_bool_const;
    bool bool_const;
    bool has_cmp;
    BcOp cmp_op;
    Interval cmp_lhs_iv;
    Interval cmp_rhs_iv;
    bool cmp_lhs_origin;
    uint32_t cmp_lhs_slot;
    uint32_t cmp_lhs_ver;
    bool cmp_lhs_cell;
    uint32_t cmp_lhs_cell_id;
    bool cmp_rhs_origin;
    uint32_t cmp_rhs_slot;
    uint32_t cmp_rhs_ver;
    bool cmp_rhs_cell;
    uint32_t cmp_rhs_cell_id;
    CondBound true_bounds[ANALYZE_MAX_COND_BOUNDS];
    uint8_t ntrue;
    CondBound false_bounds[ANALYZE_MAX_COND_BOUNDS];
    uint8_t nfalse;
} Val;

typedef struct Work {
    Interval *locs;
    uint32_t *vers;
    Val *stack;
    uint32_t sp;
    RelFact *rels;
    uint8_t *nrels;
    FieldFact *ffacts;
    uint8_t *nffacts;
    uint32_t *lplace; /* per-local referent/cell place, or PLACE_NONE */
} Work;

typedef struct Analyzer {
    const BcModule *mod;
    const BcFunction *fn;
    uint32_t nloc;
    uint32_t maxd;
    uint32_t npc;
    bool *escaped;
    uint8_t *flags;
    Interval *locs;      /* [npc * nloc] */
    uint32_t *vers;      /* [npc * nloc] */
    Val *stack;          /* [npc * maxd] */
    uint32_t *sp;        /* [npc] */
    RelFact *rels;       /* [npc * ANALYZE_MAX_RELS] */
    uint8_t *nrels;      /* [npc] */
    FieldFact *ffacts;   /* [npc * ANALYZE_MAX_FIELD_FACTS] */
    uint8_t *nffacts;    /* [npc] */
    uint32_t *lplace;    /* [npc * nloc] */
    PlaceNode *places;   /* [ANALYZE_MAX_PLACES] */
    uint32_t nplaces;
    uint32_t *place_hash; /* [ANALYZE_PLACE_HASH], id + 1 */
    uint32_t *local_root; /* [nloc] */
    uint32_t *param_root; /* [nloc] */
    uint32_t *global_root; /* [nglobals] */
    uint32_t *int_slots; /* [nint] local slots carrying tracked integer intervals */
    uint32_t nint;
    uint32_t *pred_count; /* [npc] */
    uint32_t *first_pred; /* [npc] dynamic first propagated predecessor */
    uint8_t *multi_pred;  /* [npc] more than one predecessor propagated */
    uint8_t *visited;    /* [npc] */
    uint8_t *in_queue;   /* [npc] */
    uint32_t *queue;     /* [npc] */
    uint32_t *visits;    /* [npc] */
    uint32_t qhead;
    uint32_t qtail;
    uint32_t qcount;
    uint32_t iters;
} Analyzer;

static int64_t s_of(uint64_t u) {
    int64_t v;
    memcpy(&v, &u, sizeof(v));
    return v;
}

static uint64_t u_of(int64_t v) {
    uint64_t u;
    memcpy(&u, &v, sizeof(u));
    return u;
}

static ArgKind kind_of_int_type(TypeId t) {
    if (t == (TypeId)TID_I32) return AK_I32;
    if (t == (TypeId)TID_I64) return AK_I64;
    if (t == (TypeId)TID_U32) return AK_U32;
    if (t == (TypeId)TID_U64) return AK_U64;
    return AK_NONE;
}

static TypeId type_of_kind(ArgKind k) {
    switch (k) {
    case AK_I32: return (TypeId)TID_I32;
    case AK_I64: return (TypeId)TID_I64;
    case AK_U32: return (TypeId)TID_U32;
    case AK_U64: return (TypeId)TID_U64;
    default: return (TypeId)TID_VOID;
    }
}

static bool kind_is_signed(ArgKind k) {
    return k == AK_I32 || k == AK_I64;
}

static int64_t kind_smin(ArgKind k) {
    return k == AK_I32 ? (int64_t)INT32_MIN : (int64_t)INT64_MIN;
}

static int64_t kind_smax(ArgKind k) {
    return k == AK_I32 ? (int64_t)INT32_MAX : (int64_t)INT64_MAX;
}

static uint64_t kind_umax(ArgKind k) {
    return k == AK_U32 ? (uint64_t)UINT32_MAX : UINT64_MAX;
}

static Interval iv_full(ArgKind k) {
    Interval r;
    if (kind_is_signed(k)) {
        r.lo = u_of(kind_smin(k));
        r.hi = u_of(kind_smax(k));
    } else {
        r.lo = 0u;
        r.hi = kind_umax(k);
    }
    return r;
}

static Interval iv_const_i(int64_t v) {
    Interval r;
    r.lo = u_of(v);
    r.hi = u_of(v);
    return r;
}

static Interval iv_const_u(uint64_t v) {
    Interval r;
    r.lo = v;
    r.hi = v;
    return r;
}

static bool iv_empty(Interval iv, ArgKind k) {
    if (kind_is_signed(k)) {
        return s_of(iv.lo) > s_of(iv.hi);
    }
    return iv.lo > iv.hi;
}

static int64_t iv_slo(Interval iv) {
    return s_of(iv.lo);
}

static int64_t iv_shi(Interval iv) {
    return s_of(iv.hi);
}

static Interval iv_join(Interval a, Interval b, ArgKind k) {
    Interval r;
    if (kind_is_signed(k)) {
        int64_t alo = iv_slo(a);
        int64_t blo = iv_slo(b);
        int64_t ahi = iv_shi(a);
        int64_t bhi = iv_shi(b);
        r.lo = u_of(alo < blo ? alo : blo);
        r.hi = u_of(ahi > bhi ? ahi : bhi);
    } else {
        r.lo = a.lo < b.lo ? a.lo : b.lo;
        r.hi = a.hi > b.hi ? a.hi : b.hi;
    }
    return r;
}

static Interval iv_clamp(Interval iv, ArgKind k) {
    Interval f = iv_full(k);
    Interval r = iv;
    if (kind_is_signed(k)) {
        if (iv_slo(r) < iv_slo(f)) r.lo = f.lo;
        if (iv_shi(r) > iv_shi(f)) r.hi = f.hi;
    } else {
        if (r.hi > f.hi) r.hi = f.hi;
    }
    return r;
}

static bool iv_equal(Interval a, Interval b) {
    return a.lo == b.lo && a.hi == b.hi;
}

static void val_clear(Val *v, TypeId type) {
    memset(v, 0, sizeof(*v));
    v->type = type;
    v->iv = iv_full(kind_of_int_type(type));
    v->place = ANALYZE_PLACE_NONE;
    v->cell = ANALYZE_PLACE_NONE;
    v->cmp_lhs_cell_id = ANALYZE_PLACE_NONE;
    v->cmp_rhs_cell_id = ANALYZE_PLACE_NONE;
}

static Val val_top(TypeId type) {
    Val v;
    val_clear(&v, type);
    return v;
}

static Val val_int(TypeId type, Interval iv) {
    Val v;
    val_clear(&v, type);
    v.iv = iv;
    return v;
}

/* ------------------------------------------------------------------ */
/* Abstract places and field-cell facts                                */
/* ------------------------------------------------------------------ */

static uint32_t place_add(Analyzer *a, PlaceNode node) {
    uint32_t id;
    if (a->nplaces >= ANALYZE_MAX_PLACES) {
        return ANALYZE_PLACE_NONE;
    }
    id = a->nplaces++;
    a->places[id] = node;
    return id;
}

static uint32_t place_root(Analyzer *a, uint32_t *cache, uint32_t count,
                           uint32_t id, uint8_t kind) {
    PlaceNode n;
    if (id >= count || cache == NULL) {
        return ANALYZE_PLACE_NONE;
    }
    if (cache[id] != ANALYZE_PLACE_NONE) {
        return cache[id];
    }
    memset(&n, 0, sizeof(n));
    n.kind = kind;
    n.parent = ANALYZE_PLACE_NONE;
    n.root_id = id;
    cache[id] = place_add(a, n);
    return cache[id];
}

static uint32_t place_local_root(Analyzer *a, uint32_t slot) {
    return place_root(a, a->local_root, a->nloc, slot, (uint8_t)PLACE_LOCAL);
}

static uint32_t place_param_root(Analyzer *a, uint32_t slot) {
    return place_root(a, a->param_root, a->nloc, slot,
                      (uint8_t)PLACE_REF_PARAM);
}

static uint32_t place_global_root(Analyzer *a, uint32_t gi) {
    return place_root(a, a->global_root, a->mod->nglobals, gi,
                      (uint8_t)PLACE_GLOBAL);
}

static uint32_t place_hash_slot(const PlaceNode *n) {
    uint32_t h = (uint32_t)n->kind * UINT32_C(374761393) ^
                 n->parent * UINT32_C(2654435761) ^
                 n->root_id * UINT32_C(668265263) ^
                 n->struct_id * UINT32_C(2246822519) ^
                 n->field * UINT32_C(3266489917);
    return h & (ANALYZE_PLACE_HASH - 1u);
}

static uint32_t place_intern(Analyzer *a, const PlaceNode *n) {
    uint32_t slot;
    uint32_t probe;
    if (a->place_hash == NULL) {
        return ANALYZE_PLACE_NONE;
    }
    slot = place_hash_slot(n);
    for (probe = 0; probe < ANALYZE_PLACE_HASH; probe++) {
        uint32_t cur = (slot + probe) & (ANALYZE_PLACE_HASH - 1u);
        uint32_t entry = a->place_hash[cur];
        if (entry == 0u) {
            uint32_t id = place_add(a, *n);
            if (id == ANALYZE_PLACE_NONE) {
                return ANALYZE_PLACE_NONE;
            }
            a->place_hash[cur] = id + 1u;
            return id;
        }
        {
            const PlaceNode *pn = &a->places[entry - 1u];
            if (pn->kind == n->kind && pn->parent == n->parent &&
                pn->struct_id == n->struct_id && pn->field == n->field &&
                pn->root_id == n->root_id) {
                return entry - 1u;
            }
        }
    }
    return ANALYZE_PLACE_NONE;
}

static uint32_t place_field(Analyzer *a, uint32_t parent, uint32_t struct_id,
                            uint32_t field) {
    PlaceNode n;
    if (parent == ANALYZE_PLACE_NONE) {
        return ANALYZE_PLACE_NONE;
    }
    memset(&n, 0, sizeof(n));
    n.kind = (uint8_t)PLACE_FIELD;
    n.parent = parent;
    n.struct_id = struct_id;
    n.field = field;
    return place_intern(a, &n);
}

static uint32_t place_deref(Analyzer *a, uint32_t storage) {
    PlaceNode n;
    if (storage == ANALYZE_PLACE_NONE) {
        return ANALYZE_PLACE_NONE;
    }
    memset(&n, 0, sizeof(n));
    n.kind = (uint8_t)PLACE_DEREF;
    n.parent = storage;
    return place_intern(a, &n);
}

static bool place_is_within(const Analyzer *a, uint32_t place,
                            uint32_t ancestor) {
    uint32_t cur = place;
    uint32_t steps = 0;
    if (place == ANALYZE_PLACE_NONE || ancestor == ANALYZE_PLACE_NONE ||
        a == NULL) {
        return false;
    }
    while (cur != ANALYZE_PLACE_NONE && steps++ < a->nplaces) {
        if (cur == ancestor) {
            return true;
        }
        if (cur >= a->nplaces) {
            return false;
        }
        cur = a->places[cur].parent;
    }
    return false;
}

static int field_fact_find(const Work *w, uint32_t place) {
    uint8_t i;
    if (w == NULL || w->ffacts == NULL || w->nffacts == NULL) {
        return -1;
    }
    for (i = 0; i < *w->nffacts; i++) {
        if (w->ffacts[i].place == place) {
            return (int)i;
        }
        if (w->ffacts[i].place > place) {
            return -1;
        }
    }
    return -1;
}

static bool field_fact_get(const Work *w, uint32_t place, ArgKind k,
                           Interval *out) {
    int idx;
    if (place == ANALYZE_PLACE_NONE) {
        return false;
    }
    idx = field_fact_find(w, place);
    if (idx < 0) {
        return false;
    }
    if (w->ffacts[idx].kind != (uint32_t)k) {
        return false;
    }
    *out = w->ffacts[idx].iv;
    return true;
}

static void field_fact_remove(Work *w, uint32_t place) {
    int idx;
    uint8_t i;
    if (w == NULL || w->ffacts == NULL || w->nffacts == NULL) {
        return;
    }
    idx = field_fact_find(w, place);
    if (idx < 0) {
        return;
    }
    for (i = (uint8_t)idx; i + 1u < *w->nffacts; i++) {
        w->ffacts[i] = w->ffacts[i + 1u];
    }
    (*w->nffacts)--;
}

static void field_fact_set(Work *w, uint32_t place, ArgKind k, Interval iv) {
    int idx;
    uint8_t i;
    FieldFact f;
    if (w == NULL || w->ffacts == NULL || w->nffacts == NULL ||
        place == ANALYZE_PLACE_NONE || k == AK_NONE) {
        return;
    }
    iv = iv_clamp(iv, k);
    if (iv_empty(iv, k) || iv_equal(iv, iv_full(k))) {
        field_fact_remove(w, place);
        return;
    }
    idx = field_fact_find(w, place);
    if (idx >= 0) {
        w->ffacts[idx].kind = (uint32_t)k;
        w->ffacts[idx].iv = iv;
        return;
    }
    if (*w->nffacts >= ANALYZE_MAX_FIELD_FACTS) {
        return;
    }
    f.place = place;
    f.kind = (uint32_t)k;
    f.iv = iv;
    i = *w->nffacts;
    while (i > 0u && w->ffacts[i - 1u].place > place) {
        w->ffacts[i] = w->ffacts[i - 1u];
        i--;
    }
    w->ffacts[i] = f;
    (*w->nffacts)++;
}

static void field_facts_clear(Work *w) {
    if (w != NULL && w->nffacts != NULL) {
        *w->nffacts = 0;
    }
}

static void work_init(Analyzer *a, Work *w, uint32_t pc) {
    w->locs = &a->locs[(size_t)pc * a->nloc];
    w->vers = &a->vers[(size_t)pc * a->nloc];
    w->stack = &a->stack[(size_t)pc * a->maxd];
    w->sp = a->sp[pc];
    w->rels = &a->rels[(size_t)pc * ANALYZE_MAX_RELS];
    w->nrels = &a->nrels[pc];
    w->ffacts = &a->ffacts[(size_t)pc * ANALYZE_MAX_FIELD_FACTS];
    w->nffacts = &a->nffacts[pc];
    w->lplace = &a->lplace[(size_t)pc * a->nloc];
}

static void work_copy_rels(Work *dst, const Work *src) {
    if (dst->rels == NULL || dst->nrels == NULL || src->nrels == NULL) {
        return;
    }
    if (*src->nrels > 0u && src->rels != NULL) {
        memcpy(dst->rels, src->rels,
               (size_t)(*src->nrels) * sizeof(RelFact));
    }
    *dst->nrels = *src->nrels;
    if (dst->ffacts != NULL && dst->nffacts != NULL &&
        src->nffacts != NULL && src->ffacts != NULL) {
        if (*src->nffacts > 0u) {
            memcpy(dst->ffacts, src->ffacts,
                   (size_t)(*src->nffacts) * sizeof(FieldFact));
        }
        *dst->nffacts = *src->nffacts;
    }
}

static void work_copy(Work *dst, const Work *src, uint32_t nloc,
                      uint32_t maxd) {
    if (nloc > 0) {
        memcpy(dst->locs, src->locs, (size_t)nloc * sizeof(Interval));
        memcpy(dst->vers, src->vers, (size_t)nloc * sizeof(uint32_t));
    }
    (void)maxd;
    if (src->sp > 0u) {
        memcpy(dst->stack, src->stack, (size_t)src->sp * sizeof(Val));
    }
    dst->sp = src->sp;
    if (nloc > 0 && dst->lplace != NULL && src->lplace != NULL) {
        memcpy(dst->lplace, src->lplace, (size_t)nloc * sizeof(uint32_t));
    }
    work_copy_rels(dst, src);
}

static bool push_val(Work *w, Val v, uint32_t maxd) {
    if (w->sp >= maxd) {
        return false;
    }
    w->stack[w->sp++] = v;
    return true;
}

static bool pop_val(Work *w, Val *out) {
    if (w->sp == 0) {
        return false;
    }
    *out = w->stack[--w->sp];
    return true;
}

static bool pop_any(Work *w) {
    if (w->sp == 0) {
        return false;
    }
    w->sp--;
    return true;
}

static TypeId bitwise_result_type(BcOp op, bool *is_unary) {
    *is_unary = false;
    switch (op) {
    case BC_AND_I32: case BC_OR_I32: case BC_XOR_I32:
    case BC_SHL_I32: case BC_SHR_I32:
        return (TypeId)TID_I32;
    case BC_AND_I64: case BC_OR_I64: case BC_XOR_I64:
    case BC_SHL_I64: case BC_SHR_I64:
        return (TypeId)TID_I64;
    case BC_AND_U32: case BC_OR_U32: case BC_XOR_U32:
    case BC_SHL_U32: case BC_SHR_U32:
        return (TypeId)TID_U32;
    case BC_AND_U64: case BC_OR_U64: case BC_XOR_U64:
    case BC_SHL_U64: case BC_SHR_U64:
        return (TypeId)TID_U64;
    case BC_BITNOT_I32: *is_unary = true; return (TypeId)TID_I32;
    case BC_BITNOT_I64: *is_unary = true; return (TypeId)TID_I64;
    case BC_BITNOT_U32: *is_unary = true; return (TypeId)TID_U32;
    case BC_BITNOT_U64: *is_unary = true; return (TypeId)TID_U64;
    default:
        return TID_INVALID;
    }
}

static bool op_effect(const BcModule *mod, const BcFunction *fn,
                      const BcInstr *ins, uint32_t *pops, uint32_t *pushes) {
    const BcTypeDef *td;
    bool bit_unary = false;
    if (bitwise_result_type((BcOp)ins->op, &bit_unary) != TID_INVALID) {
        *pops = bit_unary ? 1u : 2u;
        *pushes = 1u;
        return true;
    }
    switch ((BcOp)ins->op) {
    case BC_NOP:
        *pops = 0; *pushes = 0; return true;
    case BC_PUSH_I32: case BC_PUSH_I64: case BC_PUSH_U32: case BC_PUSH_U64:
    case BC_PUSH_I8: case BC_PUSH_U8:
    case BC_PUSH_F32: case BC_PUSH_F64:
    case BC_PUSH_BOOL: case BC_PUSH_STR: case BC_LOAD: case BC_MAKE_REF:
    case BC_MAKE_GLOBAL_REF: case BC_ENUM_PAYLOAD_REF:
    case BC_MAKE_SLICE: case BC_PTR_NULL: case BC_ZERO:
        *pops = 0; *pushes = 1; return true;
    case BC_STORE: case BC_POP: case BC_RETURN_VALUE:
    case BC_CONTRACT_CHECK: case BC_FIELD_SET_LOCAL:
        *pops = 1; *pushes = 0; return true;
    case BC_NEG_I32: case BC_NEG_I64: case BC_NEG_F32: case BC_NEG_F64:
    case BC_NOT_BOOL: case BC_STR_FROM: case BC_CHK_SHIFT8:
    case BC_FIELD_GET: case BC_ENUM_TAG: case BC_ENUM_PAYLOAD:
    case BC_DEREF_LOAD: case BC_CAST: case BC_FIELD_REF: case BC_BOX_NONNULL:
    case BC_STR_RETAIN:
        *pops = 1; *pushes = 1; return true;
    case BC_I8_MOD:
        *pops = 2; *pushes = 1; return true;
    case BC_ADD_I32: case BC_SUB_I32: case BC_MUL_I32:
    case BC_DIV_I32: case BC_MOD_I32:
    case BC_ADD_I64: case BC_SUB_I64: case BC_MUL_I64:
    case BC_DIV_I64: case BC_MOD_I64:
    case BC_ADD_U32: case BC_SUB_U32: case BC_MUL_U32:
    case BC_DIV_U32: case BC_MOD_U32:
    case BC_ADD_U64: case BC_SUB_U64: case BC_MUL_U64:
    case BC_DIV_U64: case BC_MOD_U64:
    case BC_EQ_I32: case BC_NE_I32: case BC_LT_I32: case BC_LE_I32:
    case BC_GT_I32: case BC_GE_I32:
    case BC_EQ_I64: case BC_NE_I64: case BC_LT_I64: case BC_LE_I64:
    case BC_GT_I64: case BC_GE_I64:
    case BC_EQ_U32: case BC_NE_U32: case BC_LT_U32: case BC_LE_U32:
    case BC_GT_U32: case BC_GE_U32:
    case BC_EQ_U64: case BC_NE_U64: case BC_LT_U64: case BC_LE_U64:
    case BC_GT_U64: case BC_GE_U64:
    case BC_EQ_BOOL: case BC_NE_BOOL: case BC_EQ_STR: case BC_NE_STR:
    case BC_LT_STR: case BC_LE_STR: case BC_GT_STR: case BC_GE_STR:
    case BC_ADD_F32: case BC_SUB_F32: case BC_MUL_F32: case BC_DIV_F32:
    case BC_ADD_F64: case BC_SUB_F64: case BC_MUL_F64: case BC_DIV_F64:
    case BC_EQ_F32: case BC_NE_F32: case BC_LT_F32: case BC_LE_F32:
    case BC_GT_F32: case BC_GE_F32:
    case BC_EQ_F64: case BC_NE_F64: case BC_LT_F64: case BC_LE_F64:
    case BC_GT_F64: case BC_GE_F64:
        *pops = 2; *pushes = 1; return true;
    case BC_JMP: case BC_RETURN_VOID: case BC_TRAP_INTERNAL:
        *pops = 0; *pushes = 0; return true;
    case BC_JMP_IF_FALSE: case BC_JMP_IF_TRUE:
        *pops = 1; *pushes = 0; return true;
    case BC_CALL: {
        if (ins->operand >= mod->nfuncs) return false;
        *pops = mod->funcs[ins->operand].nparams;
        *pushes = mod->funcs[ins->operand].ret_type != (TypeId)TID_VOID ? 1u : 0u;
        return true;
    }
    case BC_CALL_BUILTIN: {
        uint32_t np = 0;
        TypeId rty = TID_VOID;
        if (ins->operand >= (uint32_t)BI_COUNT) return false;
        if (!bc_builtin_shape(mod, ins->operand, ins->imm, &np, &rty)) {
            return false;
        }
        *pops = np;
        *pushes = rty != (TypeId)TID_VOID ? 1u : 0u;
        return true;
    }
    case BC_STRUCT_NEW:
        if (ins->operand >= mod->ntypes) return false;
        *pops = mod->types[ins->operand].nfields;
        *pushes = 1;
        return true;
    case BC_ENUM_NEW: {
        uint32_t variant = (uint32_t)(ins->imm & UINT32_MAX);
        if (ins->operand >= mod->ntypes) return false;
        td = &mod->types[ins->operand];
        if (variant >= td->nvariants) return false;
        *pops = td->variants[variant].nfields;
        *pushes = 1;
        return true;
    }
    case BC_FIELD_SET: case BC_DEREF_STORE: case BC_FIELD_SET_REF:
        *pops = 2; *pushes = 0; return true;
    case BC_SPAWN:
        *pops = (uint32_t)(ins->imm & BC_SPAWN_NARGS_MASK);
        *pushes = 1;
        return true;
    case BC_SCOPE_ENTER:
    case BC_SCOPE_EXIT:
    case BC_SCOPE_TRACK:
    case BC_SELECT_BEGIN:
        *pops = 0; *pushes = 0; return true;
    case BC_SELECT_ARM:
        if (ins->operand <= 1u) {
            *pops = 2; *pushes = 0; return true;
        }
        if (ins->operand == 2u) {
            *pops = 1; *pushes = 0; return true;
        }
        if (ins->operand == 3u) {
            *pops = 0; *pushes = 0; return true;
        }
        return false;
    case BC_SELECT_RUN:
        *pops = 0; *pushes = 1; return true;
    case BC_PUSH_FN:
        *pops = 0; *pushes = 1; return true;
    case BC_CALL_INDIRECT: {
        if (ins->operand >= mod->ntypes) return false;
        td = &mod->types[ins->operand];
        *pops = td->nfields + 1u;
        *pushes = td->base != (TypeId)TID_VOID ? 1u : 0u;
        return true;
    }
    case BC_MAKE_CLOSURE:
        if (ins->operand >= mod->nfuncs) return false;
        *pops = BC_CLOSURE_IMM_NCAP(ins->imm);
        *pushes = 1;
        return true;
    case BC_CALL_FN: {
        TypeId ft = (TypeId)ins->operand;
        if (ft >= mod->ntypes || mod->types[ft].kind != (uint32_t)TY_FN) {
            return false;
        }
        *pops = mod->types[ft].nfields + 1u;
        *pushes = mod->types[ft].base != (TypeId)TID_VOID ? 1u : 0u;
        return true;
    }
    case BC_ARRAY_NEW:
        if (ins->operand >= mod->ntypes) return false;
        *pops = mod->types[ins->operand].array_len;
        *pushes = 1;
        return true;
    case BC_SLICE_NEW:
        if (ins->operand >= mod->ntypes) return false;
        *pops = (uint32_t)ins->imm;
        *pushes = 1;
        return true;
    case BC_SLICE_GET:
    case BC_SLICE_REF:
    case BC_PTR_ADD:
    case BC_PTR_SUB:
        *pops = 2; *pushes = 1; return true;
    case BC_SLICE_SET:
        *pops = 3; *pushes = 0; return true;
    case BC_SLICE_RANGE:
        *pops = 3; *pushes = 1; return true;
    case BC_SLICE_LEN:
        *pops = 1; *pushes = 1; return true;
    case BC_VEC_SLICE:
        *pops = 2u + ((ins->imm & 1u) != 0 ? 1u : 0u) +
                ((ins->imm & 2u) != 0 ? 1u : 0u);
        *pushes = 1; return true;
    case BC_ARRAY_GET:
    case BC_ARRAY_GET_NC:
        *pops = 2; *pushes = 1; return true;
    case BC_ARRAY_REF:
        if (ins->operand >= mod->ntypes ||
            mod->types[ins->operand].kind != (uint32_t)TY_ARRAY ||
            ins->imm > 1u) {
            return false;
        }
        *pops = 2; *pushes = 1; return true;
    case BC_STR_GET:
        *pops = 2; *pushes = 1; return true;
    case BC_ARRAY_SET_LOCAL:
    case BC_ARRAY_SET_LOCAL_NC:
        *pops = 2; *pushes = 0; return true;
    case BC_SLOT_LOAD: case BC_SLOT_REF:
        *pops = 2; *pushes = 1; return true;
    case BC_SLOT_RESERVE:
        *pops = 2; *pushes = 0; return true;
    case BC_BOX_FREE:
    case BC_STR_RELEASE:
        *pops = 1; *pushes = 0; return true;
    case BC_SLOT_STORE:
        *pops = 3; *pushes = 0; return true;
    case BC_SLOT_GET_OPT:
        *pops = 3; *pushes = 1; return true;
    case BC_SLOT_LOAD_LEN: case BC_SLOT_LOAD_LEN_NC:
    case BC_SLOT_REF_LEN: case BC_SLOT_REF_LEN_NC:
        *pops = 3; *pushes = 1; return true;
    case BC_SLOT_REPLACE_LEN: case BC_SLOT_REPLACE_LEN_NC:
        *pops = 4; *pushes = 1; return true;
    case BC_SLOT_TRY_PUSH:
        *pops = 4; *pushes = 1; return true;
    case BC_GLOBAL_LOAD:
        if (ins->operand >= mod->nglobals) return false;
        *pops = 0; *pushes = 1; return true;
    case BC_GLOBAL_STORE:
        if (ins->operand >= mod->nglobals) return false;
        *pops = 1; *pushes = 0; return true;
    default:
        (void)fn;
        return false;
    }
}

static bool is_terminal_op(BcOp op) {
    return op == BC_RETURN_VALUE || op == BC_RETURN_VOID ||
           op == BC_TRAP_INTERNAL;
}

/* Compute maximum stack depth by propagating depth along CFG edges. The
 * verifier guarantees a consistent depth at joins; this pass is defensive. */
static bool compute_max_depth(const BcModule *mod, const BcFunction *fn,
                              uint32_t *out_max, const char **err) {
    uint32_t n = fn->code_len;
    int32_t *depth = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    uint32_t *queue = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    uint32_t qh = 0;
    uint32_t qt = 0;
    uint32_t maxd = 0;
    uint32_t i;
    if (depth == NULL || queue == NULL) {
        free(depth); free(queue);
        *err = "out of memory in range analysis";
        return false;
    }
    for (i = 0; i < n; i++) {
        depth[i] = -1;
    }
    depth[0] = 0;
    queue[qt++] = 0;
    while (qh < qt) {
        uint32_t pc = queue[qh++];
        uint32_t pops = 0, pushes = 0;
        const BcInstr *ins = &fn->code[pc];
        BcOp op = (BcOp)ins->op;
        int32_t d = depth[pc];
        if (!op_effect(mod, fn, ins, &pops, &pushes)) {
            free(depth); free(queue);
            *err = "unsupported opcode in range analysis";
            return false;
        }
        if (d < (int32_t)pops) {
            free(depth); free(queue);
            *err = "invalid stack depth in range analysis";
            return false;
        }
        d = d - (int32_t)pops + (int32_t)pushes;
        if ((uint32_t)d > maxd) maxd = (uint32_t)d;
        if (op == BC_JMP || op == BC_JMP_IF_FALSE || op == BC_JMP_IF_TRUE) {
            uint32_t target = ins->operand;
            if (target >= n) {
                free(depth); free(queue);
                *err = "invalid jump target in range analysis";
                return false;
            }
            if (depth[target] < 0) {
                if (qt >= n) {
                    free(depth); free(queue);
                    *err = "range analysis queue overflow";
                    return false;
                }
                depth[target] = d;
                queue[qt++] = target;
            } else if (depth[target] != d) {
                free(depth); free(queue);
                *err = "inconsistent stack depth in range analysis";
                return false;
            }
        }
        if (!is_terminal_op(op) && op != BC_JMP && pc + 1u < n) {
            uint32_t ft = pc + 1u;
            if (depth[ft] < 0) {
                if (qt >= n) {
                    free(depth); free(queue);
                    *err = "range analysis queue overflow";
                    return false;
                }
                depth[ft] = d;
                queue[qt++] = ft;
            } else if (depth[ft] != d) {
                free(depth); free(queue);
                *err = "inconsistent stack depth in range analysis";
                return false;
            }
        }
    }
    *out_max = maxd;
    free(depth);
    free(queue);
    return true;
}

static bool safe_signed_add(ArgKind k, int64_t alo, int64_t ahi,
                            int64_t blo, int64_t bhi, int64_t *rlo,
                            int64_t *rhi) {
    int64_t lo;
    int64_t hi;
    if (__builtin_add_overflow(alo, blo, &lo)) return false;
    if (__builtin_add_overflow(ahi, bhi, &hi)) return false;
    if (lo < kind_smin(k) || hi > kind_smax(k)) return false;
    *rlo = lo;
    *rhi = hi;
    return true;
}

static bool safe_signed_sub(ArgKind k, int64_t alo, int64_t ahi,
                            int64_t blo, int64_t bhi, int64_t *rlo,
                            int64_t *rhi) {
    int64_t lo;
    int64_t hi;
    if (__builtin_sub_overflow(alo, bhi, &lo)) return false;
    if (__builtin_sub_overflow(ahi, blo, &hi)) return false;
    if (lo < kind_smin(k) || hi > kind_smax(k)) return false;
    *rlo = lo;
    *rhi = hi;
    return true;
}

static bool safe_product(ArgKind k, int64_t a, int64_t b, int64_t *out) {
    int64_t r;
    if (__builtin_mul_overflow(a, b, &r)) return false;
    if (r < kind_smin(k) || r > kind_smax(k)) return false;
    *out = r;
    return true;
}

static bool safe_signed_mul(ArgKind k, int64_t alo, int64_t ahi,
                            int64_t blo, int64_t bhi, int64_t *rlo,
                            int64_t *rhi) {
    int64_t p[4];
    int64_t lo;
    int64_t hi;
    uint32_t i;
    if (!safe_product(k, alo, blo, &p[0]) ||
        !safe_product(k, alo, bhi, &p[1]) ||
        !safe_product(k, ahi, blo, &p[2]) ||
        !safe_product(k, ahi, bhi, &p[3])) {
        return false;
    }
    lo = p[0];
    hi = p[0];
    for (i = 1; i < 4; i++) {
        if (p[i] < lo) lo = p[i];
        if (p[i] > hi) hi = p[i];
    }
    *rlo = lo;
    *rhi = hi;
    return true;
}

static Interval signed_arith_fallback(ArgKind k, BcOp op, Interval a,
                                      Interval b) {
    Interval full = iv_full(k);
    int64_t alo = iv_slo(a);
    int64_t ahi = iv_shi(a);
    int64_t blo = iv_slo(b);
    int64_t bhi = iv_shi(b);
    if (op == BC_ADD_I32 || op == BC_ADD_I64) {
        if (alo >= 0 && blo >= 0) {
            return (Interval){ u_of(0), u_of(kind_smax(k)) };
        }
        if (ahi <= 0 && bhi <= 0) {
            return (Interval){ u_of(kind_smin(k)), u_of(0) };
        }
        return full;
    }
    if (op == BC_MUL_I32 || op == BC_MUL_I64) {
        if ((alo >= 0 && blo >= 0) || (ahi <= 0 && bhi <= 0)) {
            return (Interval){ u_of(0), u_of(kind_smax(k)) };
        }
        if ((alo >= 0 && bhi <= 0) || (ahi <= 0 && blo >= 0)) {
            return (Interval){ u_of(kind_smin(k)), u_of(0) };
        }
        return full;
    }
    if (op == BC_SUB_I32 || op == BC_SUB_I64) {
        if (alo >= 0 && bhi <= 0) {
            return (Interval){ u_of(0), u_of(kind_smax(k)) };
        }
        if (ahi <= 0 && blo >= 0) {
            return (Interval){ u_of(kind_smin(k)), u_of(0) };
        }
        return full;
    }
    return full;
}

static Interval unsigned_arith_interval(ArgKind k, BcOp op, Interval a,
                                        Interval b) {
    uint64_t maxv = kind_umax(k);
    Interval full = iv_full(k);
    if (op == BC_ADD_U32 || op == BC_ADD_U64) {
        if (a.hi <= maxv && b.hi <= maxv && a.hi <= maxv - b.hi) {
            Interval r;
            r.lo = a.lo + b.lo;
            r.hi = a.hi + b.hi;
            return r;
        }
        return full;
    }
    if (op == BC_SUB_U32 || op == BC_SUB_U64) {
        if (a.lo >= b.hi) {
            Interval r;
            r.lo = a.lo - b.hi;
            r.hi = a.hi - b.lo;
            return r;
        }
        return full;
    }
    if (op == BC_MUL_U32 || op == BC_MUL_U64) {
        if (a.hi == 0 || b.hi == 0 ||
            (a.hi <= maxv / b.hi && a.hi * b.hi <= maxv)) {
            Interval r;
            r.lo = a.lo * b.lo;
            r.hi = a.hi * b.hi;
            return r;
        }
        return full;
    }
    return full;
}

static bool div_interval_safe(ArgKind k, Interval a, Interval b) {
    if (kind_is_signed(k)) {
        int64_t blo = iv_slo(b);
        int64_t bhi = iv_shi(b);
        int64_t alo = iv_slo(a);
        if (iv_empty(a, k) || iv_empty(b, k)) return false;
        if (blo <= 0 && bhi >= 0) return false; /* may divide by zero */
        if (blo <= -1 && bhi >= -1 && alo <= kind_smin(k)) {
            return false; /* may be min / -1 */
        }
        return true;
    }
    return b.lo > 0u;
}

/* Result interval for division/remainder with a positive divisor. Prove
 * nonnegative operands for signed types first (negative signed division and
 * remainder truncation toward zero/remainder sign stay conservative). */
static bool divmod_interval(ArgKind k, BcOp op, Interval a, Interval b,
                            Interval *out) {
    uint64_t maxv = kind_umax(k);
    uint64_t hi;
    if (iv_empty(a, k) || iv_empty(b, k)) return false;
    if (kind_is_signed(k)) {
        if (iv_slo(a) < 0 || iv_slo(b) <= 0) return false;
    } else if (b.lo == 0u) {
        return false;
    }
    if (a.hi > maxv || b.hi > maxv) return false;
    if (op == BC_DIV_I32 || op == BC_DIV_I64 ||
        op == BC_DIV_U32 || op == BC_DIV_U64) {
        out->lo = a.lo / b.hi;
        out->hi = a.hi / b.lo;
        return true;
    }
    if (op == BC_MOD_I32 || op == BC_MOD_I64 ||
        op == BC_MOD_U32 || op == BC_MOD_U64) {
        hi = b.hi - 1u;
        if (a.hi < hi) hi = a.hi;
        out->lo = 0u;
        out->hi = hi;
        return true;
    }
    return false;
}

static void set_flag(Analyzer *a, uint32_t pc, uint8_t bit) {
    a->flags[pc] |= bit;
}

static Interval iv_intersect(Interval a, Interval b, ArgKind k) {
    Interval r;
    if (kind_is_signed(k)) {
        int64_t alo = iv_slo(a);
        int64_t blo = iv_slo(b);
        int64_t ahi = iv_shi(a);
        int64_t bhi = iv_shi(b);
        r.lo = u_of(alo > blo ? alo : blo);
        r.hi = u_of(ahi < bhi ? ahi : bhi);
    } else {
        r.lo = a.lo > b.lo ? a.lo : b.lo;
        r.hi = a.hi < b.hi ? a.hi : b.hi;
    }
    return r;
}

static ArgKind cmp_arg_kind(BcOp op) {
    switch (op) {
    case BC_EQ_I32: case BC_NE_I32: case BC_LT_I32: case BC_LE_I32:
    case BC_GT_I32: case BC_GE_I32: return AK_I32;
    case BC_EQ_I64: case BC_NE_I64: case BC_LT_I64: case BC_LE_I64:
    case BC_GT_I64: case BC_GE_I64: return AK_I64;
    case BC_EQ_U32: case BC_NE_U32: case BC_LT_U32: case BC_LE_U32:
    case BC_GT_U32: case BC_GE_U32: return AK_U32;
    case BC_EQ_U64: case BC_NE_U64: case BC_LT_U64: case BC_LE_U64:
    case BC_GT_U64: case BC_GE_U64: return AK_U64;
    default: return AK_NONE;
    }
}

static BcOp cmp_rel_negate(BcOp op) {
    switch (op) {
    case BC_LT_I32: case BC_LT_I64: return BC_GE_I64;
    case BC_LE_I32: case BC_LE_I64: return BC_GT_I64;
    case BC_GT_I32: case BC_GT_I64: return BC_LE_I64;
    case BC_GE_I32: case BC_GE_I64: return BC_LT_I64;
    case BC_EQ_I32: case BC_EQ_I64: return BC_NE_I64;
    case BC_NE_I32: case BC_NE_I64: return BC_EQ_I64;
    case BC_LT_U32: case BC_LT_U64: return BC_GE_U64;
    case BC_LE_U32: case BC_LE_U64: return BC_GT_U64;
    case BC_GT_U32: case BC_GT_U64: return BC_LE_U64;
    case BC_GE_U32: case BC_GE_U64: return BC_LT_U64;
    case BC_EQ_U32: case BC_EQ_U64: return BC_NE_U64;
    case BC_NE_U32: case BC_NE_U64: return BC_EQ_U64;
    default: return op;
    }
}

static uint8_t cmp_rel_code(BcOp op, bool truth) {
    uint8_t r = REL_NONE;
    switch (op) {
    case BC_LT_I32: case BC_LT_I64: case BC_LT_U32: case BC_LT_U64:
        r = REL_LT; break;
    case BC_LE_I32: case BC_LE_I64: case BC_LE_U32: case BC_LE_U64:
        r = REL_LE; break;
    case BC_GT_I32: case BC_GT_I64: case BC_GT_U32: case BC_GT_U64:
        r = REL_GT; break;
    case BC_GE_I32: case BC_GE_I64: case BC_GE_U32: case BC_GE_U64:
        r = REL_GE; break;
    case BC_EQ_I32: case BC_EQ_I64: case BC_EQ_U32: case BC_EQ_U64:
        r = REL_EQ; break;
    case BC_NE_I32: case BC_NE_I64: case BC_NE_U32: case BC_NE_U64:
        r = REL_NE; break;
    default:
        return REL_NONE;
    }
    if (!truth) {
        switch (r) {
        case REL_LT: return REL_GE;
        case REL_LE: return REL_GT;
        case REL_GT: return REL_LE;
        case REL_GE: return REL_LT;
        case REL_EQ: return REL_NE;
        case REL_NE: return REL_EQ;
        default: return REL_NONE;
        }
    }
    return r;
}

static bool origin_local_valid(const Analyzer *a, const Work *w,
                               const Origin *o, uint8_t kind) {
    if (o->kind != (uint8_t)ANALYZE_ORIGIN_LOCAL) {
        return false;
    }
    if (o->id >= a->nloc || a->escaped[o->id]) {
        return false;
    }
    if (w->vers == NULL || w->vers[o->id] != o->ver) {
        return false;
    }
    return (uint8_t)kind_of_int_type(a->fn->local_types[o->id]) == kind;
}

static bool origin_cell_valid(const Analyzer *a, const Origin *o) {
    if (o->kind != (uint8_t)ANALYZE_ORIGIN_CELL) {
        return false;
    }
    return o->id < a->nplaces && a->places != NULL;
}

static bool origin_valid(const Analyzer *a, const Work *w,
                         const Origin *o, uint8_t kind) {
    if (o->kind == (uint8_t)ANALYZE_ORIGIN_LOCAL) {
        return origin_local_valid(a, w, o, kind);
    }
    if (o->kind == (uint8_t)ANALYZE_ORIGIN_CELL) {
        return origin_cell_valid(a, o);
    }
    return false;
}

static bool origin_equal(const Origin *a, const Origin *b) {
    if (a->kind != b->kind) return false;
    if (a->kind == (uint8_t)ANALYZE_ORIGIN_NONE) return true;
    if (a->kind == (uint8_t)ANALYZE_ORIGIN_LOCAL) {
        return a->id == b->id && a->ver == b->ver;
    }
    return a->id == b->id;
}

static bool rel_fact_holds(const Analyzer *a, const Work *w,
                           const RelFact *f) {
    if (w->rels == NULL || w->nrels == NULL) return false;
    if (!origin_valid(a, w, &f->lhs, f->kind)) return false;
    if (!origin_valid(a, w, &f->rhs, f->kind)) return false;
    return f->rel != REL_NONE;
}

static void rels_strip_slot(Work *w, uint32_t slot) {
    uint8_t rd;
    uint8_t wr = 0;
    if (w->rels == NULL || w->nrels == NULL) return;
    for (rd = 0; rd < *w->nrels; rd++) {
        const RelFact *f = &w->rels[rd];
        bool lhs_slot = f->lhs.kind == (uint8_t)ANALYZE_ORIGIN_LOCAL &&
                        f->lhs.id == slot;
        bool rhs_slot = f->rhs.kind == (uint8_t)ANALYZE_ORIGIN_LOCAL &&
                        f->rhs.id == slot;
        if (!lhs_slot && !rhs_slot) {
            w->rels[wr++] = *f;
        }
    }
    *w->nrels = wr;
}

static bool rels_add(Work *w, const RelFact *f) {
    uint8_t i;
    if (w->rels == NULL || w->nrels == NULL) return false;
    if (origin_equal(&f->lhs, &f->rhs)) {
        return true;
    }
    for (i = 0; i < *w->nrels; i++) {
        const RelFact *e = &w->rels[i];
        if (origin_equal(&e->lhs, &f->lhs) &&
            origin_equal(&e->rhs, &f->rhs) &&
            e->rel == f->rel && e->kind == f->kind) {
            return true;
        }
    }
    if (*w->nrels >= ANALYZE_MAX_RELS) {
        return false;
    }
    w->rels[(*w->nrels)++] = *f;
    return true;
}

static void add_origin_relation(Work *w, Origin lhs, Origin rhs,
                                uint8_t rel, ArgKind k) {
    RelFact f;
    if (rel == REL_NONE || k == AK_NONE ||
        lhs.kind == (uint8_t)ANALYZE_ORIGIN_NONE ||
        rhs.kind == (uint8_t)ANALYZE_ORIGIN_NONE) {
        return;
    }
    f.lhs = lhs;
    f.rhs = rhs;
    f.rel = rel;
    f.kind = (uint8_t)k;
    (void)rels_add(w, &f);
}

static uint8_t val_origins(const Analyzer *a, const Work *w,
                           bool has_local, uint32_t origin_slot,
                           uint32_t origin_ver, bool has_cell,
                           uint32_t cell, ArgKind k, Origin out[2]) {
    uint8_t n = 0;
    if (has_local && origin_slot < a->nloc &&
        !a->escaped[origin_slot] &&
        kind_of_int_type(a->fn->local_types[origin_slot]) == k &&
        w->vers != NULL && w->vers[origin_slot] == origin_ver) {
        out[n].kind = (uint8_t)ANALYZE_ORIGIN_LOCAL;
        out[n].id = origin_slot;
        out[n].ver = origin_ver;
        n++;
    }
    if (has_cell && cell < a->nplaces && a->places != NULL) {
        out[n].kind = (uint8_t)ANALYZE_ORIGIN_CELL;
        out[n].id = cell;
        out[n].ver = 0;
        n++;
    }
    return n;
}

static void add_cond_relation(Analyzer *a, Work *w, const Val *cond,
                              bool truth) {
    ArgKind k;
    uint8_t rel;
    Origin l[2];
    Origin r[2];
    uint8_t nl;
    uint8_t nr;
    uint8_t i;
    uint8_t j;
    if (!cond->has_cmp) {
        return;
    }
    k = cmp_arg_kind(cond->cmp_op);
    if (k == AK_NONE) return;
    rel = cmp_rel_code(cond->cmp_op, truth);
    if (rel == REL_NONE) return;
    nl = val_origins(a, w, cond->cmp_lhs_origin, cond->cmp_lhs_slot,
                     cond->cmp_lhs_ver, cond->cmp_lhs_cell,
                     cond->cmp_lhs_cell_id, k, l);
    nr = val_origins(a, w, cond->cmp_rhs_origin, cond->cmp_rhs_slot,
                     cond->cmp_rhs_ver, cond->cmp_rhs_cell,
                     cond->cmp_rhs_cell_id, k, r);
    for (i = 0; i < nl; i++) {
        for (j = 0; j < nr; j++) {
            add_origin_relation(w, l[i], r[j], rel, k);
        }
    }
}

#define ANALYZE_MAX_ORIGIN_ALIASES (ANALYZE_MAX_RELS * 2u + 2u)

static uint8_t collect_eq_origins(const Analyzer *a, const Work *w,
                                  const Origin *start, ArgKind k,
                                  Origin *out) {
    uint8_t n = 0;
    uint8_t i;
    bool changed = true;
    if (w->rels == NULL || w->nrels == NULL) {
        return 0;
    }
    out[n++] = *start;
    while (changed) {
        changed = false;
        for (i = 0; i < *w->nrels; i++) {
            const RelFact *f = &w->rels[i];
            bool has_l = false;
            bool has_r = false;
            uint8_t j;
            if (f->kind != (uint8_t)k || f->rel != REL_EQ ||
                !rel_fact_holds(a, w, f)) {
                continue;
            }
            for (j = 0; j < n; j++) {
                if (origin_equal(&out[j], &f->lhs)) has_l = true;
                if (origin_equal(&out[j], &f->rhs)) has_r = true;
            }
            if (has_l && !has_r &&
                n < ANALYZE_MAX_ORIGIN_ALIASES &&
                !origin_equal(&f->rhs, start)) {
                out[n++] = f->rhs;
                changed = true;
            }
            if (has_r && !has_l &&
                n < ANALYZE_MAX_ORIGIN_ALIASES &&
                !origin_equal(&f->lhs, start)) {
                out[n++] = f->lhs;
                changed = true;
            }
        }
    }
    return n;
}

static bool rel_proves_lt(const Analyzer *a, const Work *w,
                          const Origin *lhs, const Origin *rhs, ArgKind k) {
    Origin al[ANALYZE_MAX_ORIGIN_ALIASES];
    Origin rl[ANALYZE_MAX_ORIGIN_ALIASES];
    uint8_t na;
    uint8_t nr;
    uint8_t ii;
    uint8_t li;
    uint8_t i;
    if (w->rels == NULL || w->nrels == NULL) return false;
    na = collect_eq_origins(a, w, lhs, k, al);
    nr = collect_eq_origins(a, w, rhs, k, rl);
    for (i = 0; i < *w->nrels; i++) {
        const RelFact *f = &w->rels[i];
        if (f->kind != (uint8_t)k || !rel_fact_holds(a, w, f)) {
            continue;
        }
        if (f->rel != REL_LT && f->rel != REL_GT) {
            continue;
        }
        for (ii = 0; ii < na; ii++) {
            for (li = 0; li < nr; li++) {
                if (f->rel == REL_LT &&
                    origin_equal(&f->lhs, &al[ii]) &&
                    origin_equal(&f->rhs, &rl[li])) {
                    return true;
                }
                if (f->rel == REL_GT &&
                    origin_equal(&f->lhs, &rl[li]) &&
                    origin_equal(&f->rhs, &al[ii])) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool prove_len_bounds(const Analyzer *a, const Work *w,
                             const Val *idx, const Val *len) {
    Interval ii;
    Interval li;
    Origin il[2];
    Origin ll[2];
    uint8_t nil;
    uint8_t nll;
    uint8_t i;
    uint8_t j;
    if (idx->type != (TypeId)TID_I64 || len->type != (TypeId)TID_I64) {
        return false;
    }
    ii = iv_clamp(idx->iv, AK_I64);
    li = iv_clamp(len->iv, AK_I64);
    if (iv_empty(ii, AK_I64) || iv_slo(ii) < 0) return false;
    if (!iv_empty(li, AK_I64) && iv_shi(ii) < iv_slo(li)) {
        return true;
    }
    nil = val_origins(a, w, idx->has_origin, idx->origin_slot,
                      idx->origin_ver, idx->has_cell, idx->cell,
                      AK_I64, il);
    nll = val_origins(a, w, len->has_origin, len->origin_slot,
                      len->origin_ver, len->has_cell, len->cell,
                      AK_I64, ll);
    for (i = 0; i < nil; i++) {
        for (j = 0; j < nll; j++) {
            if (rel_proves_lt(a, w, &il[i], &ll[j], AK_I64)) {
                return true;
            }
        }
    }
    return false;
}

/* Drop field facts, cell relations, and local/stack cell bindings for the
 * written place and any nested fields under it. target == NONE forgets all
 * cells (an aliasing write of unknown destination). */
static void invalidate_cells(Analyzer *a, Work *w, uint32_t target) {
    uint8_t i;
    uint8_t wr;
    uint32_t s;
    if (w == NULL || a == NULL) {
        return;
    }
    if (target == ANALYZE_PLACE_NONE) {
        field_facts_clear(w);
    } else if (w->ffacts != NULL && w->nffacts != NULL) {
        wr = 0;
        for (i = 0; i < *w->nffacts; i++) {
            if (!place_is_within(a, w->ffacts[i].place, target)) {
                w->ffacts[wr++] = w->ffacts[i];
            }
        }
        *w->nffacts = wr;
    }
    if (w->rels != NULL && w->nrels != NULL) {
        wr = 0;
        for (i = 0; i < *w->nrels; i++) {
            const RelFact *f = &w->rels[i];
            bool lcell = f->lhs.kind == (uint8_t)ANALYZE_ORIGIN_CELL &&
                         (target == ANALYZE_PLACE_NONE ||
                          place_is_within(a, f->lhs.id, target));
            bool rcell = f->rhs.kind == (uint8_t)ANALYZE_ORIGIN_CELL &&
                         (target == ANALYZE_PLACE_NONE ||
                          place_is_within(a, f->rhs.id, target));
            if (!lcell && !rcell) {
                w->rels[wr++] = *f;
            }
        }
        *w->nrels = wr;
    }
    if (w->lplace != NULL) {
        for (s = 0; s < a->nloc; s++) {
            ArgKind k = kind_of_int_type(a->fn->local_types[s]);
            uint32_t p = w->lplace[s];
            if (k == AK_NONE || p == ANALYZE_PLACE_NONE) {
                continue;
            }
            if (target == ANALYZE_PLACE_NONE ||
                place_is_within(a, p, target)) {
                w->lplace[s] = ANALYZE_PLACE_NONE;
            }
        }
    }
    for (s = 0; s < w->sp; s++) {
        Val *v = &w->stack[s];
        bool hit_cell = v->has_cell &&
            (target == ANALYZE_PLACE_NONE ||
             place_is_within(a, v->cell, target));
        if (hit_cell) {
            v->has_cell = false;
            v->cell = ANALYZE_PLACE_NONE;
        }
        if (v->has_cmp) {
            if (v->cmp_lhs_cell &&
                (target == ANALYZE_PLACE_NONE ||
                 place_is_within(a, v->cmp_lhs_cell_id, target))) {
                v->cmp_lhs_cell = false;
                v->cmp_lhs_cell_id = ANALYZE_PLACE_NONE;
            }
            if (v->cmp_rhs_cell &&
                (target == ANALYZE_PLACE_NONE ||
                 place_is_within(a, v->cmp_rhs_cell_id, target))) {
                v->cmp_rhs_cell = false;
                v->cmp_rhs_cell_id = ANALYZE_PLACE_NONE;
            }
        }
        if (v->place != ANALYZE_PLACE_NONE &&
            (target == ANALYZE_PLACE_NONE ||
             place_is_within(a, v->place, target))) {
            v->place = ANALYZE_PLACE_NONE;
        }
    }
}

static TypeKind value_type_kind(const Analyzer *a, TypeId t) {
    if (t < a->mod->ntypes) {
        return (TypeKind)a->mod->types[t].kind;
    }
    return TY_VOID;
}

static void write_cell(Analyzer *a, Work *w, uint32_t target, TypeId type,
                       const Val *value) {
    ArgKind k = kind_of_int_type(type);
    if (target == ANALYZE_PLACE_NONE) {
        invalidate_cells(a, w, ANALYZE_PLACE_NONE);
        return;
    }
    invalidate_cells(a, w, target);
    if (k == AK_NONE) {
        return;
    }
    {
        Interval iv = iv_full(k);
        Origin src[2];
        uint8_t ns = 0;
        uint8_t si;
        if (value != NULL &&
            kind_of_int_type(value->type) == k) {
            iv = iv_clamp(value->iv, k);
            ns = val_origins(a, w, value->has_origin, value->origin_slot,
                             value->origin_ver, value->has_cell, value->cell,
                             k, src);
        }
        field_fact_set(w, target, k, iv);
        for (si = 0; si < ns; si++) {
            Origin dst;
            if (src[si].kind == (uint8_t)ANALYZE_ORIGIN_CELL &&
                place_is_within(a, src[si].id, target)) {
                continue;
            }
            dst.kind = (uint8_t)ANALYZE_ORIGIN_CELL;
            dst.id = target;
            dst.ver = 0;
            add_origin_relation(w, dst, src[si], (uint8_t)REL_EQ, k);
        }
    }
}

static void cond_bounds_strip_slot(CondBound *bounds, uint8_t *count,
                                   uint32_t slot) {
    uint8_t rd;
    uint8_t wr = 0;
    for (rd = 0; rd < *count; rd++) {
        if (bounds[rd].slot != slot) {
            bounds[wr++] = bounds[rd];
        }
    }
    *count = wr;
}

static bool cond_bounds_add_or_intersect(CondBound *bounds, uint8_t *count,
                                         uint32_t slot, uint32_t ver,
                                         Interval iv, ArgKind k) {
    uint8_t idx;
    Interval clamped = iv_clamp(iv, k);
    if (iv_empty(clamped, k)) {
        return false;
    }
    for (idx = 0; idx < *count; idx++) {
        if (bounds[idx].slot == slot) {
            Interval next = iv_intersect(bounds[idx].iv, clamped, k);
            if (iv_empty(next, k)) {
                return false;
            }
            bounds[idx].iv = next;
            return true;
        }
    }
    if (*count < ANALYZE_MAX_COND_BOUNDS) {
        bounds[*count].slot = slot;
        bounds[*count].ver = ver;
        bounds[*count].iv = clamped;
        (*count)++;
    }
    return true;
}

static bool cond_bounds_equal(const CondBound *a, uint8_t na,
                              const CondBound *b, uint8_t nb) {
    uint8_t idx;
    if (na != nb) {
        return false;
    }
    for (idx = 0; idx < na; idx++) {
        if (a[idx].slot != b[idx].slot || a[idx].ver != b[idx].ver ||
            !iv_equal(a[idx].iv, b[idx].iv)) {
            return false;
        }
    }
    return true;
}

/* Refine a single interval under relation (cur rel other) or (other rel cur).
 * Returns false when the intersection is empty (infeasible edge). */
static bool refine_interval(Interval cur, Interval other, ArgKind k,
                            BcOp rel, bool lhs_is_x, Interval *out) {
    if (iv_empty(cur, k)) return false;
    if (kind_is_signed(k)) {
        int64_t lo = iv_slo(cur);
        int64_t hi = iv_shi(cur);
        int64_t olo = iv_slo(other);
        int64_t ohi = iv_shi(other);
        int64_t mn = kind_smin(k);
        int64_t mx = kind_smax(k);
        if (!lhs_is_x) {
            /* Convert y rel x into x rel' y. */
            if (rel == BC_LT_I32 || rel == BC_LT_I64) rel = BC_GT_I32;
            else if (rel == BC_LE_I32 || rel == BC_LE_I64) rel = BC_GE_I32;
            else if (rel == BC_GT_I32 || rel == BC_GT_I64) rel = BC_LT_I32;
            else if (rel == BC_GE_I32 || rel == BC_GE_I64) rel = BC_LE_I32;
        }
        switch (rel) {
        case BC_EQ_I32: case BC_EQ_I64:
            if (olo > lo) lo = olo;
            if (ohi < hi) hi = ohi;
            break;
        case BC_LT_I32: case BC_LT_I64:
            if (ohi > mx) ohi = mx;
            if (ohi <= mn) return false;
            if (hi > ohi - 1) hi = ohi - 1;
            if (hi >= mx && ohi == mx) hi = mx - 1;
            break;
        case BC_LE_I32: case BC_LE_I64:
            if (ohi > mx) ohi = mx;
            if (hi > ohi) hi = ohi;
            break;
        case BC_GT_I32: case BC_GT_I64:
            if (olo < mn) olo = mn;
            if (olo >= mx) return false;
            if (lo < olo + 1) lo = olo + 1;
            if (lo <= mn && olo == mn) lo = mn + 1;
            break;
        case BC_GE_I32: case BC_GE_I64:
            if (olo < mn) olo = mn;
            if (lo < olo) lo = olo;
            break;
        case BC_NE_I32: case BC_NE_I64:
            if (olo == ohi && lo == olo && hi == ohi) return false;
            break;
        default:
            break;
        }
        if (lo < mn) lo = mn;
        if (hi > mx) hi = mx;
        if (lo > hi) return false;
        out->lo = u_of(lo);
        out->hi = u_of(hi);
    } else {
        uint64_t ulo = cur.lo;
        uint64_t uhi = cur.hi;
        uint64_t olo = other.lo;
        uint64_t ohi = other.hi;
        uint64_t mx = kind_umax(k);
        if (!lhs_is_x) {
            if (rel == BC_LT_U32 || rel == BC_LT_U64) rel = BC_GT_U32;
            else if (rel == BC_LE_U32 || rel == BC_LE_U64) rel = BC_GE_U32;
            else if (rel == BC_GT_U32 || rel == BC_GT_U64) rel = BC_LT_U32;
            else if (rel == BC_GE_U32 || rel == BC_GE_U64) rel = BC_LE_U32;
        }
        switch (rel) {
        case BC_EQ_U32: case BC_EQ_U64:
            if (olo > ulo) ulo = olo;
            if (ohi < uhi) uhi = ohi;
            break;
        case BC_LT_U32: case BC_LT_U64:
            if (ohi > mx) ohi = mx;
            if (ohi == 0u) return false;
            if (uhi > ohi - 1u) uhi = ohi - 1u;
            break;
        case BC_LE_U32: case BC_LE_U64:
            if (ohi > mx) ohi = mx;
            if (uhi > ohi) uhi = ohi;
            break;
        case BC_GT_U32: case BC_GT_U64:
            if (olo < mx) {
                if (ulo < olo + 1u) ulo = olo + 1u;
            } else {
                return false;
            }
            break;
        case BC_GE_U32: case BC_GE_U64:
            if (ulo < olo) ulo = olo;
            break;
        case BC_NE_U32: case BC_NE_U64:
            if (olo == ohi && ulo == olo && uhi == ohi) return false;
            break;
        default:
            break;
        }
        if (ulo > uhi) return false;
        out->lo = ulo;
        out->hi = uhi;
    }
    return true;
}

/* Apply comparison truth to local intervals. Returns false when the branch
 * is provably infeasible under the current constraints. */
static bool refine_one(Analyzer *a, Work *w, uint32_t slot, uint32_t ver,
                       Interval other, ArgKind k, BcOp rel, bool lhs_is_x) {
    Interval next;
    if (slot >= a->nloc || a->escaped[slot] ||
        kind_of_int_type(a->fn->local_types[slot]) != k ||
        w->vers[slot] != ver) {
        return true;
    }
    if (!refine_interval(w->locs[slot], other, k, rel, lhs_is_x, &next)) {
        return false;
    }
    w->locs[slot] = next;
    return true;
}

static BcOp rel_bc_op(uint8_t rel, ArgKind k) {
    bool u = !kind_is_signed(k);
    bool b32 = (k == AK_I32 || k == AK_U32);
    switch (rel) {
    case REL_LT: return u ? (b32 ? BC_LT_U32 : BC_LT_U64)
                          : (b32 ? BC_LT_I32 : BC_LT_I64);
    case REL_LE: return u ? (b32 ? BC_LE_U32 : BC_LE_U64)
                          : (b32 ? BC_LE_I32 : BC_LE_I64);
    case REL_GT: return u ? (b32 ? BC_GT_U32 : BC_GT_U64)
                          : (b32 ? BC_GT_I32 : BC_GT_I64);
    case REL_GE: return u ? (b32 ? BC_GE_U32 : BC_GE_U64)
                          : (b32 ? BC_GE_I32 : BC_GE_I64);
    case REL_EQ: return u ? (b32 ? BC_EQ_U32 : BC_EQ_U64)
                          : (b32 ? BC_EQ_I32 : BC_EQ_I64);
    case REL_NE: return u ? (b32 ? BC_NE_U32 : BC_NE_U64)
                          : (b32 ? BC_NE_I32 : BC_NE_I64);
    default: return BC_NOP;
    }
}

static bool endpoint_interval(const Analyzer *a, const Work *w,
                              const Origin *e, ArgKind k, Interval *out) {
    if (!origin_valid(a, w, e, (uint8_t)k)) {
        return false;
    }
    if (e->kind == (uint8_t)ANALYZE_ORIGIN_LOCAL) {
        *out = iv_clamp(w->locs[e->id], k);
        return !iv_empty(*out, k);
    }
    if (!field_fact_get(w, e->id, k, out)) {
        *out = iv_full(k);
    }
    return !iv_empty(*out, k);
}

static bool apply_endpoint_interval(Analyzer *a, Work *w, const Origin *e,
                                    ArgKind k, Interval iv, bool *changed) {
    Interval next;
    if (!origin_valid(a, w, e, (uint8_t)k)) {
        return true;
    }
    if (e->kind == (uint8_t)ANALYZE_ORIGIN_LOCAL) {
        next = iv_intersect(w->locs[e->id], iv_clamp(iv, k), k);
        if (iv_empty(next, k)) {
            return false;
        }
        if (!iv_equal(next, w->locs[e->id])) {
            w->locs[e->id] = next;
            *changed = true;
        }
        return true;
    }
    {
        Interval cur;
        bool had = field_fact_get(w, e->id, k, &cur);
        if (!had) {
            cur = iv_full(k);
        }
        next = iv_intersect(cur, iv_clamp(iv, k), k);
        if (iv_empty(next, k)) {
            return false;
        }
        if (had && iv_equal(next, cur)) {
            return true;
        }
        if (!had && iv_equal(next, iv_full(k))) {
            return true;
        }
        field_fact_set(w, e->id, k, next);
        *changed = true;
        return true;
    }
}

/* Propagate interval constraints through relation facts (equality copies and
 * comparisons) so branch-narrowed locals and field cells stay consistent. */
static bool propagate_relations(Analyzer *a, Work *w) {
    uint32_t iter;
    if (w->rels == NULL || w->nrels == NULL) {
        return true;
    }
    for (iter = 0; iter < ANALYZE_MAX_RELS + 4u; iter++) {
        bool changed = false;
        uint8_t i;
        for (i = 0; i < *w->nrels; i++) {
            const RelFact *f = &w->rels[i];
            ArgKind k = (ArgKind)f->kind;
            Interval li;
            Interval ri;
            Interval nl;
            Interval nr;
            BcOp op;
            if (k == AK_NONE || !rel_fact_holds(a, w, f)) {
                continue;
            }
            if (!endpoint_interval(a, w, &f->lhs, k, &li) ||
                !endpoint_interval(a, w, &f->rhs, k, &ri)) {
                continue;
            }
            if (f->rel == REL_EQ) {
                nl = iv_intersect(li, ri, k);
                if (iv_empty(nl, k)) {
                    return false;
                }
                if (!apply_endpoint_interval(a, w, &f->lhs, k, nl,
                                             &changed) ||
                    !apply_endpoint_interval(a, w, &f->rhs, k, nl,
                                             &changed)) {
                    return false;
                }
                continue;
            }
            op = rel_bc_op(f->rel, k);
            if (op == BC_NOP) {
                continue;
            }
            if (!refine_interval(li, ri, k, op, true, &nl)) {
                return false;
            }
            if (!apply_endpoint_interval(a, w, &f->lhs, k, nl, &changed)) {
                return false;
            }
            if (!refine_interval(ri, li, k, op, false, &nr)) {
                return false;
            }
            if (!apply_endpoint_interval(a, w, &f->rhs, k, nr, &changed)) {
                return false;
            }
        }
        if (!changed) {
            break;
        }
    }
    return true;
}

/* Extract sound local interval bounds implied when `val` evaluates to
 * `truth` under state `w`. Returns false if that truth value is provably
 * infeasible under `w` and `val`. */
static bool extract_cond_bounds(const Analyzer *a, const Work *w,
                                const Val *val, bool truth,
                                CondBound *out_bounds, uint8_t *out_n) {
    const CondBound *existing = truth ? val->true_bounds : val->false_bounds;
    uint8_t nexist = truth ? val->ntrue : val->nfalse;
    uint8_t ei;
    uint32_t s;
    *out_n = 0;
    if (val->has_bool_const && val->bool_const != truth) {
        return false;
    }
    /* Apply the comparison fact first so operand slots get priority. */
    if (val->has_cmp) {
        ArgKind ck = cmp_arg_kind(val->cmp_op);
        if (ck != AK_NONE) {
            BcOp rel = truth ? val->cmp_op : cmp_rel_negate(val->cmp_op);
            Interval l = iv_clamp(val->cmp_lhs_iv, ck);
            Interval r = iv_clamp(val->cmp_rhs_iv, ck);
            if (val->cmp_lhs_origin &&
                val->cmp_lhs_slot < a->nloc &&
                !a->escaped[val->cmp_lhs_slot] &&
                kind_of_int_type(a->fn->local_types[val->cmp_lhs_slot]) == ck &&
                w->vers[val->cmp_lhs_slot] == val->cmp_lhs_ver) {
                Interval next;
                if (!refine_interval(w->locs[val->cmp_lhs_slot], r, ck, rel,
                                     true, &next)) {
                    return false;
                }
                if (!cond_bounds_add_or_intersect(out_bounds, out_n,
                                                  val->cmp_lhs_slot,
                                                  val->cmp_lhs_ver,
                                                  next, ck)) {
                    return false;
                }
            }
            if (val->cmp_rhs_origin &&
                val->cmp_rhs_slot < a->nloc &&
                !a->escaped[val->cmp_rhs_slot] &&
                kind_of_int_type(a->fn->local_types[val->cmp_rhs_slot]) == ck &&
                w->vers[val->cmp_rhs_slot] == val->cmp_rhs_ver) {
                Interval next;
                if (!refine_interval(w->locs[val->cmp_rhs_slot], l, ck, rel,
                                     false, &next)) {
                    return false;
                }
                if (!cond_bounds_add_or_intersect(out_bounds, out_n,
                                                  val->cmp_rhs_slot,
                                                  val->cmp_rhs_ver,
                                                  next, ck)) {
                    return false;
                }
            }
        }
    }
    /* Keep existing conditional bounds matching current versions. */
    for (ei = 0; ei < nexist; ei++) {
        const CondBound *cb = &existing[ei];
        ArgKind bk;
        if (cb->slot >= a->nloc || a->escaped[cb->slot] ||
            w->vers[cb->slot] != cb->ver) {
            continue;
        }
        bk = kind_of_int_type(a->fn->local_types[cb->slot]);
        if (bk == AK_NONE) {
            continue;
        }
        if (!cond_bounds_add_or_intersect(out_bounds, out_n, cb->slot,
                                          cb->ver, cb->iv, bk)) {
            return false;
        }
    }
    /* Capture any non-escaped integer local strictly tighter than full. */
    for (s = 0; s < a->nloc; s++) {
        ArgKind sk;
        if (a->escaped[s]) {
            continue;
        }
        sk = kind_of_int_type(a->fn->local_types[s]);
        if (sk == AK_NONE) {
            continue;
        }
        if (iv_empty(w->locs[s], sk)) {
            return false;
        }
        if (!iv_equal(w->locs[s], iv_full(sk))) {
            if (!cond_bounds_add_or_intersect(out_bounds, out_n, s,
                                              w->vers[s], w->locs[s], sk)) {
                return false;
            }
        }
    }
    /* Drop any entries that ended up at the full type interval. */
    {
        uint8_t wr = 0;
        for (ei = 0; ei < *out_n; ei++) {
            ArgKind bk = kind_of_int_type(
                a->fn->local_types[out_bounds[ei].slot]);
            if (bk != AK_NONE && !iv_equal(out_bounds[ei].iv, iv_full(bk))) {
                out_bounds[wr++] = out_bounds[ei];
            }
        }
        *out_n = wr;
    }
    return true;
}

static bool refine_state(Analyzer *a, Work *w, const Val *cond, bool truth) {
    const CondBound *bounds = truth ? cond->true_bounds : cond->false_bounds;
    uint8_t nbounds = truth ? cond->ntrue : cond->nfalse;
    uint8_t bi;
    BcOp op;
    ArgKind k;
    Interval l;
    Interval r;
    bool ok = true;
    if (cond->has_bool_const) {
        if (cond->bool_const != truth) {
            return false;
        }
    }
    for (bi = 0; bi < nbounds; bi++) {
        const CondBound *cb = &bounds[bi];
        if (cb->slot < a->nloc && !a->escaped[cb->slot] &&
            w->vers[cb->slot] == cb->ver) {
            ArgKind bk = kind_of_int_type(a->fn->local_types[cb->slot]);
            if (bk != AK_NONE) {
                Interval next = iv_intersect(w->locs[cb->slot], cb->iv, bk);
                if (iv_empty(next, bk)) {
                    return false;
                }
                w->locs[cb->slot] = next;
            }
        }
    }
    if (!cond->has_cmp) {
        return propagate_relations(a, w);
    }
    op = cond->cmp_op;
    k = cmp_arg_kind(op);
    if (k == AK_NONE) {
        return propagate_relations(a, w);
    }
    if (!truth) {
        op = cmp_rel_negate(op);
    }
    l = iv_clamp(cond->cmp_lhs_iv, k);
    r = iv_clamp(cond->cmp_rhs_iv, k);
    if (cond->cmp_lhs_origin) {
        ok = refine_one(a, w, cond->cmp_lhs_slot, cond->cmp_lhs_ver, r, k,
                        op, true);
        if (!ok) return false;
    }
    if (cond->cmp_rhs_origin) {
        ok = refine_one(a, w, cond->cmp_rhs_slot, cond->cmp_rhs_ver, l, k,
                        op, false);
        if (!ok) return false;
    }
    if (cond->cmp_lhs_cell) {
        Origin e;
        Interval next;
        Interval cur;
        e.kind = (uint8_t)ANALYZE_ORIGIN_CELL;
        e.id = cond->cmp_lhs_cell_id;
        e.ver = 0;
        if (origin_valid(a, w, &e, (uint8_t)k)) {
            if (!field_fact_get(w, e.id, k, &cur)) {
                cur = iv_full(k);
            }
            if (!refine_interval(cur, r, k, op, true, &next) ||
                iv_empty(next, k)) {
                return false;
            }
            if (!apply_endpoint_interval(a, w, &e, k, next, &ok)) {
                return false;
            }
        }
    }
    if (cond->cmp_rhs_cell) {
        Origin e;
        Interval next;
        Interval cur;
        e.kind = (uint8_t)ANALYZE_ORIGIN_CELL;
        e.id = cond->cmp_rhs_cell_id;
        e.ver = 0;
        if (origin_valid(a, w, &e, (uint8_t)k)) {
            if (!field_fact_get(w, e.id, k, &cur)) {
                cur = iv_full(k);
            }
            if (!refine_interval(cur, l, k, op, false, &next) ||
                iv_empty(next, k)) {
                return false;
            }
            if (!apply_endpoint_interval(a, w, &e, k, next, &ok)) {
                return false;
            }
        }
    }
    add_cond_relation(a, w, cond, truth);
    return propagate_relations(a, w);
}

/* Widen an interval whose bound moved on a delayed loop back edge. This
 * bounds fixpoint iterations for large loops; branch refinement can recover
 * the tighter bound inside the loop body after widening. */
static Interval iv_widen(Interval old_iv, Interval joined, ArgKind k) {
    Interval full = iv_full(k);
    Interval r = old_iv;
    if (iv_equal(old_iv, joined)) {
        return r;
    }
    if (kind_is_signed(k)) {
        int64_t jlo = s_of(joined.lo);
        int64_t jhi = s_of(joined.hi);
        int64_t olo = s_of(old_iv.lo);
        int64_t ohi = s_of(old_iv.hi);
        if (jlo != olo) {
            r.lo = (jlo >= 0 && olo >= 0) ? u_of(0) : full.lo;
        }
        if (jhi != ohi) {
            r.hi = (jhi <= 0 && ohi <= 0) ? u_of(0) : full.hi;
        }
    } else {
        if (joined.lo != old_iv.lo) r.lo = full.lo;
        if (joined.hi != old_iv.hi) r.hi = full.hi;
    }
    return r;
}

#define ANALYZE_WIDEN_AFTER 4u

/* Keep only relation facts known on every incoming path and still valid for
 * the merged local versions. */
static bool merge_relations(Analyzer *a, Work *dst, const Work *src,
                            bool single_pred, bool *changed) {
    RelFact keep[ANALYZE_MAX_RELS];
    uint8_t on = 0;
    uint8_t dn;
    uint8_t sn;
    uint8_t i;
    if (dst->rels == NULL || dst->nrels == NULL || src->rels == NULL ||
        src->nrels == NULL) {
        return true;
    }
    dn = *dst->nrels;
    sn = *src->nrels;
    if (single_pred) {
        /* Only one control-flow predecessor: the new state replaces stale
         * facts from earlier fixpoint visits to the same predecessor. */
        bool same = (dn == sn) &&
                    (dn == 0u ||
                     memcmp(dst->rels, src->rels,
                            (size_t)dn * sizeof(RelFact)) == 0);
        if (!same) {
            if (sn > 0u) {
                memcpy(dst->rels, src->rels,
                       (size_t)sn * sizeof(RelFact));
            }
            *dst->nrels = sn;
            *changed = true;
        }
        return true;
    }
    for (i = 0; i < dn; i++) {
        const RelFact *f = &dst->rels[i];
        uint8_t j;
        bool found = false;
        if (!rel_fact_holds(a, dst, f)) {
            continue;
        }
        for (j = 0; j < sn; j++) {
            const RelFact *g = &src->rels[j];
            if (!rel_fact_holds(a, src, g)) {
                continue;
            }
            if (origin_equal(&f->lhs, &g->lhs) &&
                origin_equal(&f->rhs, &g->rhs) &&
                f->rel == g->rel && f->kind == g->kind) {
                found = true;
                break;
            }
        }
        if (found && on < ANALYZE_MAX_RELS) {
            keep[on++] = *f;
        }
    }
    if (on != dn ||
        (on > 0u && memcmp(keep, dst->rels,
                           (size_t)on * sizeof(RelFact)) != 0)) {
        if (on > 0u) {
            memcpy(dst->rels, keep, (size_t)on * sizeof(RelFact));
        }
        *dst->nrels = on;
        *changed = true;
    }
    return true;
}

static bool merge_field_facts(Analyzer *a, Work *dst, const Work *src,
                             bool widen, bool *changed) {
    FieldFact merged[ANALYZE_MAX_FIELD_FACTS];
    uint8_t dn;
    uint8_t sn;
    uint8_t di = 0;
    uint8_t si = 0;
    uint8_t out = 0;
    (void)a;
    if (dst->ffacts == NULL || dst->nffacts == NULL ||
        src->ffacts == NULL || src->nffacts == NULL) {
        return true;
    }
    dn = *dst->nffacts;
    sn = *src->nffacts;
    while (di < dn && si < sn) {
        const FieldFact *df = &dst->ffacts[di];
        const FieldFact *sf = &src->ffacts[si];
        if (df->place < sf->place) {
            di++;
            continue;
        }
        if (sf->place < df->place) {
            si++;
            continue;
        }
        if (df->kind == sf->kind) {
            ArgKind k = (ArgKind)df->kind;
            Interval joined = iv_join(df->iv, sf->iv, k);
            if (widen) {
                joined = iv_widen(df->iv, joined, k);
            }
            if (!iv_equal(joined, iv_full(k)) &&
                out < ANALYZE_MAX_FIELD_FACTS) {
                merged[out].place = df->place;
                merged[out].kind = df->kind;
                merged[out].iv = joined;
                out++;
            }
        }
        di++;
        si++;
    }
    if (out != dn ||
        (out > 0u && memcmp(merged, dst->ffacts,
                            (size_t)out * sizeof(FieldFact)) != 0)) {
        if (out > 0u) {
            memcpy(dst->ffacts, merged, (size_t)out * sizeof(FieldFact));
        }
        *dst->nffacts = out;
        *changed = true;
    }
    return true;
}

static bool merge_state(Analyzer *a, uint32_t pc, const Work *src,
                        bool widen, bool *changed) {
    uint32_t i;
    uint32_t sp;
    if (!a->visited[pc]) {
        Work dst;
        a->visited[pc] = 1;
        a->sp[pc] = src->sp;
        work_init(a, &dst, pc);
        work_copy(&dst, src, a->nloc, a->maxd);
        *changed = true;
        return true;
    }
    sp = a->sp[pc];
    if (sp != src->sp) {
        return false;
    }
    {
        Work dst;
        work_init(a, &dst, pc);
        for (i = 0; i < sp; i++) {
            Val *dv = &dst.stack[i];
            const Val *sv = &src->stack[i];
            ArgKind k = kind_of_int_type(dv->type);
            bool d_origin_fresh;
            bool s_origin_fresh;
            bool d_cmp_fresh;
            bool s_cmp_fresh;
            if (dv->type != sv->type) {
                return false;
            }
            if (k != AK_NONE) {
                Interval joined = iv_join(dv->iv, sv->iv, k);
                if (widen) {
                    joined = iv_widen(dv->iv, joined, k);
                }
                if (!iv_equal(joined, dv->iv)) {
                    dv->iv = joined;
                    *changed = true;
                }
            }
            d_origin_fresh =
                !dv->has_origin ||
                (dv->origin_slot < a->nloc &&
                 dst.vers[dv->origin_slot] == dv->origin_ver);
            s_origin_fresh =
                !sv->has_origin ||
                (sv->origin_slot < a->nloc &&
                 src->vers[sv->origin_slot] == sv->origin_ver);
            if (dv->has_origin && sv->has_origin &&
                dv->origin_slot == sv->origin_slot &&
                dv->origin_slot < a->nloc &&
                d_origin_fresh && s_origin_fresh) {
                uint32_t old_v = dst.vers[dv->origin_slot];
                uint32_t new_v = src->vers[dv->origin_slot];
                dv->origin_ver = old_v == new_v ? old_v : UINT32_MAX;
            } else if (dv->has_origin &&
                       (!sv->has_origin || dv->origin_slot != sv->origin_slot ||
                        !d_origin_fresh || !s_origin_fresh)) {
                dv->has_origin = false;
                *changed = true;
            }
            if (dv->has_cell &&
                (!sv->has_cell || dv->cell != sv->cell)) {
                dv->has_cell = false;
                dv->cell = ANALYZE_PLACE_NONE;
                *changed = true;
            }
            if (dv->place != ANALYZE_PLACE_NONE &&
                dv->place != sv->place) {
                dv->place = ANALYZE_PLACE_NONE;
                *changed = true;
            }
            if (dv->has_cmp) {
                if (dv->cmp_lhs_cell &&
                    (!sv->cmp_lhs_cell ||
                     dv->cmp_lhs_cell_id != sv->cmp_lhs_cell_id)) {
                    dv->cmp_lhs_cell = false;
                    dv->cmp_lhs_cell_id = ANALYZE_PLACE_NONE;
                    *changed = true;
                }
                if (dv->cmp_rhs_cell &&
                    (!sv->cmp_rhs_cell ||
                     dv->cmp_rhs_cell_id != sv->cmp_rhs_cell_id)) {
                    dv->cmp_rhs_cell = false;
                    dv->cmp_rhs_cell_id = ANALYZE_PLACE_NONE;
                    *changed = true;
                }
            }
            if (dv->type == (TypeId)TID_BOOL) {
                /* Merge asymmetric when_true/when_false conditional bounds
                 * BEFORE dst.locs/dst.vers are mutated by the locals loop. */
                bool d_can_t = !dv->has_bool_const || dv->bool_const;
                bool s_can_t = !sv->has_bool_const || sv->bool_const;
                bool d_can_f = !dv->has_bool_const || !dv->bool_const;
                bool s_can_f = !sv->has_bool_const || !sv->bool_const;
                uint32_t side;
                for (side = 0; side < 2u; side++) {
                    bool truth = (side == 0u);
                    bool d_can = truth ? d_can_t : d_can_f;
                    bool s_can = truth ? s_can_t : s_can_f;
                    CondBound db[ANALYZE_MAX_COND_BOUNDS];
                    CondBound sb[ANALYZE_MAX_COND_BOUNDS];
                    CondBound merged[ANALYZE_MAX_COND_BOUNDS];
                    uint8_t ndb = 0;
                    uint8_t nsb = 0;
                    uint8_t nm = 0;
                    bool df = d_can &&
                              extract_cond_bounds(a, &dst, dv, truth, db,
                                                  &ndb);
                    bool sf = s_can &&
                              extract_cond_bounds(a, src, sv, truth, sb,
                                                  &nsb);
                    CondBound *target = truth ? dv->true_bounds
                                              : dv->false_bounds;
                    uint8_t *ntarget = truth ? &dv->ntrue : &dv->nfalse;
                    if (df && !sf) {
                        if (ndb > 0u) {
                            memcpy(merged, db,
                                   (size_t)ndb * sizeof(CondBound));
                        }
                        nm = ndb;
                    } else if (sf && !df) {
                        if (nsb > 0u) {
                            memcpy(merged, sb,
                                   (size_t)nsb * sizeof(CondBound));
                        }
                        nm = nsb;
                    } else if (df && sf) {
                        uint8_t j;
                        uint8_t m;
                        for (j = 0; j < ndb; j++) {
                            uint32_t slot = db[j].slot;
                            ArgKind bk = kind_of_int_type(
                                a->fn->local_types[slot]);
                            if (bk == AK_NONE ||
                                dst.vers[slot] != src->vers[slot]) {
                                continue;
                            }
                            for (m = 0; m < nsb; m++) {
                                if (sb[m].slot == slot &&
                                    sb[m].ver == db[j].ver) {
                                    Interval ji = iv_join(db[j].iv, sb[m].iv,
                                                          bk);
                                    if (widen) {
                                        ji = iv_widen(db[j].iv, ji, bk);
                                    }
                                    if (!iv_equal(ji, iv_full(bk)) &&
                                        nm < ANALYZE_MAX_COND_BOUNDS) {
                                        merged[nm].slot = slot;
                                        merged[nm].ver = db[j].ver;
                                        merged[nm].iv = ji;
                                        nm++;
                                    }
                                    break;
                                }
                            }
                        }
                    }
                    if (!cond_bounds_equal(target, *ntarget, merged, nm)) {
                        if (nm > 0u) {
                            memcpy(target, merged,
                                   (size_t)nm * sizeof(CondBound));
                        }
                        *ntarget = nm;
                        *changed = true;
                    }
                }
                if (dv->has_cmp &&
                    (dv->has_bool_const || sv->has_bool_const)) {
                    /* Short-circuit &&/|| merges must rely on asymmetric
                     * true_bounds/false_bounds, never symmetric has_cmp. */
                    dv->has_cmp = false;
                    *changed = true;
                }
            }
            if (dv->has_bool_const != sv->has_bool_const ||
                (dv->has_bool_const && dv->bool_const != sv->bool_const)) {
                if (dv->has_bool_const) {
                    dv->has_bool_const = false;
                    dv->bool_const = false;
                    *changed = true;
                }
            }
            d_cmp_fresh = !dv->has_cmp ||
                ((!dv->cmp_lhs_origin ||
                  (dv->cmp_lhs_slot < a->nloc &&
                   dst.vers[dv->cmp_lhs_slot] == dv->cmp_lhs_ver)) &&
                 (!dv->cmp_rhs_origin ||
                  (dv->cmp_rhs_slot < a->nloc &&
                   dst.vers[dv->cmp_rhs_slot] == dv->cmp_rhs_ver)));
            s_cmp_fresh = !sv->has_cmp ||
                ((!sv->cmp_lhs_origin ||
                  (sv->cmp_lhs_slot < a->nloc &&
                   src->vers[sv->cmp_lhs_slot] == sv->cmp_lhs_ver)) &&
                 (!sv->cmp_rhs_origin ||
                  (sv->cmp_rhs_slot < a->nloc &&
                   src->vers[sv->cmp_rhs_slot] == sv->cmp_rhs_ver)));
            if (dv->has_cmp != sv->has_cmp) {
                if (dv->has_cmp) {
                    dv->has_cmp = false;
                    *changed = true;
                }
            } else if (dv->has_cmp) {
                ArgKind ck = cmp_arg_kind(dv->cmp_op);
                bool same = d_cmp_fresh && s_cmp_fresh &&
                            ck != AK_NONE && dv->cmp_op == sv->cmp_op &&
                            dv->cmp_lhs_origin == sv->cmp_lhs_origin &&
                            dv->cmp_rhs_origin == sv->cmp_rhs_origin &&
                            (!dv->cmp_lhs_origin ||
                             dv->cmp_lhs_slot == sv->cmp_lhs_slot) &&
                            (!dv->cmp_rhs_origin ||
                             dv->cmp_rhs_slot == sv->cmp_rhs_slot);
                if (!same) {
                    dv->has_cmp = false;
                    *changed = true;
                } else {
                    Interval li = iv_join(dv->cmp_lhs_iv, sv->cmp_lhs_iv, ck);
                    Interval ri = iv_join(dv->cmp_rhs_iv, sv->cmp_rhs_iv, ck);
                    if (widen) {
                        li = iv_widen(dv->cmp_lhs_iv, li, ck);
                        ri = iv_widen(dv->cmp_rhs_iv, ri, ck);
                    }
                    if (!iv_equal(li, dv->cmp_lhs_iv) ||
                        !iv_equal(ri, dv->cmp_rhs_iv)) {
                        dv->cmp_lhs_iv = li;
                        dv->cmp_rhs_iv = ri;
                        *changed = true;
                    }
                    if (dv->cmp_lhs_origin &&
                        dv->cmp_lhs_slot < a->nloc) {
                        uint32_t old_v = dst.vers[dv->cmp_lhs_slot];
                        uint32_t new_v = src->vers[dv->cmp_lhs_slot];
                        dv->cmp_lhs_ver = old_v == new_v ? old_v : UINT32_MAX;
                    }
                    if (dv->cmp_rhs_origin &&
                        dv->cmp_rhs_slot < a->nloc) {
                        uint32_t old_v = dst.vers[dv->cmp_rhs_slot];
                        uint32_t new_v = src->vers[dv->cmp_rhs_slot];
                        dv->cmp_rhs_ver = old_v == new_v ? old_v : UINT32_MAX;
                    }
                }
            }
        }
        for (i = 0; i < a->nint; i++) {
            uint32_t slot = a->int_slots[i];
            ArgKind k = (ArgKind)kind_of_int_type(a->fn->local_types[slot]);
            Interval joined;
            if (dst.locs[slot].lo == src->locs[slot].lo &&
                dst.locs[slot].hi == src->locs[slot].hi &&
                dst.vers[slot] == src->vers[slot]) {
                continue;
            }
            joined = iv_join(dst.locs[slot], src->locs[slot], k);
            if (widen) {
                joined = iv_widen(dst.locs[slot], joined, k);
            }
            if (!iv_equal(joined, dst.locs[slot])) {
                dst.locs[slot] = joined;
                *changed = true;
            }
            if (dst.vers[slot] != src->vers[slot] &&
                dst.vers[slot] != UINT32_MAX) {
                dst.vers[slot] = UINT32_MAX;
                *changed = true;
            }
        }
        for (i = 0; i < a->nloc; i++) {
            if (dst.lplace != NULL && src->lplace != NULL &&
                dst.lplace[i] != src->lplace[i] &&
                dst.lplace[i] != ANALYZE_PLACE_NONE) {
                dst.lplace[i] = ANALYZE_PLACE_NONE;
                *changed = true;
            }
        }
        if (!merge_field_facts(a, &dst, src, widen, changed)) {
            return false;
        }
        /* Prune any conditional bounds whose version no longer matches
         * dst.vers[slot] after the locals merge. */
        for (i = 0; i < sp; i++) {
            Val *dv = &dst.stack[i];
            uint32_t side;
            if (dv->type != (TypeId)TID_BOOL) {
                continue;
            }
            for (side = 0; side < 2u; side++) {
                CondBound *bounds = (side == 0u) ? dv->true_bounds
                                                 : dv->false_bounds;
                uint8_t *cnt = (side == 0u) ? &dv->ntrue : &dv->nfalse;
                uint8_t rd;
                uint8_t wr = 0;
                for (rd = 0; rd < *cnt; rd++) {
                    uint32_t slot = bounds[rd].slot;
                    if (slot < a->nloc && !a->escaped[slot] &&
                        dst.vers[slot] == bounds[rd].ver) {
                        bounds[wr++] = bounds[rd];
                    }
                }
                if (wr != *cnt) {
                    *cnt = wr;
                    *changed = true;
                }
            }
        }
        if (!merge_relations(a, &dst, src, !a->multi_pred[pc], changed)) {
            return false;
        }
    }
    return true;
}

static bool enqueue(Analyzer *a, uint32_t pc) {
    if (a->in_queue[pc]) return true;
    if (a->qcount >= a->npc) {
        return false;
    }
    a->queue[a->qtail] = pc;
    a->qtail = (a->qtail + 1u) % a->npc;
    a->qcount++;
    a->in_queue[pc] = 1;
    return true;
}

static bool propagate(Analyzer *a, uint32_t from, uint32_t to, const Work *w) {
    bool changed = false;
    bool widen;
    if (to >= a->npc) return false;
    if (a->first_pred[to] == UINT32_MAX) {
        a->first_pred[to] = from;
    } else if (a->first_pred[to] != from) {
        a->multi_pred[to] = 1;
    }
    widen = to <= from && a->visits[to] >= ANALYZE_WIDEN_AFTER;
    if (!merge_state(a, to, w, widen, &changed)) {
        (void)from;
        return false;
    }
    if (changed) {
        if (!enqueue(a, to)) return false;
    }
    return true;
}

static void val_set_binary_cmp(Val *out, BcOp op, const Val *lhs,
                               const Val *rhs) {
    val_clear(out, (TypeId)TID_BOOL);
    out->has_cmp = true;
    out->cmp_op = op;
    out->cmp_lhs_iv = lhs->iv;
    out->cmp_rhs_iv = rhs->iv;
    out->cmp_lhs_origin = lhs->has_origin;
    out->cmp_lhs_slot = lhs->origin_slot;
    out->cmp_lhs_ver = lhs->origin_ver;
    out->cmp_lhs_cell = lhs->has_cell;
    out->cmp_lhs_cell_id = lhs->cell;
    out->cmp_rhs_origin = rhs->has_origin;
    out->cmp_rhs_slot = rhs->origin_slot;
    out->cmp_rhs_ver = rhs->origin_ver;
    out->cmp_rhs_cell = rhs->has_cell;
    out->cmp_rhs_cell_id = rhs->cell;
}

static bool exec_step(Analyzer *a, uint32_t pc, Work *w) {
    const BcModule *mod = a->mod;
    const BcFunction *fn = a->fn;
    const BcInstr *ins = &fn->code[pc];
    BcOp op = (BcOp)ins->op;
    Val lhs;
    Val rhs;
    Val out;
    uint32_t slot;

    switch (op) {
    case BC_NOP:
        return true;
    case BC_PUSH_I32: {
        int32_t v = (int32_t)(uint32_t)ins->imm;
        return push_val(w, val_int((TypeId)TID_I32, iv_const_i((int64_t)v)),
                        a->maxd);
    }
    case BC_PUSH_I64:
        return push_val(w, val_int((TypeId)TID_I64,
                                   iv_const_i(s_of(ins->imm))), a->maxd);
    case BC_PUSH_U32:
        return push_val(w, val_int((TypeId)TID_U32,
                                   iv_const_u((uint64_t)(uint32_t)ins->imm)),
                        a->maxd);
    case BC_PUSH_U64:
        return push_val(w, val_int((TypeId)TID_U64, iv_const_u(ins->imm)),
                        a->maxd);
    case BC_PUSH_I8:
        return push_val(w, val_top((TypeId)TID_I8), a->maxd);
    case BC_PUSH_U8:
        return push_val(w, val_top((TypeId)TID_U8), a->maxd);
    case BC_PUSH_F32:
        return push_val(w, val_top((TypeId)TID_F32), a->maxd);
    case BC_PUSH_F64:
        return push_val(w, val_top((TypeId)TID_F64), a->maxd);
    case BC_PUSH_BOOL: {
        Val v = val_top((TypeId)TID_BOOL);
        v.has_bool_const = true;
        v.bool_const = (ins->imm != 0u);
        return push_val(w, v, a->maxd);
    }
    case BC_PUSH_STR:
        return push_val(w, val_top((TypeId)TID_STR), a->maxd);
    case BC_LOAD: {
        TypeId t;
        Val v;
        TypeKind tk;
        slot = ins->operand;
        if (slot >= a->nloc) return false;
        t = fn->local_types[slot];
        v = val_top(t);
        tk = value_type_kind(a, t);
        if (kind_of_int_type(t) != AK_NONE) {
            if (!a->escaped[slot]) {
                v.iv = w->locs[slot];
                v.has_origin = true;
                v.origin_slot = slot;
                v.origin_ver = w->vers[slot];
                if (w->lplace != NULL &&
                    w->lplace[slot] != ANALYZE_PLACE_NONE) {
                    v.has_cell = true;
                    v.cell = w->lplace[slot];
                    v.place = w->lplace[slot];
                }
            }
        } else if (tk == TY_REF_SHARED || tk == TY_REF_MUT) {
            if (w->lplace != NULL) {
                v.place = w->lplace[slot];
            }
        } else if (tk == TY_STRUCT || tk == TY_ENUM || tk == TY_ARRAY) {
            v.place = place_local_root(a, slot);
        }
        return push_val(w, v, a->maxd);
    }
    case BC_STORE: {
        TypeId t;
        ArgKind k;
        TypeKind tk;
        uint32_t si;
        uint32_t new_ver;
        slot = ins->operand;
        if (slot >= a->nloc || !pop_val(w, &lhs)) return false;
        t = fn->local_types[slot];
        k = kind_of_int_type(t);
        tk = value_type_kind(a, t);
        if (k != AK_NONE) {
            if (a->escaped[slot]) {
                invalidate_cells(a, w, place_local_root(a, slot));
                w->locs[slot] = iv_full(k);
                if (w->lplace != NULL) {
                    w->lplace[slot] = ANALYZE_PLACE_NONE;
                }
            } else if (kind_of_int_type(lhs.type) == k) {
                w->locs[slot] = iv_clamp(lhs.iv, k);
                if (w->lplace != NULL) {
                    uint32_t c = lhs.has_cell &&
                        lhs.cell < a->nplaces ? lhs.cell
                                              : ANALYZE_PLACE_NONE;
                    w->lplace[slot] = c;
                }
            } else {
                w->locs[slot] = iv_full(k);
                if (w->lplace != NULL) {
                    w->lplace[slot] = ANALYZE_PLACE_NONE;
                }
            }
        } else if (tk == TY_REF_SHARED || tk == TY_REF_MUT) {
            if (w->lplace != NULL) {
                w->lplace[slot] = lhs.place;
            }
        } else if (tk == TY_STRUCT || tk == TY_ENUM || tk == TY_ARRAY) {
            invalidate_cells(a, w, place_local_root(a, slot));
            if (w->lplace != NULL) {
                w->lplace[slot] = ANALYZE_PLACE_NONE;
            }
        } else if (w->lplace != NULL) {
            w->lplace[slot] = ANALYZE_PLACE_NONE;
        }
        if (w->vers[slot] == UINT32_MAX) {
            new_ver = UINT32_MAX;
        } else if (w->vers[slot] >= UINT32_MAX - 1u) {
            w->vers[slot] = UINT32_MAX;
            new_ver = UINT32_MAX;
        } else {
            w->vers[slot]++;
            new_ver = w->vers[slot];
        }
        /* Storing invalidates any stack value still claiming to be the
         * local's current value or a comparison of it, regardless of
         * generation wrap/saturation. */
        for (si = 0; si < w->sp; si++) {
            Val *v = &w->stack[si];
            if (v->has_origin && v->origin_slot == slot) {
                v->has_origin = false;
            }
            if (v->has_cmp) {
                if (v->cmp_lhs_origin && v->cmp_lhs_slot == slot) {
                    v->cmp_lhs_origin = false;
                }
                if (v->cmp_rhs_origin && v->cmp_rhs_slot == slot) {
                    v->cmp_rhs_origin = false;
                }
            }
            cond_bounds_strip_slot(v->true_bounds, &v->ntrue, slot);
            cond_bounds_strip_slot(v->false_bounds, &v->nfalse, slot);
        }
        rels_strip_slot(w, slot);
        if (k != AK_NONE && !a->escaped[slot] &&
            kind_of_int_type(lhs.type) == k) {
            Origin dst;
            Origin src[2];
            uint8_t ns;
            uint8_t oi;
            dst.kind = (uint8_t)ANALYZE_ORIGIN_LOCAL;
            dst.id = slot;
            dst.ver = new_ver;
            ns = val_origins(a, w, lhs.has_origin, lhs.origin_slot,
                             lhs.origin_ver, lhs.has_cell, lhs.cell, k,
                             src);
            for (oi = 0; oi < ns; oi++) {
                if (src[oi].kind == (uint8_t)ANALYZE_ORIGIN_LOCAL &&
                    src[oi].id == slot) {
                    continue;
                }
                add_origin_relation(w, dst, src[oi], (uint8_t)REL_EQ, k);
            }
        }
        return true;
    }
    case BC_POP:
        return pop_any(w);
    case BC_GLOBAL_LOAD: {
        uint32_t gi = ins->operand;
        TypeId t;
        TypeKind tk;
        Val v;
        if (gi >= mod->nglobals) return false;
        t = mod->globals[gi].type;
        tk = value_type_kind(a, t);
        v = val_top(t);
        if (tk == TY_STRUCT || tk == TY_ENUM || tk == TY_ARRAY) {
            v.place = place_global_root(a, gi);
        }
        return push_val(w, v, a->maxd);
    }
    case BC_GLOBAL_STORE: {
        TypeId t;
        TypeKind tk;
        if (ins->operand >= mod->nglobals) return false;
        if (!pop_val(w, &lhs)) return false;
        t = mod->globals[ins->operand].type;
        tk = value_type_kind(a, t);
        if (tk == TY_STRUCT || tk == TY_ENUM || tk == TY_ARRAY) {
            invalidate_cells(a, w, place_global_root(a, ins->operand));
        } else if (tk == TY_REF_SHARED || tk == TY_REF_MUT) {
            invalidate_cells(a, w, place_global_root(a, ins->operand));
        }
        return true;
    }
    case BC_NEG_I32:
    case BC_NEG_I64: {
        ArgKind k = op == BC_NEG_I32 ? AK_I32 : AK_I64;
        Interval iv;
        bool safe;
        if (!pop_val(w, &lhs)) return false;
        iv = lhs.type == type_of_kind(k) ? lhs.iv : iv_full(k);
        iv = iv_clamp(iv, k);
        safe = !iv_empty(iv, k) && iv_slo(iv) > kind_smin(k);
        if (safe) {
            int64_t nlo = -iv_shi(iv);
            int64_t nhi = -iv_slo(iv);
            out = val_int(type_of_kind(k),
                          (Interval){ u_of(nlo), u_of(nhi) });
            set_flag(a, pc, BC_PROOF_OVERFLOW);
        } else {
            out = val_top(type_of_kind(k));
        }
        return push_val(w, out, a->maxd);
    }
    case BC_NEG_F32:
        if (!pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_F32), a->maxd);
    case BC_NEG_F64:
        if (!pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_F64), a->maxd);
    case BC_ADD_F32: case BC_SUB_F32: case BC_MUL_F32: case BC_DIV_F32:
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_F32), a->maxd);
    case BC_ADD_F64: case BC_SUB_F64: case BC_MUL_F64: case BC_DIV_F64:
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_F64), a->maxd);
    case BC_EQ_F32: case BC_NE_F32: case BC_LT_F32: case BC_LE_F32:
    case BC_GT_F32: case BC_GE_F32:
    case BC_EQ_F64: case BC_NE_F64: case BC_LT_F64: case BC_LE_F64:
    case BC_GT_F64: case BC_GE_F64:
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_BOOL), a->maxd);
    case BC_NOT_BOOL: {
        Val v = val_top((TypeId)TID_BOOL);
        if (!pop_val(w, &lhs)) return false;
        if (lhs.has_bool_const) {
            v.has_bool_const = true;
            v.bool_const = !lhs.bool_const;
        }
        if (!extract_cond_bounds(a, w, &lhs, false, v.true_bounds,
                                 &v.ntrue)) {
            v.ntrue = 0;
        }
        if (!extract_cond_bounds(a, w, &lhs, true, v.false_bounds,
                                 &v.nfalse)) {
            v.nfalse = 0;
        }
        v.has_cmp = false;
        return push_val(w, v, a->maxd);
    }
    case BC_ADD_I32: case BC_SUB_I32: case BC_MUL_I32:
    case BC_DIV_I32: case BC_MOD_I32:
    case BC_ADD_I64: case BC_SUB_I64: case BC_MUL_I64:
    case BC_DIV_I64: case BC_MOD_I64:
    case BC_ADD_U32: case BC_SUB_U32: case BC_MUL_U32:
    case BC_DIV_U32: case BC_MOD_U32:
    case BC_ADD_U64: case BC_SUB_U64: case BC_MUL_U64:
    case BC_DIV_U64: case BC_MOD_U64: {
        ArgKind k = AK_U64;
        TypeId rt = (TypeId)TID_U64;
        Interval aiv;
        Interval biv;
        switch (op) {
        case BC_ADD_I32: case BC_SUB_I32: case BC_MUL_I32:
        case BC_DIV_I32: case BC_MOD_I32:
            k = AK_I32; rt = (TypeId)TID_I32; break;
        case BC_ADD_I64: case BC_SUB_I64: case BC_MUL_I64:
        case BC_DIV_I64: case BC_MOD_I64:
            k = AK_I64; rt = (TypeId)TID_I64; break;
        case BC_ADD_U32: case BC_SUB_U32: case BC_MUL_U32:
        case BC_DIV_U32: case BC_MOD_U32:
            k = AK_U32; rt = (TypeId)TID_U32; break;
        default:
            k = AK_U64; rt = (TypeId)TID_U64; break;
        }
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        aiv = lhs.type == type_of_kind(k) ? lhs.iv : iv_full(k);
        biv = rhs.type == type_of_kind(k) ? rhs.iv : iv_full(k);
        aiv = iv_clamp(aiv, k);
        biv = iv_clamp(biv, k);
        out = val_top(rt);
        if (op == BC_ADD_I32 || op == BC_SUB_I32 || op == BC_MUL_I32 ||
            op == BC_ADD_I64 || op == BC_SUB_I64 || op == BC_MUL_I64) {
            int64_t rlo = 0;
            int64_t rhi = 0;
            bool safe;
            if (op == BC_ADD_I32 || op == BC_ADD_I64) {
                safe = safe_signed_add(k, iv_slo(aiv), iv_shi(aiv),
                                       iv_slo(biv), iv_shi(biv), &rlo, &rhi);
            } else if (op == BC_SUB_I32 || op == BC_SUB_I64) {
                safe = safe_signed_sub(k, iv_slo(aiv), iv_shi(aiv),
                                       iv_slo(biv), iv_shi(biv), &rlo, &rhi);
            } else {
                safe = safe_signed_mul(k, iv_slo(aiv), iv_shi(aiv),
                                       iv_slo(biv), iv_shi(biv), &rlo, &rhi);
            }
            if (safe) {
                out.iv = (Interval){ u_of(rlo), u_of(rhi) };
                set_flag(a, pc, BC_PROOF_OVERFLOW);
            } else {
                out.iv = signed_arith_fallback(k, op, aiv, biv);
            }
        } else if (op == BC_DIV_I32 || op == BC_MOD_I32 ||
                   op == BC_DIV_I64 || op == BC_MOD_I64 ||
                   op == BC_DIV_U32 || op == BC_MOD_U32 ||
                   op == BC_DIV_U64 || op == BC_MOD_U64) {
            if (div_interval_safe(k, aiv, biv)) {
                set_flag(a, pc, BC_PROOF_DIV);
                {
                    Interval diviv;
                    if (divmod_interval(k, op, aiv, biv, &diviv)) {
                        out.iv = diviv;
                    }
                }
            }
        } else {
            out.iv = unsigned_arith_interval(k, op, aiv, biv);
        }
        return push_val(w, out, a->maxd);
    }
    case BC_EQ_I32: case BC_NE_I32: case BC_LT_I32: case BC_LE_I32:
    case BC_GT_I32: case BC_GE_I32:
    case BC_EQ_I64: case BC_NE_I64: case BC_LT_I64: case BC_LE_I64:
    case BC_GT_I64: case BC_GE_I64:
    case BC_EQ_U32: case BC_NE_U32: case BC_LT_U32: case BC_LE_U32:
    case BC_GT_U32: case BC_GE_U32:
    case BC_EQ_U64: case BC_NE_U64: case BC_LT_U64: case BC_LE_U64:
    case BC_GT_U64: case BC_GE_U64:
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        val_set_binary_cmp(&out, op, &lhs, &rhs);
        return push_val(w, out, a->maxd);
    case BC_EQ_BOOL: case BC_NE_BOOL:
    case BC_EQ_STR: case BC_NE_STR:
    case BC_LT_STR: case BC_LE_STR: case BC_GT_STR: case BC_GE_STR:
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_BOOL), a->maxd);
    case BC_STR_GET:
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_I32), a->maxd);
    case BC_CHK_SHIFT8:
        if (!pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_I32), a->maxd);
    case BC_I8_MOD:
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_I8), a->maxd);
    case BC_STR_FROM:
        if (!pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_STR), a->maxd);
    case BC_AND_I32: case BC_AND_I64:
    case BC_AND_U32: case BC_AND_U64:
    case BC_OR_I32: case BC_OR_I64:
    case BC_OR_U32: case BC_OR_U64:
    case BC_XOR_I32: case BC_XOR_I64:
    case BC_XOR_U32: case BC_XOR_U64:
    case BC_SHL_I32: case BC_SHL_I64:
    case BC_SHL_U32: case BC_SHL_U64:
    case BC_SHR_I32: case BC_SHR_I64:
    case BC_SHR_U32: case BC_SHR_U64:
    case BC_BITNOT_I32: case BC_BITNOT_I64:
    case BC_BITNOT_U32: case BC_BITNOT_U64: {
        bool is_unary = false;
        TypeId bt = bitwise_result_type(op, &is_unary);
        if (is_unary) {
            if (!pop_val(w, &lhs)) return false;
        } else if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) {
            return false;
        }
        return push_val(w, val_top(bt), a->maxd);
    }
    case BC_CAST: {
        TypeId dst = (TypeId)ins->operand;
        ArgKind dk = kind_of_int_type(dst);
        ArgKind sk;
        Interval iv;
        TypeKind dkt;
        TypeKind skt;
        if (!pop_val(w, &lhs)) return false;
        out = val_top(dst);
        dkt = value_type_kind(a, dst);
        skt = value_type_kind(a, lhs.type);
        if ((dkt == TY_REF_SHARED || dkt == TY_REF_MUT ||
             dkt == TY_PTR || dkt == TY_PTR_MUT) &&
            (skt == TY_REF_SHARED || skt == TY_REF_MUT ||
             skt == TY_PTR || skt == TY_PTR_MUT)) {
            out.place = lhs.place;
        } else if (dst == lhs.type) {
            out.place = lhs.place;
            out.has_cell = lhs.has_cell;
            out.cell = lhs.cell;
            out.has_origin = lhs.has_origin;
            out.origin_slot = lhs.origin_slot;
            out.origin_ver = lhs.origin_ver;
        }
        sk = kind_of_int_type(lhs.type);
        if (dk != AK_NONE && sk != AK_NONE) {
            iv = iv_clamp(lhs.iv, sk);
            if (!iv_empty(iv, sk)) {
                if (kind_is_signed(sk) && !kind_is_signed(dk)) {
                    if (iv_slo(iv) >= 0) {
                        uint64_t ulo = (uint64_t)iv_slo(iv);
                        uint64_t uhi = (uint64_t)iv_shi(iv);
                        if (uhi <= kind_umax(dk)) {
                            out.iv = (Interval){ ulo, uhi };
                        }
                    }
                } else if (!kind_is_signed(sk) && kind_is_signed(dk)) {
                    if (iv.hi <= (uint64_t)kind_smax(dk)) {
                        out.iv = (Interval){ u_of((int64_t)iv.lo),
                                             u_of((int64_t)iv.hi) };
                    }
                } else if (kind_is_signed(sk)) {
                    int64_t lo = iv_slo(iv);
                    int64_t hi = iv_shi(iv);
                    if (lo < kind_smin(dk)) lo = kind_smin(dk);
                    if (hi > kind_smax(dk)) hi = kind_smax(dk);
                    if (lo <= hi) {
                        out.iv = (Interval){ u_of(lo), u_of(hi) };
                    }
                } else if (iv.hi <= kind_umax(dk)) {
                    out.iv = iv;
                }
            }
        }
        return push_val(w, out, a->maxd);
    }
    case BC_ARRAY_NEW: {
        const BcTypeDef *td;
        uint32_t i;
        if (ins->operand >= mod->ntypes) return false;
        td = &mod->types[ins->operand];
        for (i = 0; i < td->array_len; i++) {
            if (!pop_any(w)) return false;
        }
        return push_val(w, val_top((TypeId)ins->operand), a->maxd);
    }
    case BC_ARRAY_GET:
    case BC_ARRAY_GET_NC: {
        const BcTypeDef *td;
        if (ins->operand >= mod->ntypes) return false;
        td = &mod->types[ins->operand];
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        if (rhs.type == (TypeId)TID_I64) {
            Interval idx = iv_clamp(rhs.iv, AK_I64);
            if (!iv_empty(idx, AK_I64) && iv_slo(idx) >= 0 &&
                (uint64_t)iv_shi(idx) < (uint64_t)td->array_len) {
                set_flag(a, pc, BC_PROOF_BOUNDS);
            }
        }
        return push_val(w, val_top(td->base), a->maxd);
    }
    case BC_ARRAY_SET_LOCAL:
    case BC_ARRAY_SET_LOCAL_NC: {
        const BcTypeDef *td;
        if (ins->operand >= mod->ntypes) return false;
        td = &mod->types[ins->operand];
        if (!pop_val(w, &lhs) || !pop_val(w, &rhs)) return false;
        if (rhs.type == (TypeId)TID_I64) {
            Interval idx = iv_clamp(rhs.iv, AK_I64);
            if (!iv_empty(idx, AK_I64) && iv_slo(idx) >= 0 &&
                (uint64_t)iv_shi(idx) < (uint64_t)td->array_len) {
                set_flag(a, pc, BC_PROOF_BOUNDS);
            }
        }
        (void)td;
        return true;
    }
    case BC_FIELD_GET: {
        TypeId st = (TypeId)ins->operand;
        uint32_t field = (uint32_t)ins->imm;
        TypeId t;
        TypeKind tk;
        ArgKind ik;
        uint32_t target = ANALYZE_PLACE_NONE;
        if (ins->operand >= mod->ntypes ||
            ins->imm >= mod->types[st].nfields) {
            return false;
        }
        if (!pop_val(w, &lhs)) return false;
        t = mod->types[st].field_types[field];
        tk = value_type_kind(a, t);
        ik = kind_of_int_type(t);
        out = val_top(t);
        if (lhs.place != ANALYZE_PLACE_NONE) {
            target = place_field(a, lhs.place, (uint32_t)st, field);
        }
        if (ik != AK_NONE) {
            if (target != ANALYZE_PLACE_NONE) {
                Interval civ;
                out.place = target;
                out.has_cell = true;
                out.cell = target;
                if (field_fact_get(w, target, ik, &civ)) {
                    out.iv = civ;
                }
            }
        } else if (tk == TY_STRUCT || tk == TY_ENUM || tk == TY_ARRAY) {
            out.place = target;
        } else if (tk == TY_REF_SHARED || tk == TY_REF_MUT ||
                   tk == TY_PTR || tk == TY_PTR_MUT) {
            out.place = place_deref(a, target);
        }
        return push_val(w, out, a->maxd);
    }
    case BC_DEREF_LOAD: {
        TypeId t;
        TypeKind tk;
        ArgKind ik;
        if (!pop_val(w, &lhs)) return false;
        if (lhs.type >= mod->ntypes) return false;
        t = mod->types[lhs.type].base;
        tk = value_type_kind(a, t);
        ik = kind_of_int_type(t);
        out = val_top(t);
        if (ik != AK_NONE) {
            if (lhs.place != ANALYZE_PLACE_NONE) {
                Interval civ;
                out.place = lhs.place;
                out.has_cell = true;
                out.cell = lhs.place;
                if (field_fact_get(w, lhs.place, ik, &civ)) {
                    out.iv = civ;
                }
            }
        } else if (tk == TY_STRUCT || tk == TY_ENUM || tk == TY_ARRAY) {
            out.place = lhs.place;
        } else if (tk == TY_REF_SHARED || tk == TY_REF_MUT) {
            out.place = place_deref(a, lhs.place);
        }
        return push_val(w, out, a->maxd);
    }
    case BC_ENUM_PAYLOAD:
    case BC_ENUM_TAG: {
        TypeId t = (TypeId)TID_VOID;
        if (!pop_val(w, &lhs)) return false;
        if (op == BC_ENUM_PAYLOAD) {
            uint32_t variant = (uint32_t)(ins->imm & UINT32_MAX);
            uint32_t field = (uint32_t)(ins->imm >> 32);
            if (ins->operand >= mod->ntypes ||
                variant >= mod->types[ins->operand].nvariants ||
                field >= mod->types[ins->operand].variants[variant].nfields)
                return false;
            t = mod->types[ins->operand].variants[variant].field_types[field];
        } else {
            t = (TypeId)TID_U32;
        }
        return push_val(w, val_top(t), a->maxd);
    }
    case BC_FIELD_SET:
    case BC_FIELD_SET_REF: {
        TypeId st = (TypeId)ins->operand;
        uint32_t field = (uint32_t)(op == BC_FIELD_SET ? ins->imm
                                                       : ins->imm);
        TypeId ft;
        uint32_t target = ANALYZE_PLACE_NONE;
        if (ins->operand >= mod->ntypes ||
            field >= mod->types[st].nfields) {
            return false;
        }
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        ft = mod->types[st].field_types[field];
        if (lhs.place != ANALYZE_PLACE_NONE) {
            target = place_field(a, lhs.place, (uint32_t)st, field);
        }
        write_cell(a, w, target, ft, &rhs);
        return true;
    }
    case BC_DEREF_STORE: {
        TypeId t;
        TypeKind rk;
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        if (lhs.type >= mod->ntypes) return false;
        rk = value_type_kind(a, lhs.type);
        t = mod->types[lhs.type].base;
        if (rk != TY_REF_MUT) {
            invalidate_cells(a, w, ANALYZE_PLACE_NONE);
        } else {
            write_cell(a, w, lhs.place, t, &rhs);
        }
        return true;
    }
    case BC_FIELD_SET_LOCAL: {
        uint32_t field = (uint32_t)(ins->imm >> 32);
        uint32_t local_slot = (uint32_t)(ins->imm & UINT32_MAX);
        TypeId st = (TypeId)ins->operand;
        TypeId ft;
        uint32_t target = ANALYZE_PLACE_NONE;
        if (ins->operand >= mod->ntypes ||
            field >= mod->types[st].nfields || local_slot >= a->nloc) {
            return false;
        }
        if (!pop_val(w, &lhs)) return false;
        ft = mod->types[st].field_types[field];
        target = place_field(a, place_local_root(a, local_slot), (uint32_t)st,
                             field);
        write_cell(a, w, target, ft, &lhs);
        return true;
    }
    case BC_ZERO:
        if (ins->operand >= mod->ntypes) return false;
        return push_val(w, val_top((TypeId)ins->operand), a->maxd);
    case BC_ENUM_NEW:
    case BC_STRUCT_NEW: {
        const BcTypeDef *td;
        uint32_t count;
        uint32_t i;
        if (ins->operand >= mod->ntypes) return false;
        td = &mod->types[ins->operand];
        if (op == BC_STRUCT_NEW) {
            count = td->nfields;
        } else {
            uint32_t variant = (uint32_t)(ins->imm & UINT32_MAX);
            if (variant >= td->nvariants) return false;
            count = td->variants[variant].nfields;
        }
        for (i = 0; i < count; i++) {
            if (!pop_any(w)) return false;
        }
        return push_val(w, val_top((TypeId)ins->operand), a->maxd);
    }
    case BC_MAKE_REF: {
        TypeId found;
        Val v;
        if (ins->operand >= a->nloc) return false;
        found = bc_ref_type(mod, fn->local_types[ins->operand],
                            (ins->imm & 1u) != 0u);
        if (found == (TypeId)TID_INVALID) return false;
        v = val_top(found);
        v.place = place_local_root(a, ins->operand);
        return push_val(w, v, a->maxd);
    }
    case BC_MAKE_GLOBAL_REF: {
        TypeId found;
        Val v;
        if (ins->operand >= mod->nglobals) return false;
        found = bc_ref_type(mod, mod->globals[ins->operand].type,
                            (ins->imm & 1u) != 0u);
        if (found == (TypeId)TID_INVALID) return false;
        v = val_top(found);
        v.place = place_global_root(a, ins->operand);
        return push_val(w, v, a->maxd);
    }
    case BC_MAKE_SLICE:
        return push_val(w, val_top((TypeId)ins->operand), a->maxd);
    case BC_SLICE_NEW: {
        uint32_t ai;
        for (ai = 0; ai < (uint32_t)ins->imm; ai++) {
            if (!pop_any(w)) return false;
        }
        return push_val(w, val_top((TypeId)ins->operand), a->maxd);
    }
    case BC_SLICE_GET: {
        TypeId elem;
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        if (lhs.type >= mod->ntypes) return false;
        elem = mod->types[lhs.type].base;
        return push_val(w, val_top(elem), a->maxd);
    }
    case BC_SLICE_REF: {
        TypeId st = (TypeId)ins->operand;
        TypeId ref_ty;
        const BcTypeDef *td;
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        if (st >= mod->ntypes) return false;
        td = &mod->types[st];
        if ((td->kind != (uint32_t)TY_SLICE_SHARED &&
             td->kind != (uint32_t)TY_SLICE_MUT) ||
            (ins->imm & ~UINT64_C(1)) != 0 ||
            ((ins->imm & 1u) != 0 &&
             td->kind != (uint32_t)TY_SLICE_MUT)) {
            return false;
        }
        ref_ty = bc_ref_type(mod, td->base, (ins->imm & 1u) != 0);
        if (ref_ty == (TypeId)TID_INVALID) return false;
        return push_val(w, val_top(ref_ty), a->maxd);
    }
    case BC_SLICE_SET:
        if (!pop_val(w, &out) || !pop_val(w, &rhs) ||
            !pop_val(w, &lhs)) {
            return false;
        }
        return true;
    case BC_SLICE_RANGE: {
        TypeId st;
        if (!pop_val(w, &out) || !pop_val(w, &rhs) ||
            !pop_val(w, &lhs)) {
            return false;
        }
        st = lhs.type;
        if (st >= mod->ntypes) return false;
        return push_val(w, val_top(st), a->maxd);
    }
    case BC_SLICE_LEN:
        if (!pop_val(w, &lhs)) return false;
        return push_val(w, val_top((TypeId)TID_I64), a->maxd);
    case BC_VEC_SLICE: {
        if ((ins->imm & 2u) != 0 && !pop_val(w, &rhs)) return false;
        if ((ins->imm & 1u) != 0 && !pop_val(w, &rhs)) return false;
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        if (ins->operand >= mod->ntypes) return false;
        return push_val(w, val_top((TypeId)ins->operand), a->maxd);
    }
    case BC_PTR_NULL:
        return push_val(w, val_top((TypeId)ins->operand), a->maxd);
    case BC_PTR_ADD:
    case BC_PTR_SUB: {
        TypeId pt = (TypeId)ins->operand;
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        if (pt >= mod->ntypes) return false;
        return push_val(w, val_top(pt), a->maxd);
    }
    case BC_JMP:
        return true;
    case BC_JMP_IF_FALSE:
    case BC_JMP_IF_TRUE:
        return true; /* handled by caller */
    case BC_CALL: {
        const BcFunction *callee;
        uint32_t i;
        if (ins->operand >= mod->nfuncs) return false;
        callee = &mod->funcs[ins->operand];
        for (i = 0; i < callee->nparams; i++) {
            if (!pop_any(w)) return false;
        }
        invalidate_cells(a, w, ANALYZE_PLACE_NONE);
        if (callee->ret_type != (TypeId)TID_VOID) {
            if (!push_val(w, val_top(callee->ret_type), a->maxd)) return false;
        }
        return true;
    }
    case BC_CALL_BUILTIN: {
        uint32_t np = 0;
        TypeId rty = TID_VOID;
        uint32_t i;
        if (ins->operand >= (uint32_t)BI_COUNT) return false;
        if (!bc_builtin_shape(mod, ins->operand, ins->imm, &np, &rty)) {
            return false;
        }
        for (i = 0; i < np; i++) {
            if (!pop_any(w)) return false;
        }
        if (ins->operand != (uint32_t)BI_ASSERT) {
            invalidate_cells(a, w, ANALYZE_PLACE_NONE);
        }
        if (rty != (TypeId)TID_VOID) {
            if (!push_val(w, val_top(rty), a->maxd)) return false;
        }
        /* Builtins may write through escaped reference locals, which are
         * kept at full range throughout the analysis. */
        return true;
    }
    case BC_PUSH_FN:
        return push_val(w, val_top((TypeId)ins->imm), a->maxd);
    case BC_CALL_INDIRECT: {
        const BcTypeDef *td;
        uint32_t i;
        if (ins->operand >= mod->ntypes) return false;
        td = &mod->types[ins->operand];
        for (i = 0; i < td->nfields; i++) {
            if (!pop_any(w)) return false;
        }
        if (!pop_any(w)) return false;
        invalidate_cells(a, w, ANALYZE_PLACE_NONE);
        if (td->base != (TypeId)TID_VOID) {
            return push_val(w, val_top(td->base), a->maxd);
        }
        return true;
    }
    case BC_SPAWN: {
        uint32_t n = (uint32_t)(ins->imm & BC_SPAWN_NARGS_MASK);
        uint32_t i;
        for (i = 0; i < n; i++) {
            if (!pop_any(w)) return false;
        }
        invalidate_cells(a, w, ANALYZE_PLACE_NONE);
        return push_val(w, val_top((TypeId)TID_THREAD), a->maxd);
    }
    case BC_SCOPE_ENTER:
    case BC_SCOPE_EXIT:
    case BC_SCOPE_TRACK:
    case BC_SELECT_BEGIN:
        return true;
    case BC_SELECT_ARM: {
        uint32_t n = ins->operand <= 1u ? 2u : (ins->operand == 2u ? 1u : 0u);
        uint32_t i;
        if (ins->operand > 3u) return false;
        for (i = 0; i < n; i++) {
            if (!pop_any(w)) return false;
        }
        return true;
    }
    case BC_SELECT_RUN:
        return push_val(w, val_top((TypeId)TID_I64), a->maxd);
    case BC_MAKE_CLOSURE: {
        uint32_t i;
        uint32_t ncap = BC_CLOSURE_IMM_NCAP(ins->imm);
        TypeId ft = BC_CLOSURE_IMM_TYPE(ins->imm);
        if (ft >= mod->ntypes || mod->types[ft].kind != (uint32_t)TY_FN) {
            return false;
        }
        for (i = 0; i < ncap; i++) {
            if (!pop_any(w)) return false;
        }
        return push_val(w, val_top(ft), a->maxd);
    }
    case BC_CALL_FN: {
        TypeId ft = (TypeId)ins->operand;
        uint32_t i;
        if (ft >= mod->ntypes || mod->types[ft].kind != (uint32_t)TY_FN) {
            return false;
        }
        if (!pop_any(w)) return false;
        for (i = 0; i < mod->types[ft].nfields; i++) {
            if (!pop_any(w)) return false;
        }
        invalidate_cells(a, w, ANALYZE_PLACE_NONE);
        if (mod->types[ft].base != (TypeId)TID_VOID) {
            if (!push_val(w, val_top(mod->types[ft].base), a->maxd)) {
                return false;
            }
        }
        return true;
    }
    case BC_CONTRACT_CHECK: {
        if (!pop_any(w)) return false;
        return true;
    }
    case BC_SLOT_LOAD: {
        TypeId t = (TypeId)ins->operand;
        if (!pop_val(w, &rhs) || !pop_val(w, &lhs)) return false;
        return push_val(w, val_top(t), a->maxd);
    }
    case BC_SLOT_LOAD_LEN:
    case BC_SLOT_LOAD_LEN_NC: {
        TypeId t = (TypeId)ins->operand;
        Val len_v;
        Val idx_v;
        if (!pop_val(w, &len_v) || !pop_val(w, &idx_v) ||
            !pop_val(w, &lhs)) {
            return false;
        }
        if (prove_len_bounds(a, w, &idx_v, &len_v)) {
            set_flag(a, pc, BC_PROOF_BOUNDS);
        }
        return push_val(w, val_top(t), a->maxd);
    }
    case BC_SLOT_REF_LEN:
    case BC_SLOT_REF_LEN_NC: {
        TypeId ref_ty = bc_ref_type(mod, (TypeId)ins->operand,
                                    (ins->imm & 1u) != 0u);
        Val len_v;
        Val idx_v;
        if (ref_ty == (TypeId)TID_INVALID ||
            !pop_val(w, &len_v) || !pop_val(w, &idx_v) ||
            !pop_val(w, &lhs)) {
            return false;
        }
        if (prove_len_bounds(a, w, &idx_v, &len_v)) {
            set_flag(a, pc, BC_PROOF_BOUNDS);
        }
        return push_val(w, val_top(ref_ty), a->maxd);
    }
    case BC_SLOT_REPLACE_LEN:
    case BC_SLOT_REPLACE_LEN_NC: {
        TypeId t = (TypeId)ins->operand;
        Val len_v;
        Val idx_v;
        Val val_v;
        if (!pop_val(w, &val_v) || !pop_val(w, &len_v) ||
            !pop_val(w, &idx_v) || !pop_val(w, &lhs)) {
            return false;
        }
        if (prove_len_bounds(a, w, &idx_v, &len_v)) {
            set_flag(a, pc, BC_PROOF_BOUNDS);
        }
        return push_val(w, val_top(t), a->maxd);
    }
    case BC_SLOT_RESERVE:
        return pop_val(w, &rhs) && pop_val(w, &lhs);
    case BC_BOX_FREE:
    case BC_STR_RELEASE:
        return pop_val(w, &lhs);
    case BC_BOX_NONNULL:
        return pop_val(w, &lhs) && push_val(w, val_top(TID_BOOL), a->maxd);
    case BC_STR_RETAIN:
        return pop_val(w, &lhs) && push_val(w, val_top(TID_STR), a->maxd);
    case BC_ARRAY_REF: {
        TypeId ref_ty;
        if (ins->operand >= mod->ntypes ||
            mod->types[ins->operand].kind != (uint32_t)TY_ARRAY ||
            ins->imm > 1u) {
            return false;
        }
        ref_ty = bc_ref_type(mod, mod->types[ins->operand].base,
                             (ins->imm & 1u) != 0u);
        if (ref_ty == (TypeId)TID_INVALID || !pop_val(w, &rhs) ||
            !pop_val(w, &lhs)) {
            return false;
        }
        return push_val(w, val_top(ref_ty), a->maxd);
    }
    case BC_SLOT_REF: {
        TypeId ref_ty = bc_ref_type(mod, (TypeId)ins->operand,
                                    (ins->imm & 1u) != 0u);
        if (ref_ty == (TypeId)TID_INVALID || !pop_val(w, &rhs) ||
            !pop_val(w, &lhs)) {
            return false;
        }
        return push_val(w, val_top(ref_ty), a->maxd);
    }
    case BC_FIELD_REF: {
        uint32_t field = (uint32_t)(ins->imm >> 32);
        TypeId ref_ty;
        Val v;
        if (ins->operand >= mod->ntypes ||
            field >= mod->types[ins->operand].nfields) {
            return false;
        }
        ref_ty = bc_ref_type(
            mod, mod->types[ins->operand].field_types[field],
            (ins->imm & 1u) != 0u);
        if (ref_ty == (TypeId)TID_INVALID || !pop_val(w, &lhs)) return false;
        v = val_top(ref_ty);
        if (lhs.place != ANALYZE_PLACE_NONE) {
            v.place = place_field(a, lhs.place, (uint32_t)ins->operand,
                                  field);
        }
        return push_val(w, v, a->maxd);
    }
    case BC_ENUM_PAYLOAD_REF: {
        TypeId ref_ty;
        if (ins->operand >= a->nloc) return false;
        ref_ty = bc_ref_type(
            mod,
            mod->types[fn->local_types[ins->operand]]
                .variants[(uint32_t)(ins->imm & UINT32_MAX)]
                .field_types[(uint32_t)(ins->imm >> 32)],
            false);
        if (ref_ty == (TypeId)TID_INVALID) return false;
        return push_val(w, val_top(ref_ty), a->maxd);
    }
    case BC_SLOT_STORE:
        if (!pop_val(w, &out) || !pop_val(w, &rhs) ||
            !pop_val(w, &lhs)) {
            return false;
        }
        return true;
    case BC_SLOT_GET_OPT:
        if (!pop_val(w, &out) || !pop_val(w, &rhs) ||
            !pop_val(w, &lhs)) {
            return false;
        }
        return push_val(w, val_top((TypeId)ins->imm), a->maxd);
    case BC_SLOT_TRY_PUSH:
        if (!pop_val(w, &out) || !pop_val(w, &rhs) ||
            !pop_val(w, &lhs) || !pop_val(w, &rhs)) {
            return false;
        }
        return push_val(w, val_top((TypeId)TID_I64), a->maxd);
    case BC_RETURN_VALUE:
        if (!pop_any(w)) return false;
        return true;
    case BC_RETURN_VOID:
    case BC_TRAP_INTERNAL:
        return true;
    default:
        return false;
    }
}

static bool analyze_function(const BcModule *mod, const BcFunction *fn,
                             uint8_t **out_flags, const char **err) {
    Analyzer a;
    uint32_t maxd = 0;
    uint32_t i;
    uint64_t state_values;
    uint64_t stack_values;
    bool ok = false;
    Work cur;
    Interval *cur_locs = NULL;
    uint32_t *cur_vers = NULL;
    Val *cur_stack = NULL;
    RelFact cur_rels[ANALYZE_MAX_RELS];
    uint8_t cur_nrel = 0;
    FieldFact cur_ffacts[ANALYZE_MAX_FIELD_FACTS];
    uint8_t cur_nf = 0;
    uint32_t *cur_lplace = NULL;
    Interval *t_locs = NULL, *f_locs = NULL;
    uint32_t *t_vers = NULL, *f_vers = NULL;
    Val *t_stack = NULL, *f_stack = NULL;
    uint32_t *t_lplace = NULL, *f_lplace = NULL;
    uint8_t *flags = NULL;


    *out_flags = NULL;
    memset(&a, 0, sizeof(a));
    if (fn->code_len == 0) {
        return true;
    }
    if (fn->local_count > ANALYZE_MAX_LOCALS) {
        return true;
    }
    for (i = 0; i < fn->code_len; i++) {
        BcOp op = (BcOp)fn->code[i].op;
        if (op == BC_THROW || op == BC_EXC_CHECK || op == BC_EXC_TAKE) {
            flags = (uint8_t *)calloc((size_t)fn->code_len, 1u);
            if (flags == NULL) {
                *err = "out of memory in range analysis";
                return false;
            }
            *out_flags = flags;
            return true;
        }
    }
    if (!compute_max_depth(mod, fn, &maxd, err)) {
        return false;
    }
    if (maxd > ANALYZE_MAX_STACK) {
        return true;
    }
    state_values = (uint64_t)fn->code_len * (uint64_t)fn->local_count;
    stack_values = (uint64_t)fn->code_len * (uint64_t)(maxd == 0 ? 1u : maxd);
    if (state_values > ANALYZE_MAX_STATE_VALUES ||
        stack_values > ANALYZE_MAX_STATE_VALUES) {
        return true;
    }
    flags = (uint8_t *)calloc((size_t)fn->code_len, 1u);
    if (flags == NULL) {
        *err = "out of memory in range analysis";
        return false;
    }
    a.mod = mod;
    a.fn = fn;
    a.nloc = fn->local_count;
    a.maxd = maxd == 0 ? 1u : maxd;
    a.npc = fn->code_len;
    a.flags = flags;
    a.escaped = (bool *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                               sizeof(bool));
    a.locs = (Interval *)calloc((size_t)a.npc *
                                    (size_t)(a.nloc == 0 ? 1u : a.nloc),
                                sizeof(Interval));
    a.vers = (uint32_t *)calloc((size_t)a.npc *
                                    (size_t)(a.nloc == 0 ? 1u : a.nloc),
                                sizeof(uint32_t));
    a.stack = (Val *)calloc((size_t)a.npc * (size_t)a.maxd, sizeof(Val));
    a.sp = (uint32_t *)calloc((size_t)a.npc, sizeof(uint32_t));
    a.rels = (RelFact *)calloc((size_t)a.npc * ANALYZE_MAX_RELS,
                               sizeof(RelFact));
    a.nrels = (uint8_t *)calloc((size_t)a.npc, sizeof(uint8_t));
    a.ffacts = (FieldFact *)calloc((size_t)a.npc * ANALYZE_MAX_FIELD_FACTS,
                                   sizeof(FieldFact));
    a.nffacts = (uint8_t *)calloc((size_t)a.npc, sizeof(uint8_t));
    a.lplace = (uint32_t *)malloc((size_t)a.npc *
                                  (size_t)(a.nloc == 0 ? 1u : a.nloc) *
                                  sizeof(uint32_t));
    a.places = (PlaceNode *)calloc(ANALYZE_MAX_PLACES,
                                   sizeof(PlaceNode));
    a.place_hash = (uint32_t *)calloc(ANALYZE_PLACE_HASH,
                                      sizeof(uint32_t));
    a.local_root = (uint32_t *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                                      sizeof(uint32_t));
    a.param_root = (uint32_t *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                                      sizeof(uint32_t));
    a.global_root = (uint32_t *)calloc((size_t)(mod->nglobals == 0u
                                                    ? 1u
                                                    : mod->nglobals),
                                       sizeof(uint32_t));
    a.pred_count = (uint32_t *)calloc((size_t)a.npc, sizeof(uint32_t));
    a.first_pred = (uint32_t *)malloc((size_t)a.npc * sizeof(uint32_t));
    a.multi_pred = (uint8_t *)calloc((size_t)a.npc, 1u);
    a.visited = (uint8_t *)calloc((size_t)a.npc, 1u);
    a.in_queue = (uint8_t *)calloc((size_t)a.npc, 1u);
    a.queue = (uint32_t *)malloc((size_t)a.npc * sizeof(uint32_t));
    a.visits = (uint32_t *)calloc((size_t)a.npc, sizeof(uint32_t));
    cur_locs = (Interval *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                                  sizeof(Interval));
    cur_vers = (uint32_t *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                                  sizeof(uint32_t));
    cur_stack = (Val *)calloc((size_t)a.maxd, sizeof(Val));
    cur_lplace = (uint32_t *)malloc((size_t)(a.nloc == 0 ? 1u : a.nloc) *
                                    sizeof(uint32_t));
    a.int_slots = (uint32_t *)malloc((size_t)(a.nloc == 0 ? 1u : a.nloc) *
                                     sizeof(uint32_t));
    t_locs = (Interval *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                                sizeof(Interval));
    f_locs = (Interval *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                                sizeof(Interval));
    t_vers = (uint32_t *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                                sizeof(uint32_t));
    f_vers = (uint32_t *)calloc((size_t)(a.nloc == 0 ? 1u : a.nloc),
                                sizeof(uint32_t));
    t_stack = (Val *)calloc((size_t)a.maxd, sizeof(Val));
    f_stack = (Val *)calloc((size_t)a.maxd, sizeof(Val));
    t_lplace = (uint32_t *)malloc((size_t)(a.nloc == 0 ? 1u : a.nloc) *
                                  sizeof(uint32_t));
    f_lplace = (uint32_t *)malloc((size_t)(a.nloc == 0 ? 1u : a.nloc) *
                                  sizeof(uint32_t));
    if (a.escaped == NULL || a.locs == NULL || a.vers == NULL ||
        a.stack == NULL || a.sp == NULL || a.rels == NULL ||
        a.nrels == NULL || a.ffacts == NULL || a.nffacts == NULL ||
        a.lplace == NULL || a.places == NULL || a.place_hash == NULL ||
        a.local_root == NULL || a.param_root == NULL ||
        a.global_root == NULL || a.int_slots == NULL ||
        a.pred_count == NULL || a.first_pred == NULL ||
        a.multi_pred == NULL || a.visited == NULL ||
        a.in_queue == NULL || a.queue == NULL || a.visits == NULL ||
        cur_locs == NULL || cur_lplace == NULL ||
        cur_vers == NULL || cur_stack == NULL ||
        t_locs == NULL || f_locs == NULL || t_vers == NULL ||
        f_vers == NULL || t_stack == NULL || f_stack == NULL ||
        t_lplace == NULL || f_lplace == NULL) {
        *err = "out of memory in range analysis";
        goto done;
    }
    memset(a.local_root, 0xFF, (size_t)(a.nloc == 0 ? 1u : a.nloc) *
                               sizeof(uint32_t));
    memset(a.param_root, 0xFF, (size_t)(a.nloc == 0 ? 1u : a.nloc) *
                               sizeof(uint32_t));
    memset(a.global_root, 0xFF, (size_t)(mod->nglobals == 0u ? 1u
                                                             : mod->nglobals) *
                                sizeof(uint32_t));
    memset(a.lplace, 0xFF, (size_t)a.npc *
                           (size_t)(a.nloc == 0 ? 1u : a.nloc) *
                           sizeof(uint32_t));
    memset(cur_lplace, 0xFF, (size_t)(a.nloc == 0 ? 1u : a.nloc) *
                             sizeof(uint32_t));
    {
        uint32_t pi;
        for (pi = 0; pi < a.npc; pi++) {
            a.first_pred[pi] = UINT32_MAX;
        }
    }
    for (i = 0; i < a.npc; i++) {
        BcOp iop = (BcOp)fn->code[i].op;
        if (iop == BC_JMP || iop == BC_JMP_IF_FALSE ||
            iop == BC_JMP_IF_TRUE) {
            uint32_t t = fn->code[i].operand;
            if (t < a.npc && a.pred_count[t] < UINT32_MAX) {
                a.pred_count[t]++;
            }
        }
        if (iop != BC_JMP && !is_terminal_op(iop) && i + 1u < a.npc &&
            a.pred_count[i + 1u] < UINT32_MAX) {
            a.pred_count[i + 1u]++;
        }
    }
    for (i = 0; i < a.npc; i++) {
        if (((BcOp)fn->code[i].op == BC_MAKE_REF ||
             (BcOp)fn->code[i].op == BC_ENUM_PAYLOAD_REF) &&
            fn->code[i].operand < a.nloc) {
            a.escaped[fn->code[i].operand] = true;
        }
    }
    /* Initialize entry state locals to full type ranges. */
    for (i = 0; i < a.nloc; i++) {
        ArgKind k = kind_of_int_type(fn->local_types[i]);
        a.locs[i] = k == AK_NONE ? iv_full(AK_I64) : iv_full(k);
    }
    /* Set initial local state from callee types. */
    for (i = 0; i < a.nloc; i++) {
        TypeKind lk = TY_VOID;
        ArgKind k = kind_of_int_type(fn->local_types[i]);
        if ((size_t)fn->local_types[i] < (size_t)mod->ntypes) {
            lk = (TypeKind)mod->types[fn->local_types[i]].kind;
        }
        if (k != AK_NONE) {
            cur_locs[i] = iv_full(k);
            if (a.escaped[i] || lk == TY_REF_SHARED || lk == TY_REF_MUT) {
                cur_locs[i] = iv_full(k);
            }
        } else {
            cur_locs[i] = iv_full(AK_I64);
        }
        cur_vers[i] = 0;
        if (k != AK_NONE) {
            a.int_slots[a.nint++] = i;
        }
        if (i < fn->nparams &&
            (lk == TY_REF_SHARED || lk == TY_REF_MUT)) {
            cur_lplace[i] = place_param_root(&a, i);
        }
    }
    {
        Work init;
        cur_nrel = 0;
        cur_nf = 0;
        init.locs = cur_locs;
        init.vers = cur_vers;
        init.stack = cur_stack;
        init.sp = 0;
        init.rels = cur_rels;
        init.nrels = &cur_nrel;
        init.ffacts = cur_ffacts;
        init.nffacts = &cur_nf;
        init.lplace = cur_lplace;
        if (!merge_state(&a, 0, &init, false, &ok) || !ok) {
            *err = "range analysis initialization failed";
            goto done;
        }
        if (!enqueue(&a, 0)) {
            *err = "range analysis queue failed";
            goto done;
        }
    }
    ok = true;
    while (a.qcount > 0) {
        uint32_t pc;
        const BcInstr *ins;
        BcOp op;
        bool okstep;
        if (++a.iters > (uint32_t)(a.npc * 32u + 128u)) {
            /* Bound compile time; drop proofs for this function. */
            memset(flags, 0, (size_t)a.npc);
            ok = true;
            goto done;
        }
        pc = a.queue[a.qhead];
        a.qhead = (a.qhead + 1u) % a.npc;
        a.qcount--;
        a.in_queue[pc] = 0;
        flags[pc] = 0;
        if (a.visits[pc] != UINT32_MAX) {
            a.visits[pc]++;
        }
        cur.locs = cur_locs;
        cur.vers = cur_vers;
        cur.stack = cur_stack;
        cur.sp = a.sp[pc];
        cur_nrel = a.nrels[pc];
        if (cur_nrel > 0u) {
            memcpy(cur_rels, &a.rels[(size_t)pc * ANALYZE_MAX_RELS],
                   (size_t)cur_nrel * sizeof(RelFact));
        }
        cur.rels = cur_rels;
        cur.nrels = &cur_nrel;
        cur_nf = a.nffacts[pc];
        if (cur_nf > 0u) {
            memcpy(cur_ffacts,
                   &a.ffacts[(size_t)pc * ANALYZE_MAX_FIELD_FACTS],
                   (size_t)cur_nf * sizeof(FieldFact));
        }
        cur.ffacts = cur_ffacts;
        cur.nffacts = &cur_nf;
        if (a.nloc > 0) {
            memcpy(cur_locs, &a.locs[(size_t)pc * a.nloc],
                   (size_t)a.nloc * sizeof(Interval));
            memcpy(cur_vers, &a.vers[(size_t)pc * a.nloc],
                   (size_t)a.nloc * sizeof(uint32_t));
            memcpy(cur_lplace, &a.lplace[(size_t)pc * a.nloc],
                   (size_t)a.nloc * sizeof(uint32_t));
        }
        cur.lplace = cur_lplace;
        if (cur.sp > 0u) {
            memcpy(cur_stack, &a.stack[(size_t)pc * a.maxd],
                   (size_t)cur.sp * sizeof(Val));
        }
        ins = &fn->code[pc];
        op = (BcOp)ins->op;
        if (op == BC_JMP_IF_FALSE || op == BC_JMP_IF_TRUE) {
            Val cond;
            Work tw;
            Work fw;
            RelFact t_rels[ANALYZE_MAX_RELS];
            RelFact f_rels[ANALYZE_MAX_RELS];
            FieldFact t_ffacts[ANALYZE_MAX_FIELD_FACTS];
            FieldFact f_ffacts[ANALYZE_MAX_FIELD_FACTS];
            uint8_t t_nrel = 0;
            uint8_t f_nrel = 0;
            uint8_t t_nf = 0;
            uint8_t f_nf = 0;
            if (!pop_val(&cur, &cond)) {
                *err = "range analysis stack underflow";
                ok = false;
                goto done;
            }
            tw.locs = t_locs; tw.vers = t_vers; tw.stack = t_stack;
            tw.sp = cur.sp;
            tw.rels = t_rels; tw.nrels = &t_nrel;
            tw.ffacts = t_ffacts; tw.nffacts = &t_nf;
            tw.lplace = t_lplace;
            if (a.nloc > 0) {
                memcpy(t_locs, cur.locs, (size_t)a.nloc * sizeof(Interval));
                memcpy(t_vers, cur.vers, (size_t)a.nloc * sizeof(uint32_t));
                memcpy(t_lplace, cur.lplace,
                       (size_t)a.nloc * sizeof(uint32_t));
            }
            if (cur.sp > 0u) {
                memcpy(t_stack, cur.stack, (size_t)cur.sp * sizeof(Val));
            }
            if (cur.nrels != NULL && *cur.nrels > 0u) {
                t_nrel = *cur.nrels;
                memcpy(t_rels, cur.rels, (size_t)t_nrel * sizeof(RelFact));
            }
            if (cur.nffacts != NULL && *cur.nffacts > 0u) {
                t_nf = *cur.nffacts;
                memcpy(t_ffacts, cur.ffacts,
                       (size_t)t_nf * sizeof(FieldFact));
            }
            fw.locs = f_locs; fw.vers = f_vers; fw.stack = f_stack;
            fw.sp = cur.sp;
            fw.rels = f_rels; fw.nrels = &f_nrel;
            fw.ffacts = f_ffacts; fw.nffacts = &f_nf;
            fw.lplace = f_lplace;
            if (a.nloc > 0) {
                memcpy(f_locs, cur.locs, (size_t)a.nloc * sizeof(Interval));
                memcpy(f_vers, cur.vers, (size_t)a.nloc * sizeof(uint32_t));
                memcpy(f_lplace, cur.lplace,
                       (size_t)a.nloc * sizeof(uint32_t));
            }
            if (cur.sp > 0u) {
                memcpy(f_stack, cur.stack, (size_t)cur.sp * sizeof(Val));
            }
            if (cur.nrels != NULL && *cur.nrels > 0u) {
                f_nrel = *cur.nrels;
                memcpy(f_rels, cur.rels, (size_t)f_nrel * sizeof(RelFact));
            }
            if (cur.nffacts != NULL && *cur.nffacts > 0u) {
                f_nf = *cur.nffacts;
                memcpy(f_ffacts, cur.ffacts,
                       (size_t)f_nf * sizeof(FieldFact));
            }
            if (refine_state(&a, &tw, &cond, true)) {
                uint32_t to = op == BC_JMP_IF_TRUE ? ins->operand : pc + 1u;
                if (!propagate(&a, pc, to, &tw)) {
                    *err = "range analysis merge failed";
                    ok = false;
                    goto done;
                }
            }
            if (refine_state(&a, &fw, &cond, false)) {
                uint32_t to = op == BC_JMP_IF_FALSE ? ins->operand : pc + 1u;
                if (!propagate(&a, pc, to, &fw)) {
                    *err = "range analysis merge failed";
                    ok = false;
                    goto done;
                }
            }
            continue;
        }
        if (op == BC_CONTRACT_CHECK ||
            (op == BC_CALL_BUILTIN && ins->operand == (uint32_t)BI_ASSERT)) {
            Val cond;
            Interval *saved_locs = NULL;
            uint32_t *saved_lplace = NULL;
            RelFact saved_rels[ANALYZE_MAX_RELS];
            FieldFact saved_ffacts[ANALYZE_MAX_FIELD_FACTS];
            uint8_t saved_nrel = 0;
            uint8_t saved_nf = 0;
            if (!pop_val(&cur, &cond)) {
                *err = "range analysis stack underflow";
                ok = false;
                goto done;
            }
            if (a.nloc > 0) {
                saved_locs = (Interval *)malloc((size_t)a.nloc * sizeof(Interval));
                saved_lplace = (uint32_t *)malloc((size_t)a.nloc *
                                                  sizeof(uint32_t));
                if (saved_locs == NULL || saved_lplace == NULL) {
                    free(saved_locs); free(saved_lplace);
                    *err = "out of memory in range analysis";
                    ok = false;
                    goto done;
                }
                memcpy(saved_locs, cur.locs, (size_t)a.nloc * sizeof(Interval));
                memcpy(saved_lplace, cur.lplace,
                       (size_t)a.nloc * sizeof(uint32_t));
            }
            if (cur.nrels != NULL) {
                saved_nrel = *cur.nrels;
                if (saved_nrel > 0u) {
                    memcpy(saved_rels, cur.rels,
                           (size_t)saved_nrel * sizeof(RelFact));
                }
            }
            if (cur.nffacts != NULL) {
                saved_nf = *cur.nffacts;
                if (saved_nf > 0u) {
                    memcpy(saved_ffacts, cur.ffacts,
                           (size_t)saved_nf * sizeof(FieldFact));
                }
            }
            if (!refine_state(&a, &cur, &cond, true)) {
                /* The asserted condition cannot hold on this path: the
                 * assertion/contract traps here, so no fallthrough state. */
                free(saved_locs);
                free(saved_lplace);
                continue;
            }
            free(saved_locs);
            free(saved_lplace);
            if (pc + 1u < a.npc) {
                if (!propagate(&a, pc, pc + 1u, &cur)) {
                    *err = "range analysis merge failed";
                    ok = false;
                    goto done;
                }
            }
            continue;
        }
        okstep = exec_step(&a, pc, &cur);
        if (!okstep) {
            *err = "range analysis transfer failed";
            ok = false;
            goto done;
        }
        if (is_terminal_op(op)) {
            continue;
        }
        if (op == BC_JMP) {
            if (!propagate(&a, pc, ins->operand, &cur)) {
                *err = "range analysis merge failed";
                ok = false;
                goto done;
            }
            continue;
        }
        if (pc + 1u < a.npc) {
            if (!propagate(&a, pc, pc + 1u, &cur)) {
                *err = "range analysis merge failed";
                ok = false;
                goto done;
            }
        }
    }
    ok = true;
done:
    free(a.escaped);
    free(a.locs);
    free(a.vers);
    free(a.stack);
    free(a.sp);
    free(a.rels);
    free(a.nrels);
    free(a.ffacts);
    free(a.nffacts);
    free(a.lplace);
    free(a.places);
    free(a.place_hash);
    free(a.local_root);
    free(a.param_root);
    free(a.global_root);
    free(a.int_slots);
    free(a.pred_count);
    free(a.first_pred);
    free(a.multi_pred);
    free(a.visited);
    free(a.in_queue);
    free(a.queue);
    free(a.visits);
    free(cur_locs);
    free(cur_vers);
    free(cur_stack);
    free(cur_lplace);
    free(t_locs); free(f_locs);
    free(t_vers); free(f_vers);
    free(t_stack); free(f_stack);
    free(t_lplace); free(f_lplace);
    if (!ok) {
        free(flags);
        return false;
    }
    *out_flags = flags;
    return true;
}

bool bc_analyze_checks(const BcModule *mod, const BcFunction *fn,
                       uint8_t **out_flags, const char **err) {
    const char *dummy = NULL;
    if (err == NULL) err = &dummy;
    *err = NULL;
    if (out_flags == NULL) {
        *err = "null analyzer output";
        return false;
    }
    *out_flags = NULL;
    if (mod == NULL || fn == NULL) {
        *err = "null module in range analysis";
        return false;
    }
    return analyze_function(mod, fn, out_flags, err);
}
