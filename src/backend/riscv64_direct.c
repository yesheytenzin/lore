/*
 * riscv64_direct.c — direct RV64I backend for verified LangIrModule.
 *
 * Bounded production subset: scalar integers/bools, checked arithmetic,
 * comparisons, control flow, calls (<=8 args), globals, string literals and
 * string helpers, stdio/assert/contract/exit builtins and raw Linux
 * write/exit syscalls.  Unsupported IR constructs are diagnosed fail-closed
 * with E0000 before any bytes are written.
 */
#include "riscv64_direct.h"
#include "../ir/tailcall.h"
#include "riscv64.h"
#include "dwarf_line.h"
#include "dwarf_info.h"

#include "../frontend/ast.h"

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Small byte buffer and diagnostics                                      */
/* ---------------------------------------------------------------------- */

typedef struct Buf {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buf;

static void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int buf_reserve(Buf *b, size_t extra) {
    if (extra > (size_t)-1 - b->len) return -1;
    if (b->len + extra <= b->cap) return 0;
    size_t want = b->cap == 0 ? 256u : b->cap;
    while (want < b->len + extra) {
        if (want > (size_t)-1 / 2u) return -1;
        want *= 2u;
    }
    uint8_t *grown = (uint8_t *)realloc(b->data, want);
    if (grown == NULL) return -1;
    b->data = grown;
    b->cap = want;
    return 0;
}

static int buf_append(Buf *b, const void *src, size_t n) {
    if (n == 0) return 0;
    if (buf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int buf_zeros(Buf *b, size_t n) {
    if (n == 0) return 0;
    if (buf_reserve(b, n) != 0) return -1;
    memset(b->data + b->len, 0, n);
    b->len += n;
    return 0;
}

static int buf_str(Buf *b, const char *s) {
    return buf_append(b, s, strlen(s));
}

static int buf_u8(Buf *b, uint8_t v) { return buf_append(b, &v, 1u); }

static int buf_u16(Buf *b, uint16_t v) {
    uint8_t x[2] = {(uint8_t)(v & 0xffu), (uint8_t)((v >> 8) & 0xffu)};
    return buf_append(b, x, 2u);
}

static int buf_u32(Buf *b, uint32_t v) {
    uint8_t x[4] = {(uint8_t)(v & 0xffu), (uint8_t)((v >> 8) & 0xffu),
                    (uint8_t)((v >> 16) & 0xffu),
                    (uint8_t)((v >> 24) & 0xffu)};
    return buf_append(b, x, 4u);
}

static int buf_u64(Buf *b, uint64_t v) {
    uint8_t x[8];
    for (unsigned i = 0; i < 8u; i++) x[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    return buf_append(b, x, 8u);
}

static int buf_align(Buf *b, size_t align) {
    if (align == 0) return 0;
    size_t rem = b->len % align;
    if (rem == 0) return 0;
    return buf_zeros(b, align - rem);
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_u64(uint8_t *p, uint64_t v) {
    for (unsigned i = 0; i < 8u; i++) p[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
}

static char *dup_str(const char *s) {
    size_t n = s != NULL ? strlen(s) + 1u : 1u;
    char *p = (char *)malloc(n);
    if (p == NULL) return NULL;
    if (s != NULL) memcpy(p, s, n);
    else p[0] = '\0';
    return p;
}

static void rv_issue(LangIrIssueList *issues, const char *fn, size_t pos,
                     const char *fmt, ...) {
    if (issues == NULL) return;
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    (void)lang_ir_issue_add(issues, "E0000", fn, pos,
                            "direct riscv64 backend: %s", msg);
}

/* ---------------------------------------------------------------------- */
/* Data and function symbols                                              */
/* ---------------------------------------------------------------------- */

typedef enum { DS_RODATA = 0, DS_BSS = 1 } DataSec;

typedef struct DataSym {
    char *name;
    int sec;
    size_t off;
    size_t size;
} DataSym;

typedef struct FuncSym {
    char *name;
    size_t off;
    size_t size;
} FuncSym;

typedef struct DLineRow {
    size_t off; /* offset within .text */
    uint32_t line;
    uint32_t col;
    size_t seq; /* per-function sequence ordinal */
} DLineRow;

typedef struct DFunc {
    char *name;
    size_t low_off;
    size_t high_off;
    uint32_t decl_line;
    size_t body_off;
    uint32_t frame_size;
    DwarfType ret_type;
    DwarfVarInfo *params;
    size_t n_params;
    DwarfVarInfo *locals;
    size_t n_locals;
    DwarfLexBlock *blocks;
    size_t n_blocks;
} DFunc;

typedef struct Cg {
    const LangIrModule *mod;
    RvCode *code;
    Buf rodata;
    size_t bss_len;
    DataSym *dsyms;
    size_t n_dsyms;
    size_t cap_dsyms;
    FuncSym *fsyms;
    size_t n_fsyms;
    size_t cap_fsyms;
    LangIrIssueList *issues;
    int failed;
    int shared_runtime;
    int emit_view_traps;
    const char *cur_fn;
    size_t cur_pos;
    RvLabel trap_r0001;
    RvLabel trap_r0002;
    RvLabel trap_cast;
    RvLabel trap_r0003;
    RvLabel trap_contract;
    RvLabel trap_assert;
    RvLabel trap_oom;
    RvLabel trap_null;
    RvLabel trap_dangling_view;
    RvLabel trap_readonly_view;
    size_t tail_calls_native;
    /* DWARF .debug_line source rows, recorded as code is emitted. */
    DLineRow *dline_rows;
    size_t n_dline_rows;
    size_t cap_dline_rows;
    size_t *dline_ends;
    size_t n_dline_ends;
    size_t cap_dline_ends;
    /* Source path for deterministic .debug_line file entries. */
    const char *source_path;
    /* Source-level function ranges for .debug_info and .eh_frame. */
    DFunc *dfuncs;
    size_t n_dfuncs;
    size_t cap_dfuncs;
    /* Optional DWARF type descriptor pool and IR-type -> value-type map. */
    DwarfTypePool *type_pool;
    uint32_t *type_map;
    size_t n_type_map;
} Cg;

static const char k_msg_r0001[] =
    "lang: runtime error [R0001]: index out of bounds\n";
static const char k_msg_r0002[] =
    "lang: runtime error [R0002]: integer overflow\n";
static const char k_msg_cast[] =
    "lang: runtime error [R0002]: cast out of range\n";
static const char k_msg_r0003[] =
    "lang: runtime error [R0003]: divide by zero\n";
static const char k_msg_contract[] =
    "lang: runtime error [R0004]: contract violation\n";
static const char k_msg_assert[] = "lang: runtime error: assertion failed\n";
static const char k_msg_oom[] = "lang: runtime error: out of memory\n";
static const char k_msg_null[] =
    "lang: runtime error [R0005]: null pointer dereference\n";
static const char k_msg_dangling_view[] =
    "lang: runtime error [R0007]: dangling view reference\n";
static const char k_msg_readonly_view[] =
    "lang: runtime error [R0008]: mutation through read-only view\n";
static const char k_rt_msg_dangling_view[] = "dangling view reference";
static const char k_rt_msg_readonly_view[] =
    "mutation through read-only view";
static const char k_code_r0002[] = "R0002";
static const char k_code_r0004[] = "R0004";
static const char k_code_r0005[] = "R0005";
static const char k_code_r0007[] = "R0007";
static const char k_code_r0008[] = "R0008";

static void cg_failf(Cg *cg, const char *fmt, ...) {
    if (cg->failed) return;
    cg->failed = 1;
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (cg->issues != NULL) {
        (void)lang_ir_issue_add(cg->issues, "E0000", cg->cur_fn, cg->cur_pos,
                                "direct riscv64 backend: %s", msg);
    }
}

#define TRY(cg, expr)                                                       \
    do {                                                                    \
        int _rc = (expr);                                                   \
        if (_rc != RV_OK) {                                                 \
            char _b[256];                                                    \
            (void)snprintf(_b, sizeof(_b), "%s failed (error %d)", #expr,   \
                           _rc);                                            \
            cg_failf((cg), "%s", _b);                                       \
            return;                                                         \
        }                                                                   \
    } while (0)

static int dsym_add(Cg *cg, const char *name, int sec, size_t off,
                    size_t size) {
    if (cg->n_dsyms == cg->cap_dsyms) {
        size_t nc = cg->cap_dsyms == 0 ? 16u : cg->cap_dsyms * 2u;
        DataSym *grown = (DataSym *)realloc(cg->dsyms, nc * sizeof(DataSym));
        if (grown == NULL) {
            cg_failf(cg, "out of memory recording data symbols");
            return -1;
        }
        cg->dsyms = grown;
        cg->cap_dsyms = nc;
    }
    char *copy = dup_str(name);
    if (copy == NULL) {
        cg_failf(cg, "out of memory recording data symbols");
        return -1;
    }
    DataSym *d = &cg->dsyms[cg->n_dsyms++];
    d->name = copy;
    d->sec = sec;
    d->off = off;
    d->size = size;
    return 0;
}

static int fsym_add(Cg *cg, const char *name, size_t off) {
    if (cg->n_fsyms == cg->cap_fsyms) {
        size_t nc = cg->cap_fsyms == 0 ? 16u : cg->cap_fsyms * 2u;
        FuncSym *grown = (FuncSym *)realloc(cg->fsyms, nc * sizeof(FuncSym));
        if (grown == NULL) {
            cg_failf(cg, "out of memory recording function symbols");
            return -1;
        }
        cg->fsyms = grown;
        cg->cap_fsyms = nc;
    }
    char *copy = dup_str(name);
    if (copy == NULL) {
        cg_failf(cg, "out of memory recording function symbols");
        return -1;
    }
    FuncSym *f = &cg->fsyms[cg->n_fsyms++];
    f->name = copy;
    f->off = off;
    f->size = 0;
    return (int)(cg->n_fsyms - 1u);
}

static int rodata_add(Cg *cg, const char *name, const void *bytes,
                      size_t len) {
    size_t off = cg->rodata.len;
    if (len > 0 && buf_append(&cg->rodata, bytes, len) != 0) {
        cg_failf(cg, "out of memory building read-only data");
        return -1;
    }
    return dsym_add(cg, name, DS_RODATA, off, len);
}

static int bss_alloc(Cg *cg, const char *name, size_t size, size_t align) {
    if (align > 1u) {
        size_t rem = cg->bss_len % align;
        if (rem != 0u) cg->bss_len += align - rem;
    }
    size_t off = cg->bss_len;
    cg->bss_len += size;
    return dsym_add(cg, name, DS_BSS, off, size);
}

static RvLabel cg_new_label(Cg *cg) {
    RvLabel l = RV_NO_LABEL;
    if (rv_label_new(cg->code, &l) != RV_OK) {
        cg_failf(cg, "out of memory allocating labels");
        return RV_NO_LABEL;
    }
    return l;
}

/* ---------------------------------------------------------------------- */
/* Per-function stack-depth/type analyzer                                 */
/* ---------------------------------------------------------------------- */

typedef struct TState {
    int seen;
    uint32_t *types;
    size_t depth;
    size_t cap;
} TState;

typedef struct FnAnalysis {
    size_t *depth;
    uint32_t *top;
    size_t max_depth;
} FnAnalysis;

static void analysis_free(FnAnalysis *a) {
    free(a->depth);
    free(a->top);
    memset(a, 0, sizeof(*a));
}

static void tstate_free(TState *s) {
    free(s->types);
    memset(s, 0, sizeof(*s));
}

static int tstate_push(TState *s, uint32_t type) {
    if (s->depth == s->cap) {
        size_t nc = s->cap == 0 ? 8u : s->cap * 2u;
        uint32_t *grown = (uint32_t *)realloc(s->types, nc * sizeof(uint32_t));
        if (grown == NULL) return -1;
        s->types = grown;
        s->cap = nc;
    }
    s->types[s->depth++] = type;
    return 0;
}

static int tstate_copy(TState *dst, const TState *src) {
    memset(dst, 0, sizeof(*dst));
    dst->seen = 1;
    if (src->depth == 0) return 0;
    dst->types = (uint32_t *)malloc(src->depth * sizeof(uint32_t));
    if (dst->types == NULL) return -1;
    memcpy(dst->types, src->types, src->depth * sizeof(uint32_t));
    dst->depth = src->depth;
    dst->cap = src->depth;
    return 0;
}

static int queue_push(size_t **queue, size_t *len, size_t *cap, size_t pos) {
    if (*len == *cap) {
        size_t nc = *cap == 0 ? 32u : *cap * 2u;
        size_t *grown = (size_t *)realloc(*queue, nc * sizeof(size_t));
        if (grown == NULL) return -1;
        *queue = grown;
        *cap = nc;
    }
    (*queue)[(*len)++] = pos;
    return 0;
}

static int state_merge(TState *states, size_t target, const TState *cur,
                       size_t **queue, size_t *qlen, size_t *qcap) {
    TState *dst = &states[target];
    if (!dst->seen) {
        if (tstate_copy(dst, cur) != 0) return -1;
        dst->seen = 1;
        if (queue_push(queue, qlen, qcap, target) != 0) return -1;
        return 0;
    }
    if (dst->depth != cur->depth) return 1;
    for (size_t i = 0; i < dst->depth; i++) {
        if (dst->types[i] != cur->types[i]) return 1;
    }
    return 0;
}

static void type_name(const LangIrModule *mod, uint32_t t, char *buf,
                      size_t cap) {
    lang_ir_type_format(mod, t, buf, cap);
}

static int analysis_pop_any(const LangIrModule *mod, const LangIrFunction *fn,
                            TState *cur, size_t pos, LangIrIssueList *issues,
                            const char *what, uint32_t *out_type) {
    (void)mod;
    if (cur->depth == 0) {
        rv_issue(issues, fn->name, pos, "%s operand stack underflow", what);
        return 1;
    }
    *out_type = cur->types[--cur->depth];
    return 0;
}

static int analysis_pop_expect(const LangIrModule *mod,
                               const LangIrFunction *fn, TState *cur,
                               uint32_t expect, size_t pos,
                               LangIrIssueList *issues, const char *what) {
    if (cur->depth == 0) {
        rv_issue(issues, fn->name, pos, "%s operand stack underflow", what);
        return 1;
    }
    uint32_t got = cur->types[--cur->depth];
    if (got != expect) {
        char eb[64], gb[64];
        type_name(mod, expect, eb, sizeof(eb));
        type_name(mod, got, gb, sizeof(gb));
        rv_issue(issues, fn->name, pos, "%s type mismatch: expected %s, found %s",
                 what, eb, gb);
        return 1;
    }
    return 0;
}

static int builtin_supported(unsigned b) {
    switch (b) {
        case LIR_B_PRINT_STR:
        case LIR_B_PRINT_I32:
        case LIR_B_PRINT_I64:
        case LIR_B_PRINT_U32:
        case LIR_B_PRINT_U64:
        case LIR_B_PRINT_BOOL:
        case LIR_B_PRINT_NL:
        case LIR_B_EPRINT_STR:
        case LIR_B_EPRINT_NL:
        case LIR_B_ASSERT:
        case LIR_B_STR_LEN:
        case LIR_B_STR_CONCAT:
        case LIR_B_CONTRACT:
        case LIR_B_OS_EXIT:
            return 1;
        default:
            return 0;
    }
}

static int analyze_function(const LangIrModule *mod,
                            const LangIrFunction *fn, FnAnalysis *out,
                            LangIrIssueList *issues) {
    memset(out, 0, sizeof(*out));
    if (fn->n_instrs == 0) {
        rv_issue(issues, fn->name, SIZE_MAX, "empty function body");
        return 1;
    }
    size_t n = fn->n_instrs;
    out->depth = (size_t *)malloc(n * sizeof(size_t));
    out->top = (uint32_t *)malloc(n * sizeof(uint32_t));
    if (out->depth == NULL || out->top == NULL) {
        analysis_free(out);
        rv_issue(issues, fn->name, SIZE_MAX, "out of memory in analysis");
        return 1;
    }
    for (size_t i = 0; i < n; i++) {
        out->depth[i] = SIZE_MAX;
        out->top[i] = LANG_IR_NO_INDEX;
    }
    uint32_t *label_pos = NULL;
    if (fn->n_labels > 0u) {
        label_pos = (uint32_t *)malloc(fn->n_labels * sizeof(uint32_t));
        if (label_pos == NULL) {
            analysis_free(out);
            rv_issue(issues, fn->name, SIZE_MAX,
                     "out of memory in analysis");
            return 1;
        }
        for (uint32_t l = 0; l < fn->n_labels; l++) {
            label_pos[l] = LANG_IR_NO_INDEX;
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (fn->instrs[i].op != LIR_LABEL) continue;
        if (fn->instrs[i].a >= fn->n_labels) {
            rv_issue(issues, fn->name, i, "invalid label index %u",
                     (unsigned)fn->instrs[i].a);
            free(label_pos);
            analysis_free(out);
            return 1;
        }
        uint32_t l = fn->instrs[i].a;
        if (label_pos[l] != LANG_IR_NO_INDEX) {
            rv_issue(issues, fn->name, i, "duplicate definition of label L%u",
                     (unsigned)l);
            free(label_pos);
            analysis_free(out);
            return 1;
        }
        label_pos[l] = (uint32_t)i;
    }
    TState *states = (TState *)calloc(n, sizeof(TState));
    if (states == NULL) {
        free(label_pos);
        analysis_free(out);
        rv_issue(issues, fn->name, SIZE_MAX, "out of memory in analysis");
        return 1;
    }
    size_t *queue = NULL, qlen = 0, qcap = 0, qhead = 0;
    int rc = 0;
    states[0].seen = 1;
    if (queue_push(&queue, &qlen, &qcap, 0) != 0) {
        rv_issue(issues, fn->name, SIZE_MAX, "out of memory in analysis");
        rc = 1;
    }
    while (rc == 0 && qhead < qlen) {
        size_t pos = queue[qhead++];
        TState cur;
        memset(&cur, 0, sizeof(cur));
        if (tstate_copy(&cur, &states[pos]) != 0) {
            rv_issue(issues, fn->name, pos, "out of memory in analysis");
            rc = 1;
            break;
        }
        out->depth[pos] = cur.depth;
        out->top[pos] = cur.depth > 0 ? cur.types[cur.depth - 1u]
                                      : LANG_IR_NO_INDEX;
        if (cur.depth > out->max_depth) out->max_depth = cur.depth;
        const LangIrInstr *in = &fn->instrs[pos];
        int fallthrough = 1;
        int conditional = 0;
        size_t jump_target = SIZE_MAX;
        int type_ok = 1;
        switch (in->op) {
            case LIR_NOP:
            case LIR_LABEL:
                break;
            case LIR_PUSH_I32:
            case LIR_PUSH_I64:
            case LIR_PUSH_U32:
            case LIR_PUSH_U64:
            case LIR_PUSH_BOOL:
            case LIR_PUSH_F64:
            case LIR_PUSH_STR: {
                uint32_t want = LIR_T_VOID;
                if (in->op == LIR_PUSH_I32) want = LIR_T_I32;
                else if (in->op == LIR_PUSH_I64) want = LIR_T_I64;
                else if (in->op == LIR_PUSH_U32) want = LIR_T_U32;
                else if (in->op == LIR_PUSH_U64) want = LIR_T_U64;
                else if (in->op == LIR_PUSH_BOOL) want = LIR_T_BOOL;
                else if (in->op == LIR_PUSH_F64) want = LIR_T_F64;
                else want = LIR_T_STR;
                if (in->type != want) {
                    rv_issue(issues, fn->name, pos, "push type mismatch");
                    rc = 1;
                    type_ok = 0;
                } else if (in->op == LIR_PUSH_STR &&
                           in->a >= mod->n_strings) {
                    rv_issue(issues, fn->name, pos,
                             "string index %u out of range", (unsigned)in->a);
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_FN_ADDR: {
                int is_fn_type =
                    in->type < mod->n_types &&
                    mod->types[in->type].kind == LIR_T_FN;
                if (in->type != LIR_T_U64 && !is_fn_type) {
                    rv_issue(issues, fn->name, pos,
                             "fn.addr requires type u64 or fn");
                    rc = 1;
                    type_ok = 0;
                } else if (in->a >= mod->n_funcs) {
                    rv_issue(issues, fn->name, pos,
                             "function index %u out of range",
                             (unsigned)in->a);
                    rc = 1;
                    type_ok = 0;
                } else if (mod->funcs[in->a].is_extern) {
                    rv_issue(issues, fn->name, pos,
                             "function address of extern function is not "
                             "supported");
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_LOAD_LOCAL:
                if (in->a >= fn->n_locals) {
                    rv_issue(issues, fn->name, pos,
                             "local index %u out of range", (unsigned)in->a);
                    rc = 1;
                    type_ok = 0;
                } else if (in->type != fn->locals[in->a].type) {
                    rv_issue(issues, fn->name, pos,
                             "local load type mismatch");
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_STORE_LOCAL:
                if (in->a >= fn->n_locals) {
                    rv_issue(issues, fn->name, pos,
                             "local index %u out of range", (unsigned)in->a);
                    rc = 1;
                    type_ok = 0;
                } else if (in->type != fn->locals[in->a].type) {
                    rv_issue(issues, fn->name, pos,
                             "local store type mismatch");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "store.local") != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_LOAD_GLOBAL:
                if (in->a >= mod->n_globals) {
                    rv_issue(issues, fn->name, pos,
                             "global index %u out of range",
                             (unsigned)in->a);
                    rc = 1;
                    type_ok = 0;
                } else if (in->type != mod->globals[in->a].type) {
                    rv_issue(issues, fn->name, pos,
                             "global load type mismatch");
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_STORE_GLOBAL:
                if (in->a >= mod->n_globals) {
                    rv_issue(issues, fn->name, pos,
                             "global index %u out of range",
                             (unsigned)in->a);
                    rc = 1;
                    type_ok = 0;
                } else if (in->type != mod->globals[in->a].type) {
                    rv_issue(issues, fn->name, pos,
                             "global store type mismatch");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "store.global") != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_STR_LEN:
                if (analysis_pop_expect(mod, fn, &cur, LIR_T_STR, pos, issues,
                                        "str.len") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, LIR_T_U32) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_STR_GET: {
                uint32_t idx_t = LANG_IR_NO_INDEX;
                if (analysis_pop_any(mod, fn, &cur, pos, issues, "str.get",
                                     &idx_t) != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (!lang_ir_type_is_integer(mod, idx_t)) {
                    rv_issue(issues, fn->name, pos,
                             "string index must be an integer");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (analysis_pop_expect(mod, fn, &cur, LIR_T_STR, pos, issues,
                                        "str.get") != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (tstate_push(&cur, LIR_T_U32) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_CAST: {
                if (in->type >= mod->n_types) {
                    rv_issue(issues, fn->name, pos,
                             "cast target type out of range");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                uint32_t src_t = LANG_IR_NO_INDEX;
                if (analysis_pop_any(mod, fn, &cur, pos, issues, "cast",
                                     &src_t) != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                int dst_ok = in->type == LIR_T_BOOL ||
                             in->type == LIR_T_F64 ||
                             lang_ir_type_is_integer(mod, in->type);
                int src_ok = src_t == LIR_T_BOOL || src_t == LIR_T_F64 ||
                             lang_ir_type_is_integer(mod, src_t);
                if (!dst_ok || !src_ok) {
                    rv_issue(issues, fn->name, pos,
                             "cast requires scalar numeric/bool types");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                }
                break;
            }
            case LIR_NEG:
                if (in->type != LIR_T_F64 &&
                    !lang_ir_type_is_integer(mod, in->type)) {
                    rv_issue(issues, fn->name, pos,
                             "neg requires an integer or f64 type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "neg") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                }
                break;
            case LIR_NOT:
                if (in->type != LIR_T_BOOL) {
                    rv_issue(issues, fn->name, pos,
                             "not requires bool type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, LIR_T_BOOL, pos,
                                               issues, "not") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, LIR_T_BOOL) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_BITNOT:
                if (!lang_ir_type_is_integer(mod, in->type)) {
                    rv_issue(issues, fn->name, pos,
                             "bitnot requires an integer type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "bitnot") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_ADD:
            case LIR_SUB:
            case LIR_MUL:
            case LIR_DIV:
                if (in->op == LIR_ADD && in->type == LIR_T_STR) {
                    if (analysis_pop_expect(mod, fn, &cur, LIR_T_STR, pos,
                                            issues, "arithmetic") != 0 ||
                        analysis_pop_expect(mod, fn, &cur, LIR_T_STR, pos,
                                            issues, "arithmetic") != 0) {
                        rc = 1;
                        type_ok = 0;
                    } else if (tstate_push(&cur, LIR_T_STR) != 0) {
                        rv_issue(issues, fn->name, pos,
                                 "out of memory in analysis");
                        rc = 1;
                    }
                } else if (in->type == LIR_T_F64 ||
                           lang_ir_type_is_integer(mod, in->type)) {
                    if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                            issues, "arithmetic") != 0 ||
                        analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                            issues, "arithmetic") != 0) {
                        rc = 1;
                        type_ok = 0;
                    } else if (tstate_push(&cur, in->type) != 0) {
                        rv_issue(issues, fn->name, pos,
                                 "out of memory in analysis");
                        rc = 1;
                    }
                } else {
                    rv_issue(issues, fn->name, pos,
                             "arithmetic requires integer, f64 or str type");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_MOD:
            case LIR_BITAND:
            case LIR_BITOR:
            case LIR_BITXOR:
            case LIR_SHL:
            case LIR_SHR:
                if (!lang_ir_type_is_integer(mod, in->type)) {
                    rv_issue(issues, fn->name, pos,
                             "operator requires an integer type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "integer operator") != 0 ||
                           analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "integer operator") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_EQ:
            case LIR_NE:
            case LIR_LT:
            case LIR_LE:
            case LIR_GT:
            case LIR_GE: {
                int is_eq = in->op == LIR_EQ || in->op == LIR_NE;
                int ok_type =
                    in->type == LIR_T_F64 ||
                    (in->type < mod->n_types &&
                     (lang_ir_type_is_integer(mod, in->type) ||
                      in->type == LIR_T_STR ||
                      (is_eq && in->type == LIR_T_BOOL)));
                if (!ok_type) {
                    rv_issue(issues, fn->name, pos,
                             "invalid comparison type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "comparison") != 0 ||
                           analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "comparison") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, LIR_T_BOOL) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                }
                break;
            }
            case LIR_DUP: {
                if (cur.depth == 0) {
                    rv_issue(issues, fn->name, pos,
                             "dup operand stack underflow");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                uint32_t top = cur.types[cur.depth - 1u];
                if (tstate_push(&cur, top) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_POP:
                if (cur.depth == 0) {
                    rv_issue(issues, fn->name, pos,
                             "pop operand stack underflow");
                    rc = 1;
                    type_ok = 0;
                } else {
                    cur.depth--;
                }
                break;
            case LIR_JMP:
            case LIR_JZ:
            case LIR_JNZ:
                if (in->op != LIR_JMP &&
                    analysis_pop_expect(mod, fn, &cur, LIR_T_BOOL, pos,
                                        issues, "branch") != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (in->a >= fn->n_labels || label_pos == NULL ||
                    label_pos[in->a] == LANG_IR_NO_INDEX) {
                    rv_issue(issues, fn->name, pos,
                             "jump target label %u is undefined",
                             (unsigned)in->a);
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                jump_target = label_pos[in->a];
                if (in->op == LIR_JMP) fallthrough = 0;
                else conditional = 1;
                break;
            case LIR_CALL: {
                if (in->a >= mod->n_funcs) {
                    rv_issue(issues, fn->name, pos,
                             "call target %u out of range",
                             (unsigned)in->a);
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                const LangIrFunction *callee = &mod->funcs[in->a];
                if ((size_t)in->b != callee->n_params) {
                    rv_issue(issues, fn->name, pos,
                             "call argument count mismatch");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (callee->is_extern) {
                    int ext_ok = callee->ret_type == LIR_T_VOID ||
                                 callee->ret_type == LIR_T_BOOL ||
                                 callee->ret_type == LIR_T_I32 ||
                                 callee->ret_type == LIR_T_U32 ||
                                 callee->ret_type == LIR_T_I64 ||
                                 callee->ret_type == LIR_T_U64 ||
                                 callee->ret_type == LIR_T_F64 ||
                                 callee->ret_type == LIR_T_STR;
                    for (size_t k = 0; k < callee->n_params && ext_ok; k++) {
                        uint32_t pt = callee->param_types[k];
                        if (!(pt == LIR_T_BOOL || pt == LIR_T_I32 ||
                              pt == LIR_T_U32 || pt == LIR_T_I64 ||
                              pt == LIR_T_U64 || pt == LIR_T_F64 ||
                              pt == LIR_T_STR)) {
                            ext_ok = 0;
                        }
                    }
                    if (!ext_ok) {
                        rv_issue(issues, fn->name, pos,
                                 "extern call '%s' uses an unsupported "
                                 "aggregate ABI shape",
                                 callee->name != NULL ? callee->name : "?");
                        rc = 1;
                        type_ok = 0;
                        break;
                    }
                }
                for (size_t k = callee->n_params; k > 0; k--) {
                    if (analysis_pop_expect(
                            mod, fn, &cur, callee->param_types[k - 1u], pos,
                            issues, "call") != 0) {
                        rc = 1;
                        type_ok = 0;
                        break;
                    }
                }
                if (!type_ok) break;
                if (callee->ret_type != LIR_T_VOID &&
                    tstate_push(&cur, callee->ret_type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_CALL_INDIRECT: {
                if (in->a >= mod->n_types ||
                    mod->types[in->a].kind != LIR_T_FN) {
                    rv_issue(issues, fn->name, pos,
                             "call.indirect requires a function type");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                const LangIrType *ft = &mod->types[in->a];
                if (in->b != ft->n_fn_params || in->type != ft->fn_ret) {
                    rv_issue(issues, fn->name, pos,
                             "call.indirect signature mismatch");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                for (uint32_t k = in->b; k > 0; k--) {
                    if (analysis_pop_expect(
                            mod, fn, &cur, ft->fn_params[k - 1u], pos,
                            issues, "call.indirect") != 0) {
                        rc = 1;
                        type_ok = 0;
                        break;
                    }
                }
                if (!type_ok) break;
                if (analysis_pop_expect(mod, fn, &cur, in->a, pos, issues,
                                        "call.indirect") != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (ft->fn_ret != LIR_T_VOID &&
                    tstate_push(&cur, ft->fn_ret) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_CALL_BUILTIN: {
                if (in->a >= (uint32_t)LIR_B_COUNT ||
                    lang_ir_builtin_arity(in->a) != (int)in->b) {
                    rv_issue(issues, fn->name, pos, "invalid builtin call");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (!builtin_supported(in->a)) {
                    const char *bn = lang_ir_builtin_name(in->a);
                    rv_issue(issues, fn->name, pos,
                             "unsupported builtin '%s'",
                             bn != NULL ? bn : "<unknown>");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                for (uint32_t k = in->b; k > 0; k--) {
                    if (analysis_pop_expect(
                            mod, fn, &cur,
                            lang_ir_builtin_arg_type(in->a, k - 1u), pos,
                            issues, "builtin") != 0) {
                        rc = 1;
                        type_ok = 0;
                        break;
                    }
                }
                if (!type_ok) break;
                uint32_t rt = lang_ir_builtin_ret_type(in->a);
                if (rt != LIR_T_VOID && tstate_push(&cur, rt) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_RET:
                fallthrough = 0;
                if (in->type != fn->ret_type) {
                    rv_issue(issues, fn->name, pos,
                             "return type mismatch");
                    rc = 1;
                    type_ok = 0;
                } else if (in->type != LIR_T_VOID &&
                           analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "ret") != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_ARRAY_NEW: {
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_ARRAY) {
                    rv_issue(issues, fn->name, pos,
                             "array.new requires an array type");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                const LangIrType *t = &mod->types[in->type];
                if ((int64_t)in->a != t->len) {
                    rv_issue(issues, fn->name, pos,
                             "array.new element count mismatch");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                for (uint32_t k = 0; k < in->a; k++) {
                    if (analysis_pop_expect(mod, fn, &cur, t->elem, pos,
                                            issues, "array.new") != 0) {
                        rc = 1;
                        type_ok = 0;
                        break;
                    }
                }
                if (type_ok && tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_ARRAY_GET: {
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_ARRAY) {
                    rv_issue(issues, fn->name, pos,
                             "array.get requires an array type");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                uint32_t idx_t = LANG_IR_NO_INDEX;
                if (analysis_pop_any(mod, fn, &cur, pos, issues, "array.get",
                                     &idx_t) != 0 ||
                    !lang_ir_type_is_integer(mod, idx_t)) {
                    if (rc == 0) {
                        rv_issue(issues, fn->name, pos,
                                 "array index must be an integer");
                    }
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                        "array.get") != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (tstate_push(&cur, mod->types[in->type].elem) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_ARRAY_SET: {
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_ARRAY) {
                    rv_issue(issues, fn->name, pos,
                             "array.set requires an array type");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                const LangIrType *t = &mod->types[in->type];
                if (analysis_pop_expect(mod, fn, &cur, t->elem, pos, issues,
                                        "array.set") != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                uint32_t idx_t = LANG_IR_NO_INDEX;
                if (analysis_pop_any(mod, fn, &cur, pos, issues, "array.set",
                                     &idx_t) != 0 ||
                    !lang_ir_type_is_integer(mod, idx_t)) {
                    if (rc == 0) {
                        rv_issue(issues, fn->name, pos,
                                 "array index must be an integer");
                    }
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                        "array.set") != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_STRUCT_NEW: {
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_STRUCT ||
                    (mod->types[in->type].n_fields > 0u &&
                     mod->types[in->type].fields == NULL)) {
                    rv_issue(issues, fn->name, pos,
                             "struct.new requires a struct type");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                const LangIrType *t = &mod->types[in->type];
                if (in->a != t->n_fields) {
                    rv_issue(issues, fn->name, pos,
                             "struct.new field count mismatch");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                for (uint32_t k = t->n_fields; k > 0; k--) {
                    if (analysis_pop_expect(mod, fn, &cur,
                                            t->fields[k - 1u].type, pos,
                                            issues, "struct.new") != 0) {
                        rc = 1;
                        type_ok = 0;
                        break;
                    }
                }
                if (type_ok && tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_STRUCT_GET: {
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_STRUCT ||
                    in->a >= mod->types[in->type].n_fields) {
                    rv_issue(issues, fn->name, pos, "invalid struct.get");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                const LangIrType *t = &mod->types[in->type];
                if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                        "struct.get") != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (tstate_push(&cur, t->fields[in->a].type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_STRUCT_SET: {
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_STRUCT ||
                    in->a >= mod->types[in->type].n_fields) {
                    rv_issue(issues, fn->name, pos, "invalid struct.set");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                const LangIrType *t = &mod->types[in->type];
                if (analysis_pop_expect(mod, fn, &cur, t->fields[in->a].type,
                                        pos, issues, "struct.set") != 0 ||
                    analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                        "struct.set") != 0) {
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_BOX_NEW:
                if (in->type >= mod->n_types || in->type == LIR_T_VOID) {
                    rv_issue(issues, fn->name, pos,
                             "invalid box.new element type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "box.new") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, LIR_T_I64) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_BOX_GET:
                if (in->type >= mod->n_types || in->type == LIR_T_VOID) {
                    rv_issue(issues, fn->name, pos,
                             "invalid box.get element type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                               issues, "box.get") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_BOX_SET:
                if (in->type >= mod->n_types || in->type == LIR_T_VOID) {
                    rv_issue(issues, fn->name, pos,
                             "invalid box.set element type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "box.set") != 0 ||
                           analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                               issues, "box.set") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, LIR_T_I64) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_BOX_FREE:
                if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                        "box.free") != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_LADDR_LOCAL:
                if (in->a >= fn->n_locals) {
                    rv_issue(issues, fn->name, pos,
                             "local index out of range");
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, LIR_T_I64) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_LADDR_GLOBAL:
                if (in->a >= mod->n_globals) {
                    rv_issue(issues, fn->name, pos,
                             "global index out of range");
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, LIR_T_I64) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_LFIELD_ADDR:
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_STRUCT ||
                    in->a >= mod->types[in->type].n_fields ||
                    analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                        issues, "lfield.addr") != 0 ||
                    tstate_push(&cur, LIR_T_I64) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_LARRAY_ADDR: {
                uint32_t idx_t = LANG_IR_NO_INDEX;
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_ARRAY ||
                    analysis_pop_any(mod, fn, &cur, pos, issues,
                                     "larray.addr", &idx_t) != 0 ||
                    !lang_ir_type_is_integer(mod, idx_t) ||
                    analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                        issues, "larray.addr") != 0 ||
                    tstate_push(&cur, LIR_T_I64) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_PTR_LOAD:
                if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                        "ptr.load") != 0 ||
                    tstate_push(&cur, in->type) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_PTR_STORE:
                if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                        "ptr.store") != 0 ||
                    analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                        "ptr.store") != 0 ||
                    tstate_push(&cur, in->type) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_VIEW_NEW:
                if (in->type >= mod->n_types || in->type == LIR_T_VOID ||
                    analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                        issues, "view.new") != 0 ||
                    analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                        issues, "view.new") != 0 ||
                    tstate_push(&cur, LIR_T_I64) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_VIEW_GET:
                if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                        "view.get") != 0 ||
                    tstate_push(&cur, in->type) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_VIEW_SET:
                if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                        "view.set") != 0 ||
                    analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                        "view.set") != 0 ||
                    tstate_push(&cur, in->type) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_VIEW_TARGET:
                if (analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos, issues,
                                        "view.target") != 0 ||
                    tstate_push(&cur, LIR_T_I64) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_VIEW_INDEX_ADDR:
            case LIR_VIEW_INDEX_GET:
            case LIR_VIEW_INDEX_SET: {
                uint32_t idx_t = LANG_IR_NO_INDEX;
                int bad = 0;
                if (in->op == LIR_VIEW_INDEX_SET &&
                    analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                        "view.index.set") != 0) {
                    bad = 1;
                }
                if (!bad && analysis_pop_any(mod, fn, &cur, pos, issues,
                                             "view.index", &idx_t) != 0) {
                    bad = 1;
                }
                if (!bad && !lang_ir_type_is_integer(mod, idx_t)) {
                    bad = 1;
                }
                if (!bad && analysis_pop_expect(mod, fn, &cur, LIR_T_I64, pos,
                                                issues, "view.index") != 0) {
                    bad = 1;
                }
                uint32_t push_t = in->op == LIR_VIEW_INDEX_ADDR
                                      ? LIR_T_I64
                                      : in->type;
                if (!bad && tstate_push(&cur, push_t) != 0) {
                    bad = 1;
                }
                if (bad) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_ENUM_NEW: {
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_ENUM ||
                    mod->types[in->type].variants == NULL ||
                    in->a >= mod->types[in->type].n_variants) {
                    rv_issue(issues, fn->name, pos, "invalid enum.new");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                const LangIrType *t = &mod->types[in->type];
                const LangIrVariant *v = &t->variants[in->a];
                if (in->b != v->n_payload ||
                    (v->n_payload > 0u && v->payload_types == NULL)) {
                    rv_issue(issues, fn->name, pos,
                             "enum.new payload mismatch");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                for (uint32_t k = v->n_payload; k > 0; k--) {
                    if (analysis_pop_expect(mod, fn, &cur,
                                            v->payload_types[k - 1u], pos,
                                            issues, "enum.new") != 0) {
                        rc = 1;
                        type_ok = 0;
                        break;
                    }
                }
                if (type_ok && tstate_push(&cur, in->type) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            case LIR_ENUM_TAG:
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_ENUM) {
                    rv_issue(issues, fn->name, pos,
                             "enum.tag requires an enum type");
                    rc = 1;
                    type_ok = 0;
                } else if (analysis_pop_expect(mod, fn, &cur, in->type, pos,
                                               issues, "enum.tag") != 0) {
                    rc = 1;
                    type_ok = 0;
                } else if (tstate_push(&cur, LIR_T_I32) != 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                    type_ok = 0;
                }
                break;
            case LIR_ENUM_PAYLOAD: {
                if (in->type >= mod->n_types ||
                    mod->types[in->type].kind != LIR_T_ENUM ||
                    mod->types[in->type].variants == NULL ||
                    in->a >= mod->types[in->type].n_variants ||
                    in->b >= mod->types[in->type].variants[in->a].n_payload) {
                    rv_issue(issues, fn->name, pos, "invalid enum.payload");
                    rc = 1;
                    type_ok = 0;
                    break;
                }
                uint32_t pt = mod->types[in->type]
                                  .variants[in->a]
                                  .payload_types[in->b];
                if (analysis_pop_expect(mod, fn, &cur, in->type, pos, issues,
                                        "enum.payload") != 0 ||
                    tstate_push(&cur, pt) != 0) {
                    rc = 1;
                    type_ok = 0;
                }
                break;
            }
            default:
                rv_issue(issues, fn->name, pos,
                         "unsupported opcode %d", (int)in->op);
                rc = 1;
                type_ok = 0;
                break;
        }
        if (rc == 0 && type_ok) {
            if (cur.depth > out->max_depth) out->max_depth = cur.depth;
            if (conditional && jump_target != SIZE_MAX) {
                int mr = state_merge(states, jump_target, &cur, &queue, &qlen,
                                     &qcap);
                if (mr < 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                } else if (mr == 1) {
                    rv_issue(issues, fn->name, pos,
                             "inconsistent operand stack at branch target");
                    rc = 1;
                }
            }
            if (rc == 0 && fallthrough) {
                if (pos + 1u >= n) {
                    rv_issue(issues, fn->name, pos,
                             "function falls off end without ret");
                    rc = 1;
                } else {
                    int mr = state_merge(states, pos + 1u, &cur, &queue,
                                         &qlen, &qcap);
                    if (mr < 0) {
                        rv_issue(issues, fn->name, pos,
                                 "out of memory in analysis");
                        rc = 1;
                    } else if (mr == 1) {
                        rv_issue(issues, fn->name, pos,
                                 "inconsistent operand stack at control-flow "
                                 "join");
                        rc = 1;
                    }
                }
            }
            if (rc == 0 && !conditional && jump_target != SIZE_MAX) {
                int mr = state_merge(states, jump_target, &cur, &queue, &qlen,
                                     &qcap);
                if (mr < 0) {
                    rv_issue(issues, fn->name, pos,
                             "out of memory in analysis");
                    rc = 1;
                } else if (mr == 1) {
                    rv_issue(issues, fn->name, pos,
                             "inconsistent operand stack at jump target");
                    rc = 1;
                }
            }
        }
        tstate_free(&cur);
    }
    for (size_t i = 0; i < n; i++) tstate_free(&states[i]);
    free(states);
    free(label_pos);
    free(queue);
    if (rc != 0) {
        analysis_free(out);
        return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Function lowering helpers                                              */
/* ---------------------------------------------------------------------- */

typedef enum {
    RVC_BEQ = 0,
    RVC_BNE = 1,
    RVC_BLT = 2,
    RVC_BGE = 3,
    RVC_BLTU = 4,
    RVC_BGEU = 5
} RvCond;

typedef struct FnGen {
    Cg *cg;
    const LangIrModule *mod;
    const LangIrFunction *fn;
    const FnAnalysis *an;
    RvLabel *labels;
    size_t label_cap;
} FnGen;

static void cg_init_data(Cg *cg, const LangIrModule *mod) {
    (void)rodata_add(cg, "lang_lit_nl", "\n", 1u);
    (void)rodata_add(cg, "lang_lit_minus", "-", 1u);
    (void)rodata_add(cg, "lang_lit_true", "true", 4u);
    (void)rodata_add(cg, "lang_lit_false", "false", 5u);
    (void)rodata_add(cg, "lang_msg_R0001", k_msg_r0001,
                     sizeof(k_msg_r0001) - 1u);
    (void)rodata_add(cg, "lang_msg_R0002", k_msg_r0002,
                     sizeof(k_msg_r0002) - 1u);
    (void)rodata_add(cg, "lang_msg_cast_range", k_msg_cast,
                     sizeof(k_msg_cast) - 1u);
    (void)rodata_add(cg, "lang_msg_R0003", k_msg_r0003,
                     sizeof(k_msg_r0003) - 1u);
    (void)rodata_add(cg, "lang_msg_R0004", k_msg_contract,
                     sizeof(k_msg_contract) - 1u);
    (void)rodata_add(cg, "lang_msg_assert", k_msg_assert,
                     sizeof(k_msg_assert) - 1u);
    (void)rodata_add(cg, "lang_msg_oom", k_msg_oom,
                     sizeof(k_msg_oom) - 1u);
    (void)rodata_add(cg, "lang_msg_R0005", k_msg_null,
                     sizeof(k_msg_null) - 1u);
    if (cg->shared_runtime) {
        (void)rodata_add(cg, "lang_msg_R0007", k_rt_msg_dangling_view,
                         sizeof(k_rt_msg_dangling_view) - 1u);
        (void)rodata_add(cg, "lang_msg_R0008", k_rt_msg_readonly_view,
                         sizeof(k_rt_msg_readonly_view) - 1u);
        (void)rodata_add(cg, "lang_code_R0002", k_code_r0002,
                         sizeof(k_code_r0002) - 1u);
        (void)rodata_add(cg, "lang_code_R0004", k_code_r0004,
                         sizeof(k_code_r0004) - 1u);
        (void)rodata_add(cg, "lang_code_R0005", k_code_r0005,
                         sizeof(k_code_r0005) - 1u);
        (void)rodata_add(cg, "lang_code_R0007", k_code_r0007,
                         sizeof(k_code_r0007) - 1u);
        (void)rodata_add(cg, "lang_code_R0008", k_code_r0008,
                         sizeof(k_code_r0008) - 1u);
    } else {
        (void)rodata_add(cg, "lang_msg_R0007", k_msg_dangling_view,
                         sizeof(k_msg_dangling_view) - 1u);
        (void)rodata_add(cg, "lang_msg_R0008", k_msg_readonly_view,
                         sizeof(k_msg_readonly_view) - 1u);
    }
    (void)bss_alloc(cg, "lang_heap_cur", 8u, 8u);
    (void)bss_alloc(cg, "lang_heap_end", 8u, 8u);
    for (size_t i = 0; i < mod->n_strings; i++) {
        char nm[64];
        (void)snprintf(nm, sizeof(nm), "lang_str_data_%zu", i);
        const LangIrString *s = &mod->strings[i];
        if (rodata_add(cg, nm, s->data, s->len) < 0) return;
        (void)snprintf(nm, sizeof(nm), "lang_str_desc_%zu", i);
        if (bss_alloc(cg, nm, 16u, 8u) < 0) return;
    }
    for (size_t i = 0; i < mod->n_globals; i++) {
        char nm[64];
        (void)snprintf(nm, sizeof(nm), "lang_global_%zu", i);
        if (bss_alloc(cg, nm, 8u, 8u) < 0) return;
    }
}

static void sanitize_ident(const char *s, char *out, size_t cap) {
    if (cap == 0) return;
    size_t n = 0;
    if (s != NULL) {
        for (size_t i = 0; s[i] != '\0' && n + 1u < cap; i++) {
            unsigned char c = (unsigned char)s[i];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_') {
                out[n++] = (char)c;
            } else {
                out[n++] = '_';
            }
        }
    }
    if (n == 0 && cap > 1u) out[n++] = 'f';
    out[n] = '\0';
}

static void fn_symbol_name(const LangIrModule *mod, size_t fi, char *buf,
                           size_t cap) {
    const LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern) {
        (void)snprintf(buf, cap, "%s", fn->name != NULL ? fn->name : "extern");
        return;
    }
    if (fn->name != NULL && strcmp(fn->name, "main") == 0) {
        (void)snprintf(buf, cap, "main");
        return;
    }
    char san[65];
    sanitize_ident(fn->name, san, sizeof(san));
    (void)snprintf(buf, cap, "lang_fn_%zu_%s", fi, san);
}

static void materialize_symbol(Cg *cg, RvReg rd, const char *sym) {
    TRY(cg, rv_lui_symbol(cg->code, rd, sym));
    TRY(cg, rv_addi_symbol(cg->code, rd, rd, sym));
}

static void slot_load(Cg *cg, size_t slot, RvReg rd) {
    int64_t off = -(int64_t)((slot + 1u) * 8u);
    if (off >= -2048 && off <= 2047) {
        TRY(cg, rv_ld(cg->code, rd, RV_S0, (int32_t)off));
        return;
    }
    RvReg tmp = (rd == RV_T6) ? RV_T5 : RV_T6;
    TRY(cg, rv_li(cg->code, tmp, (uint64_t)off));
    TRY(cg, rv_add(cg->code, tmp, RV_S0, tmp));
    TRY(cg, rv_ld(cg->code, rd, tmp, 0));
}

static void slot_store(Cg *cg, size_t slot, RvReg rs) {
    int64_t off = -(int64_t)((slot + 1u) * 8u);
    if (off >= -2048 && off <= 2047) {
        TRY(cg, rv_sd(cg->code, rs, RV_S0, (int32_t)off));
        return;
    }
    RvReg tmp = (rs == RV_T6) ? RV_T5 : RV_T6;
    TRY(cg, rv_li(cg->code, tmp, (uint64_t)off));
    TRY(cg, rv_add(cg->code, tmp, RV_S0, tmp));
    TRY(cg, rv_sd(cg->code, rs, tmp, 0));
}

/* Pick a temporary register distinct from the two live operands. */
static RvReg pick_tmp2(RvReg a, RvReg b) {
    if (a != RV_T6 && b != RV_T6) return RV_T6;
    if (a != RV_T5 && b != RV_T5) return RV_T5;
    return RV_T4;
}

static void emit_ld_off(Cg *cg, RvReg rd, RvReg base, int64_t off) {
    if (off >= -2048 && off <= 2047) {
        TRY(cg, rv_ld(cg->code, rd, base, (int32_t)off));
        return;
    }
    RvReg tmp = pick_tmp2(rd, base);
    TRY(cg, rv_li(cg->code, tmp, (uint64_t)off));
    TRY(cg, rv_add(cg->code, tmp, base, tmp));
    TRY(cg, rv_ld(cg->code, rd, tmp, 0));
}

static void emit_st_off(Cg *cg, RvReg rs, RvReg base, int64_t off) {
    if (off >= -2048 && off <= 2047) {
        TRY(cg, rv_sd(cg->code, rs, base, (int32_t)off));
        return;
    }
    RvReg tmp = pick_tmp2(rs, base);
    TRY(cg, rv_li(cg->code, tmp, (uint64_t)off));
    TRY(cg, rv_add(cg->code, tmp, base, tmp));
    TRY(cg, rv_sd(cg->code, rs, tmp, 0));
}

static void emit_ld_cell(Cg *cg, LangIrNativeSlot slot, RvReg rd, RvReg base,
                         int64_t off) {
    int64_t total = off + (int64_t)slot.offset;
    int fits = total >= -2048 && total <= 2047;
    RvReg tmp = fits ? base : pick_tmp2(rd, base);
    if (!fits) {
        TRY(cg, rv_li(cg->code, tmp, (uint64_t)total));
        TRY(cg, rv_add(cg->code, tmp, base, tmp));
    }
    int32_t imm = fits ? (int32_t)total : 0;
    if (slot.width == 1u) {
        TRY(cg, slot.is_signed ? rv_lb(cg->code, rd, tmp, imm)
                               : rv_lbu(cg->code, rd, tmp, imm));
    } else if (slot.width == 2u) {
        TRY(cg, slot.is_signed ? rv_lh(cg->code, rd, tmp, imm)
                               : rv_lhu(cg->code, rd, tmp, imm));
    } else if (slot.width == 4u) {
        TRY(cg, slot.is_signed ? rv_lw(cg->code, rd, tmp, imm)
                               : rv_lwu(cg->code, rd, tmp, imm));
    } else {
        TRY(cg, rv_ld(cg->code, rd, tmp, imm));
    }
}

static void emit_st_cell(Cg *cg, LangIrNativeSlot slot, RvReg rs, RvReg base,
                         int64_t off) {
    int64_t total = off + (int64_t)slot.offset;
    int fits = total >= -2048 && total <= 2047;
    RvReg tmp = fits ? base : pick_tmp2(rs, base);
    if (!fits) {
        TRY(cg, rv_li(cg->code, tmp, (uint64_t)total));
        TRY(cg, rv_add(cg->code, tmp, base, tmp));
    }
    int32_t imm = fits ? (int32_t)total : 0;
    if (slot.width == 1u) TRY(cg, rv_sb(cg->code, rs, tmp, imm));
    else if (slot.width == 2u) TRY(cg, rv_sh(cg->code, rs, tmp, imm));
    else if (slot.width == 4u) TRY(cg, rv_sw(cg->code, rs, tmp, imm));
    else TRY(cg, rv_sd(cg->code, rs, tmp, imm));
}

static LangIrNativeSlot array_cell(LangIrNativeSlot elem, uint64_t k) {
    elem.offset = k * (uint64_t)elem.width;
    return elem;
}

static const char *rt_sym(Cg *cg, const char *inline_name,
                          const char *shared_name) {
    return cg->shared_runtime ? shared_name : inline_name;
}

static void emit_rt_alloc_call(Cg *cg) {
    if (cg->shared_runtime) {
        TRY(cg, rv_jal_symbol(cg->code, RV_RA, "lang_rt_alloc", 0));
    } else {
        TRY(cg, rv_jal_symbol(cg->code, RV_RA, "__lang_rt_alloc", 0));
    }
}

static void emit_copy_words(Cg *cg, RvReg dst, RvReg src, uint64_t words) {
    for (uint64_t i = 0; i < words; i++) {
        emit_ld_off(cg, RV_T4, src, (int64_t)(8u * i));
        if (cg->failed) return;
        emit_st_off(cg, RV_T4, dst, (int64_t)(8u * i));
        if (cg->failed) return;
    }
}

/* ---------------------------------------------------------------------- */
/* DWARF .debug_line/.debug_info/.eh_frame collection                    */
/* ---------------------------------------------------------------------- */

static void cg_record_line(Cg *cg, size_t off, uint32_t line, uint32_t col) {
    if (cg->failed || line == 0u || off >= rv_code_size(cg->code)) {
        return;
    }
    if (cg->n_dline_rows > 0u) {
        DLineRow *prev = &cg->dline_rows[cg->n_dline_rows - 1u];
        if (prev->seq == cg->n_dline_ends && prev->off == off) {
            return; /* never emit duplicate-address rows */
        }
    }
    if (cg->n_dline_rows == cg->cap_dline_rows) {
        size_t nc = cg->cap_dline_rows == 0u ? 64u : cg->cap_dline_rows * 2u;
        DLineRow *grown =
            (DLineRow *)realloc(cg->dline_rows, nc * sizeof(DLineRow));
        if (grown == NULL) {
            cg_failf(cg, "out of memory recording debug lines");
            return;
        }
        cg->dline_rows = grown;
        cg->cap_dline_rows = nc;
    }
    DLineRow *row = &cg->dline_rows[cg->n_dline_rows++];
    row->off = off;
    row->line = line;
    row->col = col;
    row->seq = cg->n_dline_ends;
}

static void cg_end_debug_sequence(Cg *cg) {
    if (cg->failed) {
        return;
    }
    if (cg->n_dline_ends == cg->cap_dline_ends) {
        size_t nc = cg->cap_dline_ends == 0u ? 16u : cg->cap_dline_ends * 2u;
        size_t *grown =
            (size_t *)realloc(cg->dline_ends, nc * sizeof(size_t));
        if (grown == NULL) {
            cg_failf(cg, "out of memory recording debug sequences");
            return;
        }
        cg->dline_ends = grown;
        cg->cap_dline_ends = nc;
    }
    cg->dline_ends[cg->n_dline_ends++] = rv_code_size(cg->code);
}

static void free_lex_blocks(DwarfLexBlock *blocks, size_t n) {
    if (blocks == NULL) {
        return;
    }
    for (size_t i = 0u; i < n; i++) {
        free(blocks[i].vars);
        free_lex_blocks(blocks[i].children, blocks[i].n_children);
    }
    free(blocks);
}

static int clone_lex_blocks(const DwarfLexBlock *src, size_t n,
                            uint64_t add, DwarfLexBlock **out) {
    *out = NULL;
    if (n == 0u || src == NULL) {
        return 0;
    }
    DwarfLexBlock *dst = (DwarfLexBlock *)calloc(n, sizeof(DwarfLexBlock));
    if (dst == NULL) {
        return -1;
    }
    for (size_t i = 0u; i < n; i++) {
        dst[i].low_pc = src[i].low_pc + add;
        dst[i].high_pc = src[i].high_pc + add;
        if (src[i].n_vars > 0u && src[i].vars != NULL) {
            dst[i].vars =
                (DwarfVarInfo *)calloc(src[i].n_vars, sizeof(DwarfVarInfo));
            if (dst[i].vars == NULL) {
                free_lex_blocks(dst, n);
                return -1;
            }
            memcpy(dst[i].vars, src[i].vars,
                   src[i].n_vars * sizeof(DwarfVarInfo));
            dst[i].n_vars = src[i].n_vars;
        }
        if (src[i].n_children > 0u && src[i].children != NULL) {
            if (clone_lex_blocks(src[i].children, src[i].n_children, add,
                                 &dst[i].children) != 0) {
                free_lex_blocks(dst, n);
                return -1;
            }
            dst[i].n_children = src[i].n_children;
        }
    }
    *out = dst;
    return 0;
}

static void cg_add_dfunc(Cg *cg, const char *name, size_t low_off,
                         size_t high_off, uint32_t decl_line,
                         size_t body_off, uint32_t frame_size,
                         DwarfType ret_type, const DwarfVarInfo *params,
                         size_t n_params, const DwarfVarInfo *locals,
                         size_t n_locals, const DwarfLexBlock *blocks,
                         size_t n_blocks) {
    if (cg->failed || high_off <= low_off) {
        return;
    }
    if (cg->n_dfuncs == cg->cap_dfuncs) {
        size_t nc = cg->cap_dfuncs == 0u ? 16u : cg->cap_dfuncs * 2u;
        DFunc *grown = (DFunc *)realloc(cg->dfuncs, nc * sizeof(DFunc));
        if (grown == NULL) {
            cg_failf(cg, "out of memory recording debug functions");
            return;
        }
        cg->dfuncs = grown;
        cg->cap_dfuncs = nc;
    }
    const char *src = (name != NULL && name[0] != '\0') ? name : "?";
    char *copy = dup_str(src);
    if (copy == NULL) {
        cg_failf(cg, "out of memory recording debug functions");
        return;
    }
    DwarfVarInfo *pcopy = NULL;
    DwarfVarInfo *lcopy = NULL;
    if (n_params > 0u && params != NULL) {
        pcopy = (DwarfVarInfo *)calloc(n_params, sizeof(DwarfVarInfo));
        if (pcopy == NULL) {
            free(copy);
            cg_failf(cg, "out of memory recording debug functions");
            return;
        }
        memcpy(pcopy, params, n_params * sizeof(DwarfVarInfo));
    } else {
        n_params = 0u;
    }
    if (n_locals > 0u && locals != NULL) {
        lcopy = (DwarfVarInfo *)calloc(n_locals, sizeof(DwarfVarInfo));
        if (lcopy == NULL) {
            free(copy);
            free(pcopy);
            cg_failf(cg, "out of memory recording debug functions");
            return;
        }
        memcpy(lcopy, locals, n_locals * sizeof(DwarfVarInfo));
    } else {
        n_locals = 0u;
    }
    DwarfLexBlock *bcopy = NULL;
    if (clone_lex_blocks(blocks, n_blocks, 0u, &bcopy) != 0) {
        free(copy);
        free(pcopy);
        free(lcopy);
        cg_failf(cg, "out of memory recording debug lexical blocks");
        return;
    }
    if (blocks == NULL) {
        n_blocks = 0u;
    }
    DFunc *df = &cg->dfuncs[cg->n_dfuncs++];
    df->name = copy;
    df->low_off = low_off;
    df->high_off = high_off;
    df->decl_line = decl_line;
    df->body_off = body_off;
    df->frame_size = frame_size;
    df->ret_type = ret_type;
    df->params = pcopy;
    df->n_params = n_params;
    df->locals = lcopy;
    df->n_locals = n_locals;
    df->blocks = bcopy;
    df->n_blocks = n_blocks;
}

static const char *cg_debug_source_name(Cg *cg, char *buf, size_t cap) {
    const char *fallback = "input.lore";
    if (cg->source_path == NULL || cg->source_path[0] == '\0' || cap == 0u) {
        return fallback;
    }
    const char *p = cg->source_path;
    int absolute = (*p == '/' || *p == '\\') ? 1 : 0;
    if (!absolute && strlen(p) < cap &&
        dwarf_line_normalize_path(p, buf, cap) == DWARF_LINE_OK) {
        return buf;
    }
    const char *leaf = p;
    for (const char *q = p; *q != '\0'; q++) {
        if (*q == '/' || *q == '\\') {
            leaf = q + 1;
        }
    }
    if (*leaf != '\0' && strlen(leaf) < cap &&
        dwarf_line_normalize_path(leaf, buf, cap) == DWARF_LINE_OK) {
        return buf;
    }
    return fallback;
}

static int cg_build_debug_line(Cg *cg, int for_exec, size_t code_file_off,
                               uint8_t **out_buf, size_t *out_len) {
    *out_buf = NULL;
    *out_len = 0u;
    DwarfLineOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.flags = DWARF_LINE_OPT_NORMALIZE_PATHS;
    DwarfLineBuilder *builder = NULL;
    int rc = dwarf_line_builder_new(&opts, &builder);
    if (rc != DWARF_LINE_OK) {
        cg_failf(cg, "failed to create DWARF line builder");
        return 1;
    }
    char rel_buf[512];
    const char *debug_file = cg_debug_source_name(cg, rel_buf, sizeof(rel_buf));
    uint32_t file = 0u;
    rc = dwarf_line_add_file(builder, debug_file, &file);
    if (rc != DWARF_LINE_OK) {
        dwarf_line_builder_free(builder);
        cg_failf(cg, "failed to add DWARF debug file");
        return 1;
    }
    size_t text_len = rv_code_size(cg->code);
    uint64_t base = for_exec
                        ? (uint64_t)DIRECT_RISCV64_BASE_VADDR +
                              (uint64_t)code_file_off
                        : 0u;
    uint64_t text_end = base + (uint64_t)text_len;
    size_t ri = 0u;
    for (size_t seq = 0u; seq < cg->n_dline_ends; seq++) {
        size_t first = ri;
        while (ri < cg->n_dline_rows && cg->dline_rows[ri].seq == seq) {
            ri++;
        }
        if (ri == first) {
            continue;
        }
        uint64_t last_addr = 0u;
        int have_row = 0;
        for (size_t k = first; k < ri; k++) {
            const DLineRow *row = &cg->dline_rows[k];
            if (row->off >= text_len) {
                continue;
            }
            uint64_t addr = base + (uint64_t)row->off;
            if (have_row && addr <= last_addr) {
                continue;
            }
            rc = dwarf_line_add_row(builder, file, addr, row->line, row->col);
            if (rc != DWARF_LINE_OK) {
                dwarf_line_builder_free(builder);
                cg_failf(cg, "failed to record DWARF debug line row");
                return 1;
            }
            last_addr = addr;
            have_row = 1;
        }
        if (!have_row) {
            continue;
        }
        uint64_t end_addr = base + (uint64_t)cg->dline_ends[seq];
        if (end_addr > text_end) {
            end_addr = text_end;
        }
        if (end_addr <= last_addr) {
            end_addr = last_addr + 1u;
            if (end_addr > text_end) {
                end_addr = text_end;
            }
        }
        if (end_addr <= last_addr) {
            continue;
        }
        rc = dwarf_line_end_sequence(builder, end_addr);
        if (rc != DWARF_LINE_OK) {
            dwarf_line_builder_free(builder);
            cg_failf(cg, "failed to close DWARF debug line sequence");
            return 1;
        }
    }
    uint64_t leftover_last = 0u;
    int have_leftover = 0;
    while (ri < cg->n_dline_rows) {
        const DLineRow *row = &cg->dline_rows[ri++];
        if (row->off >= text_len) {
            continue;
        }
        uint64_t addr = base + (uint64_t)row->off;
        if (have_leftover && addr <= leftover_last) {
            continue;
        }
        rc = dwarf_line_add_row(builder, file, addr, row->line, row->col);
        if (rc != DWARF_LINE_OK) {
            dwarf_line_builder_free(builder);
            cg_failf(cg, "failed to record DWARF debug line row");
            return 1;
        }
        leftover_last = addr;
        have_leftover = 1;
    }
    if (have_leftover && text_end > leftover_last) {
        rc = dwarf_line_end_sequence(builder, text_end);
        if (rc != DWARF_LINE_OK) {
            dwarf_line_builder_free(builder);
            cg_failf(cg, "failed to close DWARF debug line sequence");
            return 1;
        }
    }
    rc = dwarf_line_build(builder, out_buf, out_len);
    dwarf_line_builder_free(builder);
    if (rc != DWARF_LINE_OK) {
        cg_failf(cg, "failed to build DWARF .debug_line section");
        return 1;
    }
    return 0;
}

typedef struct DwarfSections {
    uint8_t *info;
    size_t info_len;
    uint8_t *abbrev;
    size_t abbrev_len;
    uint8_t *str;
    size_t str_len;
    uint8_t *eh_frame;
    size_t eh_frame_len;
    DwarfRelocList info_relocs;
    DwarfRelocList eh_frame_relocs;
} DwarfSections;

static void dwarf_sections_free(DwarfSections *d) {
    free(d->info);
    free(d->abbrev);
    free(d->str);
    free(d->eh_frame);
    free(d->info_relocs.v);
    free(d->eh_frame_relocs.v);
    memset(d, 0, sizeof(*d));
}

static uint32_t rv_fn_decl_line(const LangIrFunction *fn) {
    if (fn->decl_line != 0u) {
        return fn->decl_line;
    }
    for (size_t i = 0u; i < fn->n_instrs; i++) {
        if (fn->instrs[i].line != 0u) {
            return fn->instrs[i].line;
        }
    }
    return 1u;
}

static DwarfTypeKind rv_ir_type_kind(LangIrTypeKind k) {
    switch (k) {
    case LIR_T_VOID:
        return DWARF_TYPE_VOID;
    case LIR_T_BOOL:
        return DWARF_TYPE_BOOL;
    case LIR_T_I32:
        return DWARF_TYPE_I32;
    case LIR_T_I64:
        return DWARF_TYPE_I64;
    case LIR_T_U32:
        return DWARF_TYPE_U32;
    case LIR_T_U64:
        return DWARF_TYPE_U64;
    case LIR_T_F64:
        return DWARF_TYPE_F64;
    case LIR_T_STR:
        return DWARF_TYPE_STR;
    case LIR_T_ARRAY:
        return DWARF_TYPE_ARRAY;
    case LIR_T_STRUCT:
        return DWARF_TYPE_STRUCT;
    case LIR_T_ENUM:
        return DWARF_TYPE_ENUM;
    default:
        return DWARF_TYPE_OPAQUE;
    }
}

static void cg_init_type_pool(Cg *cg, const LangIrModule *mod) {
    if (mod == NULL || mod->n_types == 0u) {
        return;
    }
    size_t n = mod->n_types;
    uint32_t *map = (uint32_t *)calloc(n, sizeof(uint32_t));
    uint32_t *desc = (uint32_t *)calloc(n, sizeof(uint32_t));
    uint32_t *aux = (uint32_t *)calloc(n, sizeof(uint32_t));
    DwarfTypePool *pool = dwarf_type_pool_new();
    if (map == NULL || desc == NULL || aux == NULL || pool == NULL) {
        free(map);
        free(desc);
        free(aux);
        if (pool != NULL) dwarf_type_pool_free(pool);
        cg_failf(cg, "out of memory building DWARF type pool");
        return;
    }
    int failed = 0;
    for (size_t i = 0u; i < n && !failed; i++) {
        const LangIrType *t = &mod->types[i];
        if (t->kind == LIR_T_VOID || t->kind == LIR_T_STR ||
            t->kind == LIR_T_ARRAY || t->kind == LIR_T_STRUCT ||
            t->kind == LIR_T_ENUM) {
            continue;
        }
        uint32_t idx =
            dwarf_type_pool_alloc(pool, rv_ir_type_kind(t->kind), NULL);
        if (idx == 0u) {
            failed = 1;
            break;
        }
        map[i] = idx;
    }
    uint32_t char_idx = 0u;
    for (size_t i = 0u; i < n && !failed; i++) {
        const LangIrType *t = &mod->types[i];
        if (t->kind != LIR_T_STR) {
            continue;
        }
        if (char_idx == 0u) {
            char_idx = dwarf_type_pool_alloc(pool, DWARF_TYPE_CHAR, "char");
            if (char_idx == 0u) {
                failed = 1;
                break;
            }
        }
        if (LIR_T_U64 >= n || map[LIR_T_U64] == 0u) {
            failed = 1;
            break;
        }
        uint32_t data_ptr =
            dwarf_type_pool_alloc(pool, DWARF_TYPE_POINTER, NULL);
        uint32_t sdesc = dwarf_type_pool_alloc(pool, DWARF_TYPE_STRUCT, "str");
        uint32_t vptr =
            dwarf_type_pool_alloc(pool, DWARF_TYPE_POINTER, NULL);
        if (data_ptr == 0u || sdesc == 0u || vptr == 0u ||
            dwarf_type_pool_set_pointer(pool, data_ptr, char_idx) != 0) {
            failed = 1;
            break;
        }
        DwarfFieldInfo fields[2];
        memset(fields, 0, sizeof(fields));
        fields[0].name = "data";
        fields[0].type = data_ptr;
        fields[0].byte_offset = 0u;
        fields[1].name = "len";
        fields[1].type = map[LIR_T_U64];
        fields[1].byte_offset = 8u;
        if (dwarf_type_pool_set_fields(pool, sdesc, fields, 2u) != 0 ||
            dwarf_type_pool_set_pointer(pool, vptr, sdesc) != 0) {
            failed = 1;
            break;
        }
        desc[i] = sdesc;
        aux[i] = data_ptr;
        map[i] = vptr;
    }
    free(desc);
    free(aux);
    if (failed) {
        free(map);
        dwarf_type_pool_free(pool);
        cg_failf(cg, "failed to build DWARF type pool");
        return;
    }
    cg->type_pool = pool;
    cg->type_map = map;
    cg->n_type_map = n;
}

static DwarfType dwarf_type_for_ir(const Cg *cg, const LangIrModule *mod,
                                   uint32_t type) {
    DwarfType dt;
    memset(&dt, 0, sizeof(dt));
    dt.kind = DWARF_TYPE_NONE;
    if (mod == NULL || type == LANG_IR_NO_INDEX || (size_t)type >= mod->n_types) {
        return dt;
    }
    if (cg != NULL && cg->type_map != NULL && (size_t)type < cg->n_type_map &&
        cg->type_map[type] != 0u && mod->types[type].kind != LIR_T_VOID) {
        dt.type_index = cg->type_map[type];
    }
    switch (mod->types[type].kind) {
    case LIR_T_VOID:
        dt.kind = DWARF_TYPE_VOID;
        break;
    case LIR_T_BOOL:
        dt.kind = DWARF_TYPE_BOOL;
        break;
    case LIR_T_I32:
        dt.kind = DWARF_TYPE_I32;
        break;
    case LIR_T_I64:
        dt.kind = DWARF_TYPE_I64;
        break;
    case LIR_T_U32:
        dt.kind = DWARF_TYPE_U32;
        break;
    case LIR_T_U64:
        dt.kind = DWARF_TYPE_U64;
        break;
    case LIR_T_F64:
        dt.kind = DWARF_TYPE_F64;
        break;
    case LIR_T_STR:
        dt.kind = DWARF_TYPE_STR;
        break;
    case LIR_T_ARRAY:
        dt.kind = DWARF_TYPE_ARRAY;
        break;
    case LIR_T_STRUCT:
        dt.kind = DWARF_TYPE_STRUCT;
        dt.name = mod->types[type].name;
        break;
    case LIR_T_ENUM:
        dt.kind = DWARF_TYPE_ENUM;
        dt.name = mod->types[type].name;
        break;
    default:
        dt.kind = DWARF_TYPE_OPAQUE;
        break;
    }
    return dt;
}

static uint32_t rv_fn_local_decl_line(const LangIrFunction *fn, uint32_t idx,
                                      uint32_t fallback) {
    for (size_t i = 0u; i < fn->n_instrs; i++) {
        const LangIrInstr *in = &fn->instrs[i];
        if ((in->op == LIR_LOAD_LOCAL || in->op == LIR_STORE_LOCAL) &&
            in->a == idx && in->line != 0u) {
            return in->line;
        }
    }
    return fallback;
}

static DwarfType rv_fn_param_dwarf_type(const Cg *cg,
                                        const LangIrModule *mod,
                                        const LangIrFunction *fn, size_t k) {
    if (fn->locals != NULL && k < fn->n_locals) {
        return dwarf_type_for_ir(cg, mod, fn->locals[k].type);
    }
    if (fn->param_types != NULL && k < fn->n_params) {
        return dwarf_type_for_ir(cg, mod, fn->param_types[k]);
    }
    return dwarf_type_for_ir(cg, mod, LANG_IR_NO_INDEX);
}

static DwarfType rv_fn_local_dwarf_type(const Cg *cg,
                                        const LangIrModule *mod,
                                        const LangIrFunction *fn, size_t k) {
    if (fn->locals != NULL && k < fn->n_locals) {
        return dwarf_type_for_ir(cg, mod, fn->locals[k].type);
    }
    return dwarf_type_for_ir(cg, mod, LANG_IR_NO_INDEX);
}

static const char *rv_fn_local_name(const LangIrFunction *fn, size_t k) {
    if (fn->locals != NULL && k < fn->n_locals) {
        return fn->locals[k].name;
    }
    return NULL;
}

/* RV64I locals live at s0 - 8*(idx+1); the CFI frame base CFA is s0+16,
 * so each home slot is DW_OP_fbreg -(24 + 8*idx) from the CFA. */
static void cg_build_rv_vars(Cg *cg, const LangIrModule *mod,
                             const LangIrFunction *fn, uint32_t decl_line,
                             DwarfVarInfo **out_params,
                             size_t *out_nparams,
                             DwarfVarInfo **out_locals,
                             size_t *out_nlocals) {
    *out_params = NULL;
    *out_nparams = 0u;
    *out_locals = NULL;
    *out_nlocals = 0u;
    size_t np = fn->n_params;
    size_t start = fn->n_params;
    size_t nl = fn->n_locals > start ? fn->n_locals - start : 0u;
    if (np > 0u) {
        DwarfVarInfo *vars =
            (DwarfVarInfo *)calloc(np, sizeof(DwarfVarInfo));
        if (vars == NULL) {
            cg_failf(cg, "out of memory recording debug variables");
            return;
        }
        for (size_t k = 0u; k < np; k++) {
            vars[k].name = rv_fn_local_name(fn, k);
            vars[k].type = rv_fn_param_dwarf_type(cg, mod, fn, k);
            vars[k].decl_line = decl_line;
            if (k < fn->n_locals) {
                vars[k].loc.kind = DWARF_LOC_FBREG;
                vars[k].loc.offset = -((int64_t)24 + (int64_t)(8u * k));
            }
        }
        *out_params = vars;
        *out_nparams = np;
    }
    if (nl > 0u) {
        DwarfVarInfo *vars =
            (DwarfVarInfo *)calloc(nl, sizeof(DwarfVarInfo));
        if (vars == NULL) {
            free(*out_params);
            *out_params = NULL;
            *out_nparams = 0u;
            cg_failf(cg, "out of memory recording debug variables");
            return;
        }
        for (size_t j = 0u; j < nl; j++) {
            size_t idx = start + j;
            vars[j].name = rv_fn_local_name(fn, idx);
            vars[j].type = rv_fn_local_dwarf_type(cg, mod, fn, idx);
            vars[j].decl_line =
                rv_fn_local_decl_line(fn, (uint32_t)idx, decl_line);
            vars[j].loc.kind = DWARF_LOC_FBREG;
            vars[j].loc.offset = -((int64_t)24 + (int64_t)(8u * idx));
        }
        *out_locals = vars;
        *out_nlocals = nl;
    }
}

static int build_lex_blocks(const LangIrFunction *fn,
                            const DwarfVarInfo *locals, size_t n_locals,
                            size_t low_off, size_t high_off,
                            const size_t *local_low,
                            const size_t *local_high,
                            DwarfLexBlock **out_blocks, size_t *out_n) {
    *out_blocks = NULL;
    *out_n = 0u;
    if (n_locals == 0u || locals == NULL || high_off <= low_off) {
        return 0;
    }
    size_t *lo = (size_t *)calloc(n_locals, sizeof(size_t));
    size_t *hi = (size_t *)calloc(n_locals, sizeof(size_t));
    size_t *suf_lo = (size_t *)calloc(n_locals, sizeof(size_t));
    size_t *suf_hi = (size_t *)calloc(n_locals, sizeof(size_t));
    if (lo == NULL || hi == NULL || suf_lo == NULL || suf_hi == NULL) {
        free(lo);
        free(hi);
        free(suf_lo);
        free(suf_hi);
        return -1;
    }
    for (size_t j = 0u; j < n_locals; j++) {
        size_t idx = fn->n_params + j;
        size_t l = (local_low != NULL && idx < fn->n_locals)
                       ? local_low[idx]
                       : SIZE_MAX;
        size_t h = (local_high != NULL && idx < fn->n_locals)
                       ? local_high[idx]
                       : 0u;
        if (l == SIZE_MAX || h == 0u || h <= l || l < low_off || h > high_off) {
            l = low_off;
            h = high_off;
        }
        lo[j] = l;
        hi[j] = h;
    }
    suf_lo[n_locals - 1u] = lo[n_locals - 1u];
    suf_hi[n_locals - 1u] = hi[n_locals - 1u];
    for (size_t j = n_locals - 1u; j > 0u; j--) {
        size_t k = j - 1u;
        suf_lo[k] = lo[k] < suf_lo[j] ? lo[k] : suf_lo[j];
        suf_hi[k] = hi[k] > suf_hi[j] ? hi[k] : suf_hi[j];
    }
    DwarfLexBlock *child = NULL;
    size_t j = n_locals;
    while (j > 0u) {
        size_t first = j - 1u;
        while (first > 0u && suf_lo[first - 1u] == suf_lo[first] &&
               suf_hi[first - 1u] == suf_hi[first]) {
            first--;
        }
        size_t nv = j - first;
        DwarfLexBlock *node =
            (DwarfLexBlock *)calloc(1u, sizeof(DwarfLexBlock));
        DwarfVarInfo *vars =
            (DwarfVarInfo *)calloc(nv, sizeof(DwarfVarInfo));
        if (node == NULL || vars == NULL) {
            free(node);
            free(vars);
            free_lex_blocks(child, 1u);
            free(lo);
            free(hi);
            free(suf_lo);
            free(suf_hi);
            return -1;
        }
        for (size_t v = 0u; v < nv; v++) {
            vars[v] = locals[first + v];
        }
        node->vars = vars;
        node->n_vars = nv;
        node->low_pc = suf_lo[first];
        node->high_pc = suf_hi[first];
        if (child != NULL) {
            node->children = child;
            node->n_children = 1u;
        }
        child = node;
        j = first;
    }
    free(lo);
    free(hi);
    free(suf_lo);
    free(suf_hi);
    *out_blocks = child;
    *out_n = 1u;
    return 0;
}

static int cg_build_dwarf_sections(Cg *cg, int for_exec, size_t code_file_off,
                                   DwarfSections *out) {
    memset(out, 0, sizeof(*out));
    uint64_t base = for_exec
                        ? (uint64_t)DIRECT_RISCV64_BASE_VADDR +
                              (uint64_t)code_file_off
                        : 0u;
    size_t text_len = rv_code_size(cg->code);
    DwarfFuncInfo *fi = NULL;
    DwarfLexBlock **tblocks = NULL;
    size_t nf = cg->n_dfuncs;
    if (nf > 0u) {
        fi = (DwarfFuncInfo *)calloc(nf, sizeof(DwarfFuncInfo));
        tblocks = (DwarfLexBlock **)calloc(nf, sizeof(DwarfLexBlock *));
        if (fi == NULL || tblocks == NULL) {
            free(fi);
            free(tblocks);
            cg_failf(cg, "out of memory building DWARF info");
            return 1;
        }
        for (size_t i = 0u; i < nf; i++) {
            const DFunc *df = &cg->dfuncs[i];
            fi[i].name = df->name;
            fi[i].low_pc = base + (uint64_t)df->low_off;
            fi[i].high_pc = base + (uint64_t)df->high_off;
            fi[i].decl_file = 1u;
            fi[i].decl_line = df->decl_line == 0u ? 1u : df->decl_line;
            fi[i].body_pc = base + (uint64_t)df->body_off;
            fi[i].frame_size = df->frame_size;
            fi[i].ret_type = df->ret_type;
            fi[i].params = df->params;
            fi[i].n_params = df->n_params;
            fi[i].locals = df->locals;
            fi[i].n_locals = df->n_locals;
            if (df->blocks != NULL && df->n_blocks > 0u) {
                if (clone_lex_blocks(df->blocks, df->n_blocks, base,
                                     &tblocks[i]) != 0) {
                    for (size_t k = 0u; k < i; k++) {
                        free_lex_blocks(tblocks[k], cg->dfuncs[k].n_blocks);
                    }
                    free(tblocks);
                    free(fi);
                    cg_failf(cg, "out of memory translating DWARF lexical blocks");
                    return 1;
                }
                fi[i].blocks = tblocks[i];
                fi[i].n_blocks = df->n_blocks;
            }
        }
    }
    char rel_buf[512];
    const char *debug_file = cg_debug_source_name(cg, rel_buf, sizeof(rel_buf));
    DwarfInfoModule mod;
    memset(&mod, 0, sizeof(mod));
    mod.arch = DWARF_ARCH_RISCV64;
    mod.source_name = debug_file;
    mod.comp_dir = ".";
    mod.text_low = base;
    mod.text_high = base + (uint64_t)text_len;
    mod.funcs = fi;
    mod.n_funcs = nf;
    mod.type_pool = cg->type_pool;
    int rc = 0;
    if (!for_exec) {
        DwarfInfoImages imgs;
        memset(&imgs, 0, sizeof(imgs));
        rc = dwarf_info_build_ex(&mod, DWARF_INFO_RELOCATABLE, &imgs);
        if (rc == 0) {
            out->info = imgs.info;
            out->info_len = imgs.info_len;
            out->abbrev = imgs.abbrev;
            out->abbrev_len = imgs.abbrev_len;
            out->str = imgs.str;
            out->str_len = imgs.str_len;
            out->eh_frame = imgs.eh_frame;
            out->eh_frame_len = imgs.eh_frame_len;
            out->info_relocs = imgs.info_relocs;
            out->eh_frame_relocs = imgs.eh_frame_relocs;
            free(imgs.loc);
            free(imgs.loc_relocs.v);
        }
    } else {
        rc = dwarf_info_build(&mod, &out->info, &out->info_len,
                              &out->abbrev, &out->abbrev_len, &out->str,
                              &out->str_len, &out->eh_frame,
                              &out->eh_frame_len);
    }
    if (tblocks != NULL) {
        for (size_t i = 0u; i < nf; i++) {
            if (tblocks[i] != NULL) {
                free_lex_blocks(tblocks[i], cg->dfuncs[i].n_blocks);
            }
        }
        free(tblocks);
    }
    free(fi);
    if (rc != 0) {
        dwarf_sections_free(out);
        cg_failf(cg, "failed to build DWARF info/unwind sections");
        return 1;
    }
    return 0;
}

static void emit_branch_label(Cg *cg, RvCond cond, RvReg a, RvReg b,
                              RvLabel target) {
    switch (cond) {
        case RVC_BEQ: TRY(cg, rv_beq(cg->code, a, b, target)); break;
        case RVC_BNE: TRY(cg, rv_bne(cg->code, a, b, target)); break;
        case RVC_BLT: TRY(cg, rv_blt(cg->code, a, b, target)); break;
        case RVC_BGE: TRY(cg, rv_bge(cg->code, a, b, target)); break;
        case RVC_BLTU: TRY(cg, rv_bltu(cg->code, a, b, target)); break;
        case RVC_BGEU: TRY(cg, rv_bgeu(cg->code, a, b, target)); break;
    }
}

static RvCond invert_cond(RvCond c) {
    switch (c) {
        case RVC_BEQ: return RVC_BNE;
        case RVC_BNE: return RVC_BEQ;
        case RVC_BLT: return RVC_BGE;
        case RVC_BGE: return RVC_BLT;
        case RVC_BLTU: return RVC_BGEU;
        case RVC_BGEU: return RVC_BLTU;
    }
    return RVC_BNE;
}

/* Emit a conditional branch that can reach any label within JAL range by
 * using a short inverted branch over a JAL. */
static void emit_branch_far(Cg *cg, RvCond cond, RvReg a, RvReg b,
                            RvLabel target) {
    if (cg->failed) return;
    RvLabel skip = cg_new_label(cg);
    if (cg->failed) return;
    emit_branch_label(cg, invert_cond(cond), a, b, skip);
    TRY(cg, rv_jal(cg->code, RV_ZERO, target));
    if (cg->failed) return;
    if (rv_label_bind(cg->code, skip) != RV_OK) {
        cg_failf(cg, "failed to bind branch skip label");
    }
}

static void emit_jump_far(Cg *cg, RvLabel target) {
    TRY(cg, rv_jal(cg->code, RV_ZERO, target));
}

static void bind_label(Cg *cg, RvLabel l);

#define VIEW_FLAG_MUT 1u
#define VIEW_KIND_SHIFT 1u
#define VIEW_KIND_MASK 3u
#define VIEW_KIND_LOCAL 1u
#define VIEW_KIND_BOX 2u
#define VIEW_KIND_INHERIT 3u
#define VIEW_DESC_BYTES 32u
#define BOX_HEADER_BYTES 16u
#define BOX_CELL_MAGIC UINT64_C(0x4C4F5245424F5831)

static void emit_view_validate(Cg *cg, size_t oslot, size_t hslot,
                               int require_mut) {
    slot_load(cg, hslot, RV_T0);
    if (cg->failed) return;
    emit_branch_far(cg, RVC_BEQ, RV_T0, RV_ZERO, cg->trap_dangling_view);
    if (cg->failed) return;
    TRY(cg, rv_ld(cg->code, RV_T1, RV_T0, 16)); /* flags */
    if (require_mut) {
        TRY(cg, rv_andi(cg->code, RV_T2, RV_T1, 1));
        emit_branch_far(cg, RVC_BEQ, RV_T2, RV_ZERO, cg->trap_readonly_view);
        if (cg->failed) return;
    }
    TRY(cg, rv_ld(cg->code, RV_T2, RV_T0, 0));
    emit_branch_far(cg, RVC_BEQ, RV_T2, RV_ZERO, cg->trap_dangling_view);
    if (cg->failed) return;
    TRY(cg, rv_srli(cg->code, RV_T3, RV_T1, VIEW_KIND_SHIFT));
    TRY(cg, rv_andi(cg->code, RV_T3, RV_T3, VIEW_KIND_MASK));
    RvLabel local_chk = cg_new_label(cg);
    RvLabel box_chk = cg_new_label(cg);
    RvLabel done = cg_new_label(cg);
    if (cg->failed) return;
    emit_branch_far(cg, RVC_BEQ, RV_T3, (RvReg)0, done);
    /* compare kind constants using li and branches */
    TRY(cg, rv_li(cg->code, RV_T4, VIEW_KIND_LOCAL));
    emit_branch_far(cg, RVC_BEQ, RV_T3, RV_T4, local_chk);
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, RV_T4, VIEW_KIND_BOX));
    emit_branch_far(cg, RVC_BEQ, RV_T3, RV_T4, box_chk);
    if (cg->failed) return;
    emit_jump_far(cg, done);
    if (cg->failed) return;
    bind_label(cg, local_chk);
    TRY(cg, rv_ld(cg->code, RV_T2, RV_T0, 24));
    emit_branch_far(cg, RVC_BEQ, RV_T2, RV_ZERO, cg->trap_dangling_view);
    if (cg->failed) return;
    TRY(cg, rv_ld(cg->code, RV_T3, RV_T2, 0));
    emit_branch_far(cg, RVC_BEQ, RV_T3, RV_ZERO, cg->trap_dangling_view);
    if (cg->failed) return;
    /* frame base address is slot oslot (sp after frame allocation); a target
     * below the current sp is a dead stack frame. */
    int64_t spoff = 0;
    /* compute frame bottom from s0 minus frame slots: approximate with
     * address of lowest current slot plus 8. */
    TRY(cg, rv_mv(cg->code, RV_T4, RV_S0));
    if (spoff == 0) {
        int64_t off = -(int64_t)((oslot + 2u) * 8u);
        if (off >= -2048 && off <= 2047) {
            TRY(cg, rv_addi(cg->code, RV_T4, RV_S0, (int32_t)off));
        } else {
            TRY(cg, rv_li(cg->code, RV_T4, (uint64_t)off));
            TRY(cg, rv_add(cg->code, RV_T4, RV_S0, RV_T4));
        }
    }
    emit_branch_far(cg, RVC_BLTU, RV_T2, RV_T4, cg->trap_dangling_view);
    if (cg->failed) return;
    emit_jump_far(cg, done);
    if (cg->failed) return;
    bind_label(cg, box_chk);
    TRY(cg, rv_ld(cg->code, RV_T2, RV_T0, 24));
    emit_branch_far(cg, RVC_BEQ, RV_T2, RV_ZERO, cg->trap_dangling_view);
    if (cg->failed) return;
    TRY(cg, rv_ld(cg->code, RV_T2, RV_T2, 0)); /* magic */
    TRY(cg, rv_li(cg->code, RV_T3, BOX_CELL_MAGIC));
    TRY(cg, rv_xor(cg->code, RV_T2, RV_T2, RV_T3));
    emit_branch_far(cg, RVC_BNE, RV_T2, RV_ZERO, cg->trap_dangling_view);
    if (cg->failed) return;
    bind_label(cg, done);
}

static uint32_t enum_variant_prefix(const LangIrModule *mod, uint32_t etype,
                                    uint32_t variant) {
    uint32_t prefix = 0;
    const LangIrType *t = &mod->types[etype];
    for (uint32_t v = 0; v < variant && v < t->n_variants; v++) {
        prefix += t->variants[v].n_payload;
    }
    return prefix;
}

static uint32_t enum_total_payloads(const LangIrModule *mod,
                                    uint32_t etype) {
    uint32_t total = 0;
    const LangIrType *t = &mod->types[etype];
    for (uint32_t v = 0; v < t->n_variants; v++) total += t->variants[v].n_payload;
    return total;
}

static void emit_enum_mask_low(Cg *cg, RvReg r, unsigned bits) {
    if (bits >= 64u) return;
    if (bits == 1u) {
        TRY(cg, rv_andi(cg->code, r, r, 1));
    } else if (bits == 8u) {
        TRY(cg, rv_andi(cg->code, r, r, 0xff));
    } else if (bits == 16u) {
        TRY(cg, rv_li(cg->code, RV_T5, 0xffffu));
        TRY(cg, rv_and(cg->code, r, r, RV_T5));
    } else if (bits == 32u) {
        TRY(cg, rv_slli(cg->code, r, r, 32u));
        TRY(cg, rv_srli(cg->code, r, r, 32u));
    } else {
        uint64_t mask = (UINT64_C(1) << bits) - 1u;
        TRY(cg, rv_li(cg->code, RV_T5, mask));
        TRY(cg, rv_and(cg->code, r, r, RV_T5));
    }
}

static void emit_enum_decode_payload(Cg *cg, const LangIrModule *mod,
                                     uint32_t etype, uint32_t variant,
                                     uint32_t payload, RvReg r) {
    unsigned bits = lang_ir_enum_payload_width(mod, etype, variant, payload);
    if (bits == 0u) bits = 32u;
    if (lang_ir_enum_payload_signed(mod, etype, variant, payload)) {
        if (bits < 64u) {
            TRY(cg, rv_slli(cg->code, r, r, 64u - bits));
            TRY(cg, rv_srai(cg->code, r, r, 64u - bits));
        }
    } else {
        emit_enum_mask_low(cg, r, bits);
    }
}

static void emit_enum_niche_tag(Cg *cg, const LangIrModule *mod,
                                uint32_t etype, RvReg r) {
    int nullary = lang_ir_enum_niche_nullary(mod, etype);
    int payload = lang_ir_enum_niche_payload(mod, etype);
    RvLabel null_lbl = cg_new_label(cg);
    RvLabel done = cg_new_label(cg);
    if (cg->failed) return;
    emit_branch_far(cg, RVC_BEQ, r, RV_ZERO, null_lbl);
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, r, payload >= 0 ? (uint64_t)payload : 0u));
    emit_jump_far(cg, done);
    if (cg->failed) return;
    bind_label(cg, null_lbl);
    TRY(cg, rv_li(cg->code, r, nullary >= 0 ? (uint64_t)nullary : 0u));
    bind_label(cg, done);
}

static int cast_target_unsigned(uint32_t target_kind, uint32_t dst_type) {
    switch (target_kind) {
        case (uint32_t)LANG_TYPE_U8:
        case (uint32_t)LANG_TYPE_U16:
        case (uint32_t)LANG_TYPE_U32:
        case (uint32_t)LANG_TYPE_U64:
        case (uint32_t)LANG_TYPE_USIZE:
            return 1;
        case (uint32_t)LANG_TYPE_I8:
        case (uint32_t)LANG_TYPE_I16:
        case (uint32_t)LANG_TYPE_I32:
        case (uint32_t)LANG_TYPE_I64:
        case (uint32_t)LANG_TYPE_ISIZE:
            return 0;
        default:
            return dst_type == LIR_T_U32 || dst_type == LIR_T_U64;
    }
}

static void emit_f64_to_int(Cg *cg, int target_unsigned) {
    if (cg->failed) return;
    /* T0 holds raw f64 bits; result in T0. */
    TRY(cg, rv_fmv_d_x(cg->code, 0u, RV_T0));
    TRY(cg, rv_feq_d(cg->code, RV_T1, 0u, 0u));
    emit_branch_far(cg, RVC_BEQ, RV_T1, RV_ZERO, cg->trap_cast);
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, RV_T2, UINT64_C(0xc3e0000000000000)));
    TRY(cg, rv_fmv_d_x(cg->code, 1u, RV_T2)); /* -2^63 */
    TRY(cg, rv_flt_d(cg->code, RV_T1, 0u, 1u));
    emit_branch_far(cg, RVC_BNE, RV_T1, RV_ZERO, cg->trap_cast);
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, RV_T2, UINT64_C(0x43f0000000000000)));
    TRY(cg, rv_fmv_d_x(cg->code, 2u, RV_T2)); /* 2^64 */
    TRY(cg, rv_flt_d(cg->code, RV_T1, 0u, 2u));
    emit_branch_far(cg, RVC_BEQ, RV_T1, RV_ZERO, cg->trap_cast);
    if (cg->failed) return;
    if (target_unsigned) {
        TRY(cg, rv_fcvt_lu_d(cg->code, RV_T0, 0u));
        return;
    }
    TRY(cg, rv_li(cg->code, RV_T2, UINT64_C(0x43e0000000000000)));
    TRY(cg, rv_fmv_d_x(cg->code, 2u, RV_T2)); /* 2^63 */
    TRY(cg, rv_flt_d(cg->code, RV_T1, 0u, 2u));
    RvLabel out = cg_new_label(cg);
    if (cg->failed) return;
    emit_branch_far(cg, RVC_BEQ, RV_T1, RV_ZERO, out);
    if (cg->failed) return;
    TRY(cg, rv_fcvt_l_d(cg->code, RV_T0, 0u));
    RvLabel done = cg_new_label(cg);
    if (cg->failed) return;
    emit_jump_far(cg, done);
    if (cg->failed) return;
    bind_label(cg, out);
    TRY(cg, rv_li(cg->code, RV_T0, UINT64_C(0x8000000000000000)));
    bind_label(cg, done);
}

static void emit_f64_from_int(Cg *cg, int src_signed, int round_f32) {
    if (cg->failed) return;
    if (src_signed) {
        TRY(cg, rv_fcvt_d_l(cg->code, 0u, RV_T0));
    } else {
        TRY(cg, rv_fcvt_d_lu(cg->code, 0u, RV_T0));
    }
    if (round_f32) {
        TRY(cg, rv_fcvt_s_d(cg->code, 1u, 0u));
        TRY(cg, rv_fcvt_d_s(cg->code, 0u, 1u));
    }
    TRY(cg, rv_fmv_x_d(cg->code, RV_T0, 0u));
}

static void emit_f64_binop(Cg *cg, LangIrOp op, size_t lhs, size_t rhs) {
    slot_load(cg, lhs, RV_T0);
    slot_load(cg, rhs, RV_T1);
    if (cg->failed) return;
    TRY(cg, rv_fmv_d_x(cg->code, 0u, RV_T0));
    TRY(cg, rv_fmv_d_x(cg->code, 1u, RV_T1));
    if (op == LIR_ADD) TRY(cg, rv_fadd_d(cg->code, 0u, 0u, 1u));
    else if (op == LIR_SUB) TRY(cg, rv_fsub_d(cg->code, 0u, 0u, 1u));
    else if (op == LIR_MUL) TRY(cg, rv_fmul_d(cg->code, 0u, 0u, 1u));
    else TRY(cg, rv_fdiv_d(cg->code, 0u, 0u, 1u));
    TRY(cg, rv_fmv_x_d(cg->code, RV_T0, 0u));
    slot_store(cg, lhs, RV_T0);
}

static void emit_f64_compare(Cg *cg, LangIrOp op, size_t lhs, size_t rhs) {
    slot_load(cg, lhs, RV_T0);
    slot_load(cg, rhs, RV_T1);
    if (cg->failed) return;
    TRY(cg, rv_fmv_d_x(cg->code, 0u, RV_T0));
    TRY(cg, rv_fmv_d_x(cg->code, 1u, RV_T1));
    if (op == LIR_EQ) {
        TRY(cg, rv_feq_d(cg->code, RV_T0, 0u, 1u));
    } else if (op == LIR_NE) {
        TRY(cg, rv_feq_d(cg->code, RV_T0, 0u, 1u));
        TRY(cg, rv_xori(cg->code, RV_T0, RV_T0, 1));
    } else if (op == LIR_LT) {
        TRY(cg, rv_flt_d(cg->code, RV_T0, 0u, 1u));
    } else if (op == LIR_LE) {
        TRY(cg, rv_fle_d(cg->code, RV_T0, 0u, 1u));
    } else if (op == LIR_GT) {
        TRY(cg, rv_flt_d(cg->code, RV_T0, 1u, 0u));
    } else {
        TRY(cg, rv_fle_d(cg->code, RV_T0, 1u, 0u));
    }
    slot_store(cg, lhs, RV_T0);
}

static void canon32(Cg *cg, uint32_t type, RvReg r) {
    if (type == LIR_T_I32) {
        TRY(cg, rv_addiw(cg->code, r, r, 0));
    } else if (type == LIR_T_U32) {
        TRY(cg, rv_slli(cg->code, r, r, 32u));
        TRY(cg, rv_srli(cg->code, r, r, 32u));
    }
}

typedef struct IntTypes {
    int is64;
    int is_signed;
} IntTypes;

static IntTypes int_types(const LangIrModule *mod, uint32_t type) {
    IntTypes t;
    t.is64 = type == LIR_T_I64 || type == LIR_T_U64;
    t.is_signed = lang_ir_type_is_signed(mod, type);
    return t;
}

static void emit_int_cmp(Cg *cg, LangIrOp op, int is_signed, RvReg lhs,
                         RvReg rhs, RvReg dst) {
    switch (op) {
        case LIR_EQ:
            TRY(cg, rv_xor(cg->code, RV_T2, lhs, rhs));
            TRY(cg, rv_sltiu(cg->code, RV_T2, RV_T2, 1));
            break;
        case LIR_NE:
            TRY(cg, rv_xor(cg->code, RV_T2, lhs, rhs));
            TRY(cg, rv_sltu(cg->code, RV_T2, RV_ZERO, RV_T2));
            break;
        case LIR_LT:
            if (is_signed) TRY(cg, rv_slt(cg->code, RV_T2, lhs, rhs));
            else TRY(cg, rv_sltu(cg->code, RV_T2, lhs, rhs));
            break;
        case LIR_GT:
            if (is_signed) TRY(cg, rv_slt(cg->code, RV_T2, rhs, lhs));
            else TRY(cg, rv_sltu(cg->code, RV_T2, rhs, lhs));
            break;
        case LIR_LE:
            if (is_signed) TRY(cg, rv_slt(cg->code, RV_T2, rhs, lhs));
            else TRY(cg, rv_sltu(cg->code, RV_T2, rhs, lhs));
            TRY(cg, rv_xori(cg->code, RV_T2, RV_T2, 1));
            break;
        case LIR_GE:
            if (is_signed) TRY(cg, rv_slt(cg->code, RV_T2, lhs, rhs));
            else TRY(cg, rv_sltu(cg->code, RV_T2, lhs, rhs));
            TRY(cg, rv_xori(cg->code, RV_T2, RV_T2, 1));
            break;
        default:
            cg_failf(cg, "unsupported comparison opcode");
            return;
    }
    TRY(cg, rv_mv(cg->code, dst, RV_T2));
}

static void emit_cast(Cg *cg, const LangIrModule *mod, const LangIrInstr *in,
                      uint32_t src_type, RvReg r) {
    uint32_t dst_type = in->type;
    uint32_t target_kind = in->a;
    int unchecked = (in->b & LANG_IR_CAST_UNCHECKED) != 0u;
    LangTypeKind src_kind = lang_ir_cast_kind(mod, src_type, in->b);
    LangTypeKind dst_kind = lang_ir_cast_kind(mod, dst_type, target_kind);
    int src_is_f64 = src_type == LIR_T_F64;
    int dst_is_f64 = dst_type == LIR_T_F64;
    int target_unsigned = cast_target_unsigned(target_kind, dst_type);
    (void)r;
    if (!src_is_f64 && !dst_is_f64 &&
        lang_type_kind_is_integer(src_kind) &&
        lang_type_kind_is_integer(dst_kind) && !unchecked &&
        !lang_integer_cast_lossless(src_kind, dst_kind)) {
        int src_signed = lang_type_kind_is_signed_integer(src_kind);
        int dst_signed = 0;
        int64_t min_s = 0;
        uint64_t max_u = 0;
        lang_type_kind_int_bounds(dst_kind, &min_s, &max_u, &dst_signed);
        if (src_signed) {
            if (!dst_signed) {
                emit_branch_far(cg, RVC_BLT, RV_T0, RV_ZERO, cg->trap_cast);
                if (cg->failed) return;
                if (max_u != UINT64_MAX && max_u <= (uint64_t)INT64_MAX) {
                    TRY(cg, rv_li(cg->code, RV_T1, max_u));
                    TRY(cg, rv_sltu(cg->code, RV_T2, RV_T1, RV_T0));
                    emit_branch_far(cg, RVC_BNE, RV_T2, RV_ZERO,
                                    cg->trap_cast);
                    if (cg->failed) return;
                }
            } else {
                TRY(cg, rv_li(cg->code, RV_T1, (uint64_t)min_s));
                emit_branch_far(cg, RVC_BLT, RV_T0, RV_T1, cg->trap_cast);
                if (cg->failed) return;
                if (max_u != (uint64_t)INT64_MAX) {
                    TRY(cg, rv_li(cg->code, RV_T1, max_u));
                    TRY(cg, rv_slt(cg->code, RV_T2, RV_T1, RV_T0));
                    emit_branch_far(cg, RVC_BNE, RV_T2, RV_ZERO,
                                    cg->trap_cast);
                    if (cg->failed) return;
                }
            }
        } else if (max_u != UINT64_MAX) {
            TRY(cg, rv_li(cg->code, RV_T1, max_u));
            TRY(cg, rv_sltu(cg->code, RV_T2, RV_T1, RV_T0));
            emit_branch_far(cg, RVC_BNE, RV_T2, RV_ZERO, cg->trap_cast);
            if (cg->failed) return;
        }
    }
    if (target_kind == (uint32_t)LANG_TYPE_F32 && dst_is_f64) {
        if (src_is_f64) {
            TRY(cg, rv_fmv_d_x(cg->code, 0u, RV_T0));
            TRY(cg, rv_fcvt_s_d(cg->code, 1u, 0u));
            TRY(cg, rv_fcvt_d_s(cg->code, 0u, 1u));
            TRY(cg, rv_fmv_x_d(cg->code, RV_T0, 0u));
        } else {
            int src_signed = lang_ir_type_is_signed(mod, src_type);
            emit_f64_from_int(cg, src_signed, 1);
        }
        return;
    }
    if (dst_is_f64) {
        if (src_is_f64) return;
        int src_signed = src_type != LIR_T_BOOL &&
                         lang_ir_type_is_signed(mod, src_type);
        emit_f64_from_int(cg, src_signed, 0);
        return;
    }
    if (src_is_f64) {
        if (dst_type == LIR_T_BOOL) {
            TRY(cg, rv_fmv_d_x(cg->code, 0u, RV_T0));
            TRY(cg, rv_feq_d(cg->code, RV_T2, 0u, 0u)); /* ordered */
            TRY(cg, rv_fmv_d_x(cg->code, 1u, RV_ZERO));
            TRY(cg, rv_feq_d(cg->code, RV_T1, 0u, 1u));
            TRY(cg, rv_xori(cg->code, RV_T1, RV_T1, 1));
            TRY(cg, rv_and(cg->code, RV_T0, RV_T1, RV_T2));
            return;
        }
        emit_f64_to_int(cg, target_unsigned);
        if (cg->failed) return;
        if (target_kind == (uint32_t)LANG_TYPE_U8 ||
            target_kind == (uint32_t)LANG_TYPE_U16 ||
            target_kind == (uint32_t)LANG_TYPE_I8 ||
            target_kind == (uint32_t)LANG_TYPE_I16) {
            if (target_kind == (uint32_t)LANG_TYPE_U8) {
                TRY(cg, rv_andi(cg->code, RV_T0, RV_T0, 0xff));
            } else if (target_kind == (uint32_t)LANG_TYPE_U16) {
                TRY(cg, rv_li(cg->code, RV_T1, 0xffffu));
                TRY(cg, rv_and(cg->code, RV_T0, RV_T0, RV_T1));
            } else if (target_kind == (uint32_t)LANG_TYPE_I8) {
                TRY(cg, rv_slli(cg->code, RV_T0, RV_T0, 56u));
                TRY(cg, rv_srai(cg->code, RV_T0, RV_T0, 56u));
            } else {
                TRY(cg, rv_slli(cg->code, RV_T0, RV_T0, 48u));
                TRY(cg, rv_srai(cg->code, RV_T0, RV_T0, 48u));
            }
            return;
        }
    }
    if (target_kind == (uint32_t)LANG_TYPE_U8) {
        TRY(cg, rv_andi(cg->code, RV_T0, RV_T0, 0xff));
        return;
    }
    if (target_kind == (uint32_t)LANG_TYPE_U16) {
        TRY(cg, rv_li(cg->code, RV_T1, 0xffffu));
        TRY(cg, rv_and(cg->code, RV_T0, RV_T0, RV_T1));
        return;
    }
    if (target_kind == (uint32_t)LANG_TYPE_I8) {
        TRY(cg, rv_slli(cg->code, RV_T0, RV_T0, 56u));
        TRY(cg, rv_srai(cg->code, RV_T0, RV_T0, 56u));
        return;
    }
    if (target_kind == (uint32_t)LANG_TYPE_I16) {
        TRY(cg, rv_slli(cg->code, RV_T0, RV_T0, 48u));
        TRY(cg, rv_srai(cg->code, RV_T0, RV_T0, 48u));
        return;
    }
    if (src_type == dst_type) return;
    if (dst_type == LIR_T_BOOL) {
        TRY(cg, rv_sltu(cg->code, RV_T0, RV_ZERO, RV_T0));
    } else if (dst_type == LIR_T_I32) {
        TRY(cg, rv_addiw(cg->code, RV_T0, RV_T0, 0));
    } else if (dst_type == LIR_T_U32) {
        TRY(cg, rv_slli(cg->code, RV_T0, RV_T0, 32u));
        TRY(cg, rv_srli(cg->code, RV_T0, RV_T0, 32u));
    }
}

static void emit_int_binop(FnGen *g, const LangIrInstr *in, RvReg lhs,
                           RvReg rhs, RvReg dst) {
    Cg *cg = g->cg;
    const LangIrModule *mod = g->mod;
    LangIrOp op = in->op;
    IntTypes it = int_types(mod, in->type);
    int is64 = it.is64;
    int is_signed = it.is_signed;
    RvReg t0 = lhs;
    RvReg t1 = rhs;
    if (cg->shared_runtime) {
        const char *rt = NULL;
        if (is_signed && op == LIR_ADD) rt = is64 ? "lang_rt_add_i64" : "lang_rt_add_i32";
        else if (is_signed && op == LIR_SUB) rt = is64 ? "lang_rt_sub_i64" : "lang_rt_sub_i32";
        else if (is_signed && op == LIR_MUL) rt = is64 ? "lang_rt_mul_i64" : "lang_rt_mul_i32";
        else if (op == LIR_DIV) rt = is_signed ? (is64 ? "lang_rt_div_i64" : "lang_rt_div_i32")
                                                : (is64 ? "lang_rt_div_u64" : "lang_rt_div_u32");
        else if (op == LIR_MOD) rt = is_signed ? (is64 ? "lang_rt_mod_i64" : "lang_rt_mod_i32")
                                                : (is64 ? "lang_rt_mod_u64" : "lang_rt_mod_u32");
        if (rt != NULL) {
            TRY(cg, rv_mv(cg->code, RV_A0, t0));
            TRY(cg, rv_mv(cg->code, RV_A1, t1));
            TRY(cg, rv_jal_symbol(cg->code, RV_RA, rt, 0));
            TRY(cg, rv_mv(cg->code, dst, RV_A0));
            if (!is64) canon32(cg, in->type, dst);
            return;
        }
    }
    switch (op) {
        case LIR_ADD:
            if (is_signed) {
                if (is64) {
                    TRY(cg, rv_add(cg->code, RV_T2, t0, t1));
                    TRY(cg, rv_xor(cg->code, RV_T3, t0, RV_T2));
                    TRY(cg, rv_xor(cg->code, RV_T4, t1, RV_T2));
                    TRY(cg, rv_and(cg->code, RV_T3, RV_T3, RV_T4));
                    emit_branch_far(cg, RVC_BLT, RV_T3, RV_ZERO,
                                    cg->trap_r0002);
                    if (cg->failed) return;
                    TRY(cg, rv_mv(cg->code, dst, RV_T2));
                } else {
                    TRY(cg, rv_add(cg->code, RV_T2, t0, t1));
                    TRY(cg, rv_addiw(cg->code, RV_T3, RV_T2, 0));
                    emit_branch_far(cg, RVC_BNE, RV_T2, RV_T3,
                                    cg->trap_r0002);
                    if (cg->failed) return;
                    TRY(cg, rv_mv(cg->code, dst, RV_T3));
                }
            } else if (is64) {
                TRY(cg, rv_add(cg->code, RV_T2, t0, t1));
                TRY(cg, rv_sltu(cg->code, RV_T3, RV_T2, t0));
                emit_branch_far(cg, RVC_BNE, RV_T3, RV_ZERO,
                                cg->trap_r0002);
                if (cg->failed) return;
                TRY(cg, rv_mv(cg->code, dst, RV_T2));
            } else {
                TRY(cg, rv_add(cg->code, RV_T2, t0, t1));
                TRY(cg, rv_li(cg->code, RV_T3, UINT64_C(0xffffffff)));
                TRY(cg, rv_sltu(cg->code, RV_T4, RV_T3, RV_T2));
                emit_branch_far(cg, RVC_BNE, RV_T4, RV_ZERO,
                                cg->trap_r0002);
                if (cg->failed) return;
                TRY(cg, rv_mv(cg->code, dst, RV_T2));
            }
            break;
        case LIR_SUB:
            if (is_signed) {
                if (is64) {
                    TRY(cg, rv_sub(cg->code, RV_T2, t0, t1));
                    TRY(cg, rv_xor(cg->code, RV_T3, t0, t1));
                    TRY(cg, rv_xor(cg->code, RV_T4, t0, RV_T2));
                    TRY(cg, rv_and(cg->code, RV_T3, RV_T3, RV_T4));
                    emit_branch_far(cg, RVC_BLT, RV_T3, RV_ZERO,
                                    cg->trap_r0002);
                    if (cg->failed) return;
                    TRY(cg, rv_mv(cg->code, dst, RV_T2));
                } else {
                    TRY(cg, rv_sub(cg->code, RV_T2, t0, t1));
                    TRY(cg, rv_addiw(cg->code, RV_T3, RV_T2, 0));
                    emit_branch_far(cg, RVC_BNE, RV_T2, RV_T3,
                                    cg->trap_r0002);
                    if (cg->failed) return;
                    TRY(cg, rv_mv(cg->code, dst, RV_T3));
                }
            } else {
                emit_branch_far(cg, RVC_BLTU, t0, t1, cg->trap_r0002);
                if (cg->failed) return;
                TRY(cg, rv_sub(cg->code, dst, t0, t1));
                if (!is64) canon32(cg, in->type, dst);
            }
            break;
        case LIR_MUL:
            if (is_signed && is64) {
                TRY(cg, rv_mv(cg->code, RV_A0, t0));
                TRY(cg, rv_mv(cg->code, RV_A1, t1));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                      rt_sym(cg, "__lang_rt_mul_i64_checked", "lang_rv_mul_i64_checked"), 0));
                emit_branch_far(cg, RVC_BNE, RV_A1, RV_ZERO,
                                cg->trap_r0002);
                if (cg->failed) return;
                TRY(cg, rv_mv(cg->code, dst, RV_A0));
            } else if (is_signed) {
                TRY(cg, rv_mv(cg->code, RV_A0, t0));
                TRY(cg, rv_mv(cg->code, RV_A1, t1));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                      rt_sym(cg, "__lang_rt_mul128", "lang_rv_mul128"), 0));
                TRY(cg, rv_addiw(cg->code, RV_T3, RV_A0, 0));
                emit_branch_far(cg, RVC_BNE, RV_A0, RV_T3,
                                cg->trap_r0002);
                if (cg->failed) return;
                TRY(cg, rv_mv(cg->code, dst, RV_T3));
            } else {
                TRY(cg, rv_mv(cg->code, RV_A0, t0));
                TRY(cg, rv_mv(cg->code, RV_A1, t1));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                      rt_sym(cg, "__lang_rt_mul128", "lang_rv_mul128"), 0));
                emit_branch_far(cg, RVC_BNE, RV_A1, RV_ZERO,
                                cg->trap_r0002);
                if (cg->failed) return;
                if (!is64) {
                    TRY(cg, rv_li(cg->code, RV_T3,
                                  UINT64_C(0xffffffff)));
                    TRY(cg, rv_sltu(cg->code, RV_T4, RV_T3, RV_A0));
                    emit_branch_far(cg, RVC_BNE, RV_T4, RV_ZERO,
                                    cg->trap_r0002);
                    if (cg->failed) return;
                }
                TRY(cg, rv_mv(cg->code, dst, RV_A0));
            }
            break;
        case LIR_DIV:
        case LIR_MOD: {
            emit_branch_far(cg, RVC_BEQ, t1, RV_ZERO, cg->trap_r0003);
            if (cg->failed) return;
            if (is_signed) {
                uint64_t min_const = is64
                    ? UINT64_C(0x8000000000000000)
                    : UINT64_C(0xffffffff80000000);
                TRY(cg, rv_li(cg->code, RV_T2, min_const));
                RvLabel not_min = cg_new_label(cg);
                if (cg->failed) return;
                emit_branch_far(cg, RVC_BNE, t0, RV_T2, not_min);
                if (cg->failed) return;
                TRY(cg, rv_li(cg->code, RV_T3, UINT64_MAX));
                emit_branch_far(cg, RVC_BEQ, t1, RV_T3, cg->trap_r0002);
                if (cg->failed) return;
                if (rv_label_bind(cg->code, not_min) != RV_OK) {
                    cg_failf(cg, "failed to bind division overflow label");
                    return;
                }
                TRY(cg, rv_mv(cg->code, RV_A0, t0));
                TRY(cg, rv_mv(cg->code, RV_A1, t1));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                      rt_sym(cg, "__lang_rt_sdivmod", "lang_rv_sdivmod"), 0));
            } else {
                TRY(cg, rv_mv(cg->code, RV_A0, t0));
                TRY(cg, rv_mv(cg->code, RV_A1, t1));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                      rt_sym(cg, "__lang_rt_udivmod", "lang_rv_udivmod"), 0));
            }
            TRY(cg, rv_mv(cg->code, dst, op == LIR_DIV ? RV_A0 : RV_A1));
            if (!is64) canon32(cg, in->type, dst);
            break;
        }
        case LIR_BITAND:
            TRY(cg, rv_and(cg->code, dst, t0, t1));
            if (!is64) canon32(cg, in->type, dst);
            break;
        case LIR_BITOR:
            TRY(cg, rv_or(cg->code, dst, t0, t1));
            if (!is64) canon32(cg, in->type, dst);
            break;
        case LIR_BITXOR:
            TRY(cg, rv_xor(cg->code, dst, t0, t1));
            if (!is64) canon32(cg, in->type, dst);
            break;
        case LIR_SHL:
        case LIR_SHR: {
            int bits = is64 ? 64 : 32;
            if (is_signed) {
                emit_branch_far(cg, RVC_BLT, t1, RV_ZERO,
                                cg->trap_r0002);
                if (cg->failed) return;
            }
            TRY(cg, rv_sltiu(cg->code, RV_T2, t1, bits));
            emit_branch_far(cg, RVC_BEQ, RV_T2, RV_ZERO, cg->trap_r0002);
            if (cg->failed) return;
            if (op == LIR_SHL) {
                TRY(cg, rv_sll(cg->code, dst, t0, t1));
            } else if (is_signed) {
                TRY(cg, rv_sra(cg->code, dst, t0, t1));
            } else {
                TRY(cg, rv_srl(cg->code, dst, t0, t1));
            }
            if (!is64) canon32(cg, in->type, dst);
            break;
        }
        default:
            cg_failf(cg, "unsupported integer binary operation");
            return;
    }
}

static void emit_builtin_call(FnGen *g, const LangIrInstr *in, size_t d) {
    Cg *cg = g->cg;
    size_t argc = in->b;
    size_t base = d - argc;
    size_t oslot = g->fn->n_locals;
    unsigned b = in->a;
    switch (b) {
        case LIR_B_PRINT_STR:
        case LIR_B_EPRINT_STR: {
            slot_load(cg, oslot + base, RV_T0);
            if (cg->failed) return;
            if (cg->shared_runtime) {
                TRY(cg, rv_ld(cg->code, RV_A0, RV_T0, 0));
                TRY(cg, rv_ld(cg->code, RV_A1, RV_T0, 8));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                    b == LIR_B_PRINT_STR ? "lang_rt_print_str"
                                         : "lang_rt_eprint_str", 0));
            } else {
                TRY(cg, rv_ld(cg->code, RV_A1, RV_T0, 0));
                TRY(cg, rv_ld(cg->code, RV_A2, RV_T0, 8));
                TRY(cg, rv_li(cg->code, RV_A0,
                              b == LIR_B_PRINT_STR ? 1u : 2u));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                    rt_sym(cg, "__lang_rt_write", "lang_rv_write"), 0));
            }
            break;
        }
        case LIR_B_PRINT_NL:
        case LIR_B_EPRINT_NL: {
            if (cg->shared_runtime) {
                const char *sym = b == LIR_B_PRINT_NL ? "lang_rt_print_nl"
                                                      : "lang_rt_eprint_nl";
                TRY(cg, rv_jal_symbol(cg->code, RV_RA, sym, 0));
                break;
            }
            const char *sym = "lang_lit_nl";
            materialize_symbol(cg, RV_A1, sym);
            if (cg->failed) return;
            TRY(cg, rv_li(cg->code, RV_A0,
                          b == LIR_B_PRINT_NL ? 1u : 2u));
            TRY(cg, rv_li(cg->code, RV_A2, 1u));
            TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                  "__lang_rt_write", 0));
            break;
        }
        case LIR_B_PRINT_I32:
        case LIR_B_PRINT_I64:
        case LIR_B_PRINT_U32:
        case LIR_B_PRINT_U64:
        case LIR_B_PRINT_BOOL: {
            slot_load(cg, oslot + base, RV_A0);
            if (cg->failed) return;
            if (cg->shared_runtime) {
                const char *sym = "lang_rt_print_u64";
                if (b == LIR_B_PRINT_I32) sym = "lang_rt_print_i32";
                else if (b == LIR_B_PRINT_I64) sym = "lang_rt_print_i64";
                else if (b == LIR_B_PRINT_U32) sym = "lang_rt_print_u32";
                else if (b == LIR_B_PRINT_BOOL) sym = "lang_rt_print_bool";
                TRY(cg, rv_jal_symbol(cg->code, RV_RA, sym, 0));
            } else {
                const char *sym = "__lang_rt_print_u64";
                if (b == LIR_B_PRINT_I32) sym = "__lang_rt_print_i32";
                else if (b == LIR_B_PRINT_I64) sym = "__lang_rt_print_i64";
                else if (b == LIR_B_PRINT_U32) sym = "__lang_rt_print_u32";
                else if (b == LIR_B_PRINT_BOOL) sym = "__lang_rt_print_bool";
                TRY(cg, rv_jal_symbol(cg->code, RV_RA, sym, 0));
            }
            break;
        }
        case LIR_B_ASSERT:
            slot_load(cg, oslot + base, RV_T0);
            if (cg->failed) return;
            if (cg->shared_runtime) {
                TRY(cg, rv_mv(cg->code, RV_A0, RV_T0));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA, "lang_rt_assert", 0));
            } else {
                emit_branch_far(cg, RVC_BEQ, RV_T0, RV_ZERO,
                                cg->trap_assert);
            }
            break;
        case LIR_B_CONTRACT:
            slot_load(cg, oslot + base, RV_T0);
            if (cg->failed) return;
            emit_branch_far(cg, RVC_BEQ, RV_T0, RV_ZERO, cg->trap_contract);
            break;
        case LIR_B_STR_LEN:
            slot_load(cg, oslot + base, RV_T0);
            if (cg->failed) return;
            if (cg->shared_runtime) {
                TRY(cg, rv_ld(cg->code, RV_A0, RV_T0, 0));
                TRY(cg, rv_ld(cg->code, RV_A1, RV_T0, 8));
                TRY(cg, rv_jal_symbol(cg->code, RV_RA, "lang_rt_str_len", 0));
                TRY(cg, rv_mv(cg->code, RV_T1, RV_A0));
            } else {
                TRY(cg, rv_ld(cg->code, RV_T1, RV_T0, 8));
            }
            TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, 32u));
            TRY(cg, rv_srli(cg->code, RV_T1, RV_T1, 32u));
            slot_store(cg, oslot + base, RV_T1);
            break;
        case LIR_B_STR_CONCAT:
            slot_load(cg, oslot + base, RV_A0);
            slot_load(cg, oslot + base + 1u, RV_A1);
            if (cg->failed) return;
            TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                  "__lang_rt_str_concat", 0));
            slot_store(cg, oslot + base, RV_A0);
            break;
        case LIR_B_OS_EXIT:
            slot_load(cg, oslot + base, RV_A0);
            if (cg->failed) return;
            TRY(cg, rv_li(cg->code, RV_A7, 94u));
            TRY(cg, rv_ecall(cg->code));
            TRY(cg, rv_ebreak(cg->code));
            break;
        default:
            cg_failf(cg, "unsupported builtin in direct riscv64 backend");
            return;
    }
}

static void emit_epilogue(Cg *cg) {
    TRY(cg, rv_mv(cg->code, RV_SP, RV_S0));
    TRY(cg, rv_ld(cg->code, RV_RA, RV_SP, 8));
    TRY(cg, rv_ld(cg->code, RV_S0, RV_SP, 0));
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 16));
    TRY(cg, rv_ret(cg->code));
}

static size_t emit_extern_call_args(Cg *cg, const LangIrModule *mod,
                                    const LangIrFunction *callee,
                                    size_t oslot, size_t base) {
    (void)mod;
#define TRYV(c, expr) do { int _r = (expr); if (_r != RV_OK) { cg_failf((c), "%s failed", #expr); return extra; } } while (0)
    size_t extra = 0;
    size_t int_i = 0, fp_i = 0, stack_bytes = 0;
    for (size_t k = 0; k < callee->n_params; k++) {
        uint32_t pt = callee->param_types[k];
        if (pt == LIR_T_F64) {
            if (fp_i < 8u) fp_i++;
            else stack_bytes += 8u;
        } else if (pt == LIR_T_STR) {
            if (int_i + 2u <= 8u) int_i += 2u;
            else stack_bytes += 16u;
        } else {
            if (int_i < 8u) int_i++;
            else stack_bytes += 8u;
        }
    }
    extra = (stack_bytes + 15u) & ~(size_t)15u;
    if (extra > 0u) {
        TRYV(cg, rv_li(cg->code, RV_T0, (uint64_t)extra));
        TRYV(cg, rv_sub(cg->code, RV_SP, RV_SP, RV_T0));
    }
    int_i = 0;
    fp_i = 0;
    stack_bytes = 0;
    for (size_t k = 0; k < callee->n_params; k++) {
        uint32_t pt = callee->param_types[k];
        size_t slot = oslot + base + k;
        if (pt == LIR_T_F64) {
            if (fp_i < 8u) {
                slot_load(cg, slot, RV_T0);
                if (cg->failed) return extra;
                TRYV(cg, rv_fmv_d_x(cg->code, (unsigned)(10u + fp_i), RV_T0));
                fp_i++;
            } else {
                slot_load(cg, slot, RV_T0);
                if (cg->failed) return extra;
                emit_st_off(cg, RV_T0, RV_SP, (int64_t)stack_bytes);
                stack_bytes += 8u;
            }
        } else if (pt == LIR_T_STR) {
            if (int_i + 2u <= 8u) {
                slot_load(cg, slot, RV_T0);
                if (cg->failed) return extra;
                TRYV(cg, rv_ld(cg->code, (RvReg)(RV_A0 + (int)int_i), RV_T0, 0));
                TRYV(cg, rv_ld(cg->code, (RvReg)(RV_A0 + (int)int_i + 1),
                              RV_T0, 8));
                int_i += 2u;
            } else {
                slot_load(cg, slot, RV_T0);
                if (cg->failed) return extra;
                emit_ld_off(cg, RV_T1, RV_T0, 0);
                if (cg->failed) return extra;
                emit_st_off(cg, RV_T1, RV_SP, (int64_t)stack_bytes);
                emit_ld_off(cg, RV_T1, RV_T0, 8);
                if (cg->failed) return extra;
                emit_st_off(cg, RV_T1, RV_SP, (int64_t)(stack_bytes + 8u));
                stack_bytes += 16u;
            }
        } else {
            if (int_i < 8u) {
                slot_load(cg, slot, (RvReg)(RV_A0 + (int)int_i));
                if (cg->failed) return extra;
                int_i++;
            } else {
                slot_load(cg, slot, RV_T0);
                if (cg->failed) return extra;
                emit_st_off(cg, RV_T0, RV_SP, (int64_t)stack_bytes);
                stack_bytes += 8u;
            }
        }
    }
    return extra;
#undef TRYV
}

static void emit_function(Cg *cg, const LangIrModule *mod, size_t fi,
                          const FnAnalysis *an) {
    const LangIrFunction *fn = &mod->funcs[fi];
    FnGen g;
    memset(&g, 0, sizeof(g));
    g.cg = cg;
    g.mod = mod;
    g.fn = fn;
    g.an = an;
    char sym[160];
    fn_symbol_name(mod, fi, sym, sizeof(sym));
    cg->cur_fn = fn->name;
    cg->cur_pos = SIZE_MAX;
    size_t func_start = rv_code_size(cg->code);
    if (fsym_add(cg, sym, func_start) < 0) return;
    size_t sym_idx = cg->n_fsyms - 1u;
    if (rv_asm_symbol(cg->code, sym) != RV_OK) {
        cg_failf(cg, "failed to emit assembly symbol");
        return;
    }
    if (fn->n_labels > 0u) {
        g.labels = (RvLabel *)calloc(fn->n_labels, sizeof(RvLabel));
        if (g.labels == NULL) {
            cg_failf(cg, "out of memory allocating function labels");
            return;
        }
        g.label_cap = fn->n_labels;
        for (uint32_t l = 0; l < fn->n_labels; l++) {
            if (rv_label_new(cg->code, &g.labels[l]) != RV_OK) {
                cg_failf(cg, "out of memory allocating function labels");
                free(g.labels);
                return;
            }
        }
    }
    size_t nslots = fn->n_locals + an->max_depth;
    if (nslots > (SIZE_MAX / 8u)) {
        cg_failf(cg, "function frame size overflows");
        free(g.labels);
        return;
    }
    size_t frame = nslots * 8u;
    if (frame % 16u != 0u) frame += 16u - (frame % 16u);
    /* Prologue: save ra/s0, establish s0, allocate 16-byte aligned frame. */
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, -16));
    TRY(cg, rv_sd(cg->code, RV_RA, RV_SP, 8));
    TRY(cg, rv_sd(cg->code, RV_S0, RV_SP, 0));
    TRY(cg, rv_mv(cg->code, RV_S0, RV_SP));
    if (frame > 0u) {
        TRY(cg, rv_li(cg->code, RV_T6, (uint64_t)frame));
        TRY(cg, rv_sub(cg->code, RV_SP, RV_SP, RV_T6));
    }
    size_t body_off = rv_code_size(cg->code);
    for (size_t k = 0; k < fn->n_params; k++) {
        if (k < 8u) {
            slot_store(cg, k, (RvReg)(RV_A0 + (int)k));
        } else {
            emit_ld_off(cg, RV_T0, RV_S0, 16 + (int64_t)(8u * (k - 8u)));
            if (cg->failed) break;
            slot_store(cg, k, RV_T0);
        }
        if (cg->failed) break;
    }
    size_t oslot = fn->n_locals;
    for (size_t i = 0; i < fn->n_instrs && !cg->failed; i++) {
        if (an->depth[i] == SIZE_MAX) continue;
        const LangIrInstr *in = &fn->instrs[i];
        size_t d = an->depth[i];
        cg->cur_pos = i;
        size_t line_off = rv_code_size(cg->code);
        switch (in->op) {
            case LIR_NOP:
                break;
            case LIR_LABEL:
                if (in->a >= fn->n_labels ||
                    rv_label_bind(cg->code, g.labels[in->a]) != RV_OK) {
                    cg_failf(cg, "failed to bind label L%u",
                             (unsigned)in->a);
                }
                break;
            case LIR_PUSH_I32:
                TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)in->i64));
                TRY(cg, rv_addiw(cg->code, RV_T0, RV_T0, 0));
                slot_store(cg, oslot + d, RV_T0);
                break;
            case LIR_PUSH_I64:
                TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)in->i64));
                slot_store(cg, oslot + d, RV_T0);
                break;
            case LIR_PUSH_U32:
                TRY(cg, rv_li(cg->code, RV_T0,
                              (uint64_t)(uint32_t)in->u64));
                slot_store(cg, oslot + d, RV_T0);
                break;
            case LIR_PUSH_U64:
                TRY(cg, rv_li(cg->code, RV_T0, in->u64));
                slot_store(cg, oslot + d, RV_T0);
                break;
            case LIR_PUSH_BOOL:
                TRY(cg, rv_li(cg->code, RV_T0, in->u64 != 0u ? 1u : 0u));
                slot_store(cg, oslot + d, RV_T0);
                break;
            case LIR_PUSH_F64: {
                uint64_t bits = 0;
                memcpy(&bits, &in->f64, sizeof(bits));
                TRY(cg, rv_li(cg->code, RV_T0, bits));
                slot_store(cg, oslot + d, RV_T0);
                break;
            }
            case LIR_PUSH_STR: {
                char nm[64];
                (void)snprintf(nm, sizeof(nm), "lang_str_desc_%u",
                               (unsigned)in->a);
                materialize_symbol(cg, RV_T0, nm);
                if (cg->failed) break;
                slot_store(cg, oslot + d, RV_T0);
                break;
            }
            case LIR_FN_ADDR: {
                if (in->a >= mod->n_funcs) {
                    cg_failf(cg, "function index out of range");
                    break;
                }
                char nm[160];
                fn_symbol_name(mod, in->a, nm, sizeof(nm));
                materialize_symbol(cg, RV_T0, nm);
                if (cg->failed) break;
                slot_store(cg, oslot + d, RV_T0);
                break;
            }
            case LIR_LOAD_LOCAL:
                slot_load(cg, in->a, RV_T0);
                if (cg->failed) break;
                slot_store(cg, oslot + d, RV_T0);
                break;
            case LIR_STORE_LOCAL:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                slot_store(cg, in->a, RV_T0);
                break;
            case LIR_LOAD_GLOBAL: {
                char nm[64];
                (void)snprintf(nm, sizeof(nm), "lang_global_%u",
                               (unsigned)in->a);
                materialize_symbol(cg, RV_T0, nm);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                slot_store(cg, oslot + d, RV_T0);
                break;
            }
            case LIR_STORE_GLOBAL: {
                char nm[64];
                (void)snprintf(nm, sizeof(nm), "lang_global_%u",
                               (unsigned)in->a);
                slot_load(cg, oslot + d - 1u, RV_T1);
                if (cg->failed) break;
                materialize_symbol(cg, RV_T0, nm);
                if (cg->failed) break;
                TRY(cg, rv_sd(cg->code, RV_T1, RV_T0, 0));
                break;
            }
            case LIR_STR_LEN:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                if (cg->shared_runtime) {
                    TRY(cg, rv_ld(cg->code, RV_A0, RV_T0, 0));
                    TRY(cg, rv_ld(cg->code, RV_A1, RV_T0, 8));
                    TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                          "lang_rt_str_len", 0));
                    TRY(cg, rv_mv(cg->code, RV_T1, RV_A0));
                } else {
                    TRY(cg, rv_ld(cg->code, RV_T1, RV_T0, 8));
                }
                TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, 32u));
                TRY(cg, rv_srli(cg->code, RV_T1, RV_T1, 32u));
                slot_store(cg, oslot + d - 1u, RV_T1);
                break;
            case LIR_STR_GET:
                slot_load(cg, oslot + d - 2u, RV_T0);
                slot_load(cg, oslot + d - 1u, RV_T1);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T2, RV_T0, 8));
                emit_branch_far(cg, RVC_BGEU, RV_T1, RV_T2,
                                cg->trap_r0001);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                TRY(cg, rv_add(cg->code, RV_T0, RV_T0, RV_T1));
                TRY(cg, rv_lbu(cg->code, RV_T0, RV_T0, 0));
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            case LIR_ARRAY_NEW: {
                uint32_t count = in->a;
                LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
                uint64_t words = lang_ir_native_array_words(mod, in->type,
                                                            count);
                uint64_t bytes = 8u * (words == 0u ? 1u : words);
                TRY(cg, rv_li(cg->code, RV_A0, bytes));
                emit_rt_alloc_call(cg);
                if (cg->failed) break;
                TRY(cg, rv_mv(cg->code, RV_T2, RV_A0));
                for (uint32_t k = 0; k < count; k++) {
                    slot_load(cg, oslot + d - (size_t)count + (size_t)k,
                              RV_T0);
                    if (cg->failed) break;
                    LangIrNativeSlot cell = array_cell(elem, k);
                    emit_st_cell(cg, cell, RV_T0, RV_T2, 0);
                    if (cg->failed) break;
                }
                if (cg->failed) break;
                slot_store(cg, oslot + d - (size_t)count, RV_T2);
                break;
            }
            case LIR_ARRAY_GET: {
                const LangIrType *t = &mod->types[in->type];
                uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
                LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
                slot_load(cg, oslot + d - 2u, RV_T0);
                slot_load(cg, oslot + d - 1u, RV_T1);
                if (cg->failed) break;
                TRY(cg, rv_li(cg->code, RV_T2, len));
                emit_branch_far(cg, RVC_BGEU, RV_T1, RV_T2, cg->trap_r0001);
                if (cg->failed) break;
                if (elem.shift > 0u) {
                    TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, elem.shift));
                }
                TRY(cg, rv_add(cg->code, RV_T0, RV_T0, RV_T1));
                emit_ld_cell(cg, elem, RV_T0, RV_T0, 0);
                if (cg->failed) break;
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            }
            case LIR_ARRAY_SET: {
                const LangIrType *t = &mod->types[in->type];
                uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
                LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
                uint64_t words = lang_ir_native_array_words(mod, in->type,
                                                            len);
                uint64_t bytes = 8u * (words == 0u ? 1u : words);
                slot_load(cg, oslot + d - 2u, RV_T1);
                if (cg->failed) break;
                TRY(cg, rv_li(cg->code, RV_T2, len));
                emit_branch_far(cg, RVC_BGEU, RV_T1, RV_T2, cg->trap_r0001);
                if (cg->failed) break;
                TRY(cg, rv_li(cg->code, RV_A0, bytes));
                emit_rt_alloc_call(cg);
                if (cg->failed) break;
                TRY(cg, rv_mv(cg->code, RV_T3, RV_A0));
                slot_load(cg, oslot + d - 3u, RV_T0);
                if (cg->failed) break;
                emit_copy_words(cg, RV_T3, RV_T0, words);
                if (cg->failed) break;
                slot_load(cg, oslot + d - 2u, RV_T1);
                if (cg->failed) break;
                if (elem.shift > 0u) {
                    TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, elem.shift));
                }
                TRY(cg, rv_add(cg->code, RV_T1, RV_T3, RV_T1));
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_st_cell(cg, elem, RV_T0, RV_T1, 0);
                if (cg->failed) break;
                slot_store(cg, oslot + d - 3u, RV_T3);
                break;
            }
            case LIR_STRUCT_NEW: {
                uint32_t count = in->a;
                uint64_t words = lang_ir_native_struct_words(mod, in->type);
                uint64_t bytes = 8u * (words == 0u ? 1u : words);
                TRY(cg, rv_li(cg->code, RV_A0, bytes));
                emit_rt_alloc_call(cg);
                if (cg->failed) break;
                TRY(cg, rv_mv(cg->code, RV_T2, RV_A0));
                for (uint32_t k = 0; k < count; k++) {
                    slot_load(cg, oslot + d - (size_t)count + (size_t)k,
                              RV_T0);
                    if (cg->failed) break;
                    emit_st_cell(cg, lang_ir_native_field(mod, in->type, k),
                                 RV_T0, RV_T2, 0);
                    if (cg->failed) break;
                }
                if (cg->failed) break;
                slot_store(cg, oslot + d - (size_t)count, RV_T2);
                break;
            }
            case LIR_STRUCT_GET:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_ld_cell(cg, lang_ir_native_field(mod, in->type, in->a),
                             RV_T0, RV_T0, 0);
                if (cg->failed) break;
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            case LIR_STRUCT_SET: {
                uint64_t words = lang_ir_native_struct_words(mod, in->type);
                uint64_t bytes = 8u * (words == 0u ? 1u : words);
                TRY(cg, rv_li(cg->code, RV_A0, bytes));
                emit_rt_alloc_call(cg);
                if (cg->failed) break;
                TRY(cg, rv_mv(cg->code, RV_T3, RV_A0));
                slot_load(cg, oslot + d - 2u, RV_T0);
                if (cg->failed) break;
                emit_copy_words(cg, RV_T3, RV_T0, words);
                if (cg->failed) break;
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_st_cell(cg, lang_ir_native_field(mod, in->type, in->a),
                             RV_T0, RV_T3, 0);
                if (cg->failed) break;
                slot_store(cg, oslot + d - 2u, RV_T3);
                break;
            }
            case LIR_BOX_NEW: {
                TRY(cg, rv_li(cg->code, RV_A0, BOX_HEADER_BYTES + 8u));
                emit_rt_alloc_call(cg);
                if (cg->failed) break;
                TRY(cg, rv_mv(cg->code, RV_T2, RV_A0));
                TRY(cg, rv_li(cg->code, RV_T0, BOX_CELL_MAGIC));
                TRY(cg, rv_sd(cg->code, RV_T0, RV_T2, 0));
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                TRY(cg, rv_sd(cg->code, RV_T0, RV_T2, (int32_t)BOX_HEADER_BYTES));
                TRY(cg, rv_addi(cg->code, RV_T2, RV_T2,
                                 (int32_t)BOX_HEADER_BYTES));
                slot_store(cg, oslot + d - 1u, RV_T2);
                break;
            }
            case LIR_BOX_GET:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_branch_far(cg, RVC_BEQ, RV_T0, RV_ZERO, cg->trap_null);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            case LIR_BOX_SET:
                slot_load(cg, oslot + d - 2u, RV_T1);
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_branch_far(cg, RVC_BEQ, RV_T1, RV_ZERO, cg->trap_null);
                if (cg->failed) break;
                TRY(cg, rv_sd(cg->code, RV_T0, RV_T1, 0));
                slot_store(cg, oslot + d - 2u, RV_T1);
                break;
            case LIR_BOX_FREE: {
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_branch_far(cg, RVC_BEQ, RV_T0, RV_ZERO,
                                cg->trap_dangling_view);
                if (cg->failed) break;
                TRY(cg, rv_addi(cg->code, RV_T0, RV_T0,
                                 -(int32_t)BOX_HEADER_BYTES));
                TRY(cg, rv_sd(cg->code, RV_ZERO, RV_T0, 0));
                if (cg->shared_runtime) {
                    TRY(cg, rv_mv(cg->code, RV_A0, RV_T0));
                    TRY(cg, rv_jal_symbol(cg->code, RV_RA, "lang_rt_free", 0));
                }
                break;
            }
            case LIR_LADDR_LOCAL: {
                int64_t off = -(int64_t)((in->a + 1u) * 8u);
                TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)off));
                TRY(cg, rv_add(cg->code, RV_T0, RV_S0, RV_T0));
                slot_store(cg, oslot + d, RV_T0);
                break;
            }
            case LIR_LADDR_GLOBAL: {
                char nm[64];
                (void)snprintf(nm, sizeof(nm), "lang_global_%u",
                               (unsigned)in->a);
                materialize_symbol(cg, RV_T0, nm);
                if (cg->failed) break;
                slot_store(cg, oslot + d, RV_T0);
                break;
            }
            case LIR_LFIELD_ADDR:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                {
                    int64_t off = (int64_t)lang_ir_native_field(
                        mod, in->type, in->a).offset;
                    if (off >= -2048 && off <= 2047) {
                        TRY(cg, rv_addi(cg->code, RV_T0, RV_T0,
                                        (int32_t)off));
                    } else {
                        TRY(cg, rv_li(cg->code, RV_T1, (uint64_t)off));
                        TRY(cg, rv_add(cg->code, RV_T0, RV_T0, RV_T1));
                    }
                }
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            case LIR_LARRAY_ADDR: {
                const LangIrType *t = &mod->types[in->type];
                uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
                LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
                slot_load(cg, oslot + d - 2u, RV_T0);
                slot_load(cg, oslot + d - 1u, RV_T1);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                TRY(cg, rv_li(cg->code, RV_T2, len));
                emit_branch_far(cg, RVC_BGEU, RV_T1, RV_T2, cg->trap_r0001);
                if (cg->failed) break;
                if (elem.shift > 0u) {
                    TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, elem.shift));
                }
                TRY(cg, rv_add(cg->code, RV_T0, RV_T0, RV_T1));
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            }
            case LIR_PTR_LOAD:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_branch_far(cg, RVC_BEQ, RV_T0, RV_ZERO, cg->trap_null);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            case LIR_PTR_STORE:
                slot_load(cg, oslot + d - 2u, RV_T1);
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_branch_far(cg, RVC_BEQ, RV_T1, RV_ZERO, cg->trap_null);
                if (cg->failed) break;
                TRY(cg, rv_sd(cg->code, RV_T0, RV_T1, 0));
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            case LIR_VIEW_NEW: {
                uint64_t kind = in->u64;
                size_t rslot = d - 2u;
                TRY(cg, rv_li(cg->code, RV_A0, VIEW_DESC_BYTES));
                emit_rt_alloc_call(cg);
                if (cg->failed) break;
                TRY(cg, rv_mv(cg->code, RV_T2, RV_A0));
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                TRY(cg, rv_sd(cg->code, RV_T0, RV_T2, 0));
                TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)in->a));
                TRY(cg, rv_sd(cg->code, RV_T0, RV_T2, 8));
                if (kind == VIEW_KIND_INHERIT) {
                    slot_load(cg, oslot + d - 2u, RV_T0);
                    if (cg->failed) break;
                    emit_branch_far(cg, RVC_BEQ, RV_T0, RV_ZERO,
                                    cg->trap_dangling_view);
                    if (cg->failed) break;
                    TRY(cg, rv_ld(cg->code, RV_T1, RV_T0, 16));
                    TRY(cg, rv_andi(cg->code, RV_T1, RV_T1, -2));
                    if (in->b != 0u) {
                        TRY(cg, rv_ori(cg->code, RV_T1, RV_T1, 1));
                    }
                    TRY(cg, rv_sd(cg->code, RV_T1, RV_T2, 16));
                    TRY(cg, rv_ld(cg->code, RV_T1, RV_T0, 24));
                    TRY(cg, rv_sd(cg->code, RV_T1, RV_T2, 24));
                } else {
                    uint64_t flags = (kind << VIEW_KIND_SHIFT) |
                                     (in->b != 0u ? VIEW_FLAG_MUT : 0u);
                    TRY(cg, rv_li(cg->code, RV_T0, flags));
                    TRY(cg, rv_sd(cg->code, RV_T0, RV_T2, 16));
                    if (kind == VIEW_KIND_BOX || kind == VIEW_KIND_LOCAL) {
                        slot_load(cg, oslot + d - 2u, RV_T0);
                        if (cg->failed) break;
                        emit_branch_far(cg, RVC_BEQ, RV_T0, RV_ZERO,
                                        cg->trap_dangling_view);
                        if (cg->failed) break;
                        if (kind == VIEW_KIND_BOX) {
                            TRY(cg, rv_addi(cg->code, RV_T0, RV_T0,
                                             -(int32_t)BOX_HEADER_BYTES));
                        }
                        TRY(cg, rv_sd(cg->code, RV_T0, RV_T2, 24));
                    } else {
                        TRY(cg, rv_sd(cg->code, RV_ZERO, RV_T2, 24));
                    }
                }
                if (cg->failed) break;
                slot_store(cg, oslot + rslot, RV_T2);
                break;
            }
            case LIR_VIEW_GET:
                emit_view_validate(cg, oslot, oslot + d - 1u, 0);
                if (cg->failed) break;
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            case LIR_VIEW_SET:
                emit_view_validate(cg, oslot, oslot + d - 2u, 1);
                if (cg->failed) break;
                slot_load(cg, oslot + d - 1u, RV_T0);
                slot_load(cg, oslot + d - 2u, RV_T1);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T1, RV_T1, 0));
                TRY(cg, rv_sd(cg->code, RV_T0, RV_T1, 0));
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            case LIR_VIEW_TARGET:
                emit_view_validate(cg, oslot, oslot + d - 1u, in->a != 0u);
                if (cg->failed) break;
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            case LIR_VIEW_INDEX_ADDR:
            case LIR_VIEW_INDEX_GET:
            case LIR_VIEW_INDEX_SET: {
                size_t hslot = d - 2u;
                size_t islot = d - 1u;
                if (in->op == LIR_VIEW_INDEX_SET) {
                    hslot = d - 3u;
                    islot = d - 2u;
                }
                int require_mut = in->op == LIR_VIEW_INDEX_SET ||
                                  (in->op == LIR_VIEW_INDEX_ADDR &&
                                   in->a != 0u);
                emit_view_validate(cg, oslot, oslot + hslot, require_mut);
                if (cg->failed) break;
                slot_load(cg, oslot + hslot, RV_T0);
                slot_load(cg, oslot + islot, RV_T1);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T2, RV_T0, 8));
                emit_branch_far(cg, RVC_BGEU, RV_T1, RV_T2, cg->trap_r0001);
                if (cg->failed) break;
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, 3u));
                TRY(cg, rv_add(cg->code, RV_T0, RV_T0, RV_T1));
                if (in->op == LIR_VIEW_INDEX_ADDR) {
                    slot_store(cg, oslot + hslot, RV_T0);
                } else if (in->op == LIR_VIEW_INDEX_GET) {
                    TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                    slot_store(cg, oslot + hslot, RV_T0);
                } else {
                    slot_load(cg, oslot + d - 1u, RV_T1);
                    if (cg->failed) break;
                    TRY(cg, rv_sd(cg->code, RV_T1, RV_T0, 0));
                    slot_store(cg, oslot + hslot, RV_T1);
                }
                break;
            }
            case LIR_ENUM_NEW: {
                uint32_t variant = in->a;
                uint32_t payload = in->b;
                int packing = lang_ir_enum_packing(mod, in->type);
                if (packing == LANG_IR_ENUM_PACK_NICHE64) {
                    int pv = lang_ir_enum_niche_payload(mod, in->type);
                    if ((int)variant == pv && payload == 1u) {
                        slot_load(cg, oslot + d - 1u, RV_T0);
                    } else {
                        TRY(cg, rv_li(cg->code, RV_T0, 0u));
                    }
                    if (cg->failed) break;
                    slot_store(cg, oslot + d - (size_t)payload, RV_T0);
                    break;
                }
                if (packing != LANG_IR_ENUM_PACK_NONE) {
                    unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
                    uint64_t base = tshift >= 64u
                        ? 0u : ((uint64_t)variant << tshift);
                    TRY(cg, rv_li(cg->code, RV_T0, base));
                    for (uint32_t k = 0; k < payload; k++) {
                        slot_load(cg, oslot + d - (size_t)payload + k, RV_T1);
                        if (cg->failed) break;
                        unsigned pw = lang_ir_enum_payload_width(
                            mod, in->type, variant, k);
                        if (pw == 0u) pw = 32u;
                        emit_enum_mask_low(cg, RV_T1, pw);
                        if (cg->failed) break;
                        unsigned ps = lang_ir_enum_payload_shift(
                            mod, in->type, variant, k);
                        if (ps > 0u && ps < 64u) {
                            TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, ps));
                        }
                        TRY(cg, rv_or(cg->code, RV_T0, RV_T0, RV_T1));
                    }
                    if (cg->failed) break;
                    slot_store(cg, oslot + d - (size_t)payload, RV_T0);
                    break;
                }
                uint32_t total_p = enum_total_payloads(mod, in->type);
                uint32_t prefix = enum_variant_prefix(mod, in->type, variant);
                TRY(cg, rv_li(cg->code, RV_A0,
                              8u * (uint64_t)(1u + total_p)));
                emit_rt_alloc_call(cg);
                if (cg->failed) break;
                TRY(cg, rv_mv(cg->code, RV_T2, RV_A0));
                TRY(cg, rv_li(cg->code, RV_T0, variant));
                TRY(cg, rv_sd(cg->code, RV_T0, RV_T2, 0));
                for (uint32_t k = 0; k < payload; k++) {
                    slot_load(cg, oslot + d - (size_t)payload + k, RV_T0);
                    if (cg->failed) break;
                    emit_st_off(cg, RV_T0, RV_T2,
                                (int64_t)(8u * (size_t)(1u + prefix + k)));
                    if (cg->failed) break;
                }
                if (cg->failed) break;
                slot_store(cg, oslot + d - (size_t)payload, RV_T2);
                break;
            }
            case LIR_ENUM_TAG: {
                int packing = lang_ir_enum_packing(mod, in->type);
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                if (packing == LANG_IR_ENUM_PACK_NICHE64) {
                    emit_enum_niche_tag(cg, mod, in->type, RV_T0);
                } else if (packing != LANG_IR_ENUM_PACK_NONE) {
                    unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
                    if (tshift >= 64u) {
                        TRY(cg, rv_li(cg->code, RV_T0, 0u));
                    } else if (tshift > 0u) {
                        TRY(cg, rv_srli(cg->code, RV_T0, RV_T0, tshift));
                    }
                } else {
                    TRY(cg, rv_ld(cg->code, RV_T0, RV_T0, 0));
                    TRY(cg, rv_addiw(cg->code, RV_T0, RV_T0, 0));
                }
                if (cg->failed) break;
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            }
            case LIR_ENUM_PAYLOAD: {
                int packing = lang_ir_enum_packing(mod, in->type);
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                if (packing == LANG_IR_ENUM_PACK_NICHE64) {
                    break;
                }
                if (packing != LANG_IR_ENUM_PACK_NONE) {
                    unsigned ps = lang_ir_enum_payload_shift(
                        mod, in->type, in->a, in->b);
                    if (ps >= 64u) {
                        TRY(cg, rv_li(cg->code, RV_T0, 0u));
                    } else if (ps > 0u) {
                        TRY(cg, rv_srli(cg->code, RV_T0, RV_T0, ps));
                    }
                    emit_enum_decode_payload(cg, mod, in->type, in->a,
                                             in->b, RV_T0);
                    if (cg->failed) break;
                    slot_store(cg, oslot + d - 1u, RV_T0);
                    break;
                }
                uint32_t prefix = enum_variant_prefix(mod, in->type, in->a);
                emit_ld_off(cg, RV_T0, RV_T0,
                            (int64_t)(8u * (size_t)(1u + prefix + in->b)));
                if (cg->failed) break;
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            }
            case LIR_CAST: {
                uint32_t src_type = an->top[i];
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_cast(cg, mod, in, src_type, RV_T0);
                if (cg->failed) break;
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            }
            case LIR_NEG: {
                if (in->type == LIR_T_F64) {
                    slot_load(cg, oslot + d - 1u, RV_T0);
                    if (cg->failed) break;
                    TRY(cg, rv_fmv_d_x(cg->code, 0u, RV_T0));
                    TRY(cg, rv_fsgnjn_d(cg->code, 0u, 0u, 0u));
                    TRY(cg, rv_fmv_x_d(cg->code, RV_T0, 0u));
                    slot_store(cg, oslot + d - 1u, RV_T0);
                    break;
                }
                IntTypes it = int_types(mod, in->type);
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                if (cg->shared_runtime && it.is_signed) {
                    TRY(cg, rv_mv(cg->code, RV_A0, RV_T0));
                    TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                        it.is64 ? "lang_rt_neg_i64" : "lang_rt_neg_i32", 0));
                    TRY(cg, rv_mv(cg->code, RV_T0, RV_A0));
                    if (!it.is64) canon32(cg, in->type, RV_T0);
                } else if (it.is_signed) {
                    uint64_t min_const = it.is64
                        ? UINT64_C(0x8000000000000000)
                        : UINT64_C(0xffffffff80000000);
                    TRY(cg, rv_li(cg->code, RV_T1, min_const));
                    emit_branch_far(cg, RVC_BEQ, RV_T0, RV_T1,
                                    cg->trap_r0002);
                    if (cg->failed) break;
                    TRY(cg, rv_sub(cg->code, RV_T0, RV_ZERO, RV_T0));
                    if (!it.is64) canon32(cg, in->type, RV_T0);
                } else {
                    emit_branch_far(cg, RVC_BNE, RV_T0, RV_ZERO,
                                    cg->trap_r0002);
                    if (cg->failed) break;
                }
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            }
            case LIR_NOT:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                TRY(cg, rv_xori(cg->code, RV_T0, RV_T0, 1));
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            case LIR_BITNOT: {
                IntTypes it = int_types(mod, in->type);
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                TRY(cg, rv_xori(cg->code, RV_T0, RV_T0, -1));
                if (!it.is64) canon32(cg, in->type, RV_T0);
                slot_store(cg, oslot + d - 1u, RV_T0);
                break;
            }
            case LIR_ADD:
                if (in->type == LIR_T_STR) {
                    slot_load(cg, oslot + d - 2u, RV_A0);
                    slot_load(cg, oslot + d - 1u, RV_A1);
                    if (cg->failed) break;
                    TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                          "__lang_rt_str_concat", 0));
                    slot_store(cg, oslot + d - 2u, RV_A0);
                    break;
                }
                if (in->type == LIR_T_F64) {
                    emit_f64_binop(cg, LIR_ADD, oslot + d - 2u,
                                   oslot + d - 1u);
                    break;
                }
                slot_load(cg, oslot + d - 2u, RV_T0);
                slot_load(cg, oslot + d - 1u, RV_T1);
                if (cg->failed) break;
                emit_int_binop(&g, in, RV_T0, RV_T1, RV_T0);
                if (cg->failed) break;
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            case LIR_SUB:
            case LIR_MUL:
            case LIR_DIV:
                if (in->type == LIR_T_F64) {
                    emit_f64_binop(cg, in->op, oslot + d - 2u,
                                   oslot + d - 1u);
                    break;
                }
                slot_load(cg, oslot + d - 2u, RV_T0);
                slot_load(cg, oslot + d - 1u, RV_T1);
                if (cg->failed) break;
                emit_int_binop(&g, in, RV_T0, RV_T1, RV_T0);
                if (cg->failed) break;
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            case LIR_MOD:
            case LIR_BITAND:
            case LIR_BITOR:
            case LIR_BITXOR:
            case LIR_SHL:
            case LIR_SHR:
                slot_load(cg, oslot + d - 2u, RV_T0);
                slot_load(cg, oslot + d - 1u, RV_T1);
                if (cg->failed) break;
                emit_int_binop(&g, in, RV_T0, RV_T1, RV_T0);
                if (cg->failed) break;
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            case LIR_EQ:
            case LIR_NE:
            case LIR_LT:
            case LIR_LE:
            case LIR_GT:
            case LIR_GE:
                slot_load(cg, oslot + d - 2u, RV_T0);
                slot_load(cg, oslot + d - 1u, RV_T1);
                if (cg->failed) break;
                if (in->type == LIR_T_F64) {
                    emit_f64_compare(cg, in->op, oslot + d - 2u,
                                     oslot + d - 1u);
                    if (cg->failed) break;
                    break;
                }
                if (in->type == LIR_T_STR) {
                    TRY(cg, rv_mv(cg->code, RV_A0, RV_T0));
                    TRY(cg, rv_mv(cg->code, RV_A1, RV_T1));
                    if (in->op == LIR_EQ || in->op == LIR_NE) {
                        TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                              "__lang_rt_str_eq", 0));
                        if (in->op == LIR_NE) {
                            TRY(cg, rv_xori(cg->code, RV_A0, RV_A0, 1));
                        }
                        TRY(cg, rv_mv(cg->code, RV_T0, RV_A0));
                    } else {
                        TRY(cg, rv_jal_symbol(cg->code, RV_RA,
                                              "__lang_rt_str_cmp", 0));
                        if (in->op == LIR_LT) {
                            TRY(cg, rv_slt(cg->code, RV_T2, RV_A0,
                                           RV_ZERO));
                        } else if (in->op == LIR_LE) {
                            TRY(cg, rv_slti(cg->code, RV_T2, RV_A0, 1));
                        } else if (in->op == LIR_GT) {
                            TRY(cg, rv_slt(cg->code, RV_T2, RV_ZERO,
                                           RV_A0));
                        } else {
                            TRY(cg, rv_slti(cg->code, RV_T2, RV_A0, 0));
                            TRY(cg, rv_xori(cg->code, RV_T2, RV_T2, 1));
                        }
                        TRY(cg, rv_mv(cg->code, RV_T0, RV_T2));
                    }
                } else {
                    int is_signed = lang_ir_type_is_signed(mod, in->type);
                    emit_int_cmp(cg, in->op, is_signed, RV_T0, RV_T1,
                                 RV_T0);
                }
                if (cg->failed) break;
                slot_store(cg, oslot + d - 2u, RV_T0);
                break;
            case LIR_DUP:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                slot_store(cg, oslot + d, RV_T0);
                break;
            case LIR_POP:
                break;
            case LIR_JMP:
                emit_jump_far(cg, g.labels[in->a]);
                break;
            case LIR_JZ:
            case LIR_JNZ:
                slot_load(cg, oslot + d - 1u, RV_T0);
                if (cg->failed) break;
                emit_branch_far(cg,
                                in->op == LIR_JZ ? RVC_BEQ : RVC_BNE,
                                RV_T0, RV_ZERO, g.labels[in->a]);
                break;
            case LIR_CALL: {
                size_t argc = in->b;
                size_t base = d - argc;
                const LangIrFunction *callee = &mod->funcs[in->a];
                size_t extra = argc > 8u ? (argc - 8u) * 8u : 0u;
                if (extra % 16u != 0u) extra += 16u - (extra % 16u);
                if (extra > 0u) {
                    TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)extra));
                    TRY(cg, rv_sub(cg->code, RV_SP, RV_SP, RV_T0));
                }
                for (size_t k = 0; k < argc; k++) {
                    if (k < 8u) {
                        slot_load(cg, oslot + base + k,
                                  (RvReg)(RV_A0 + (int)k));
                    } else {
                        slot_load(cg, oslot + base + k, RV_T1);
                        if (cg->failed) break;
                        emit_st_off(cg, RV_T1, RV_SP,
                                    (int64_t)(8u * (k - 8u)));
                    }
                    if (cg->failed) break;
                }
                if (cg->failed) break;
                char nm[160];
                fn_symbol_name(mod, in->a, nm, sizeof(nm));
                if (callee->is_extern) {
                    if (extra > 0u) {
                        /* undo generic arg setup; extern ABI marshals below */
                        TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)extra));
                        TRY(cg, rv_add(cg->code, RV_SP, RV_SP, RV_T0));
                    }
                    size_t eextra = emit_extern_call_args(
                        cg, mod, callee, oslot, base);
                    if (cg->failed) break;
                    TRY(cg, rv_jal_symbol(cg->code, RV_RA, nm, 0));
                    if (callee->ret_type == LIR_T_STR) {
                        TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, -16));
                        TRY(cg, rv_sd(cg->code, RV_A0, RV_SP, 0));
                        TRY(cg, rv_sd(cg->code, RV_A1, RV_SP, 8));
                        TRY(cg, rv_li(cg->code, RV_A0, 16u));
                        emit_rt_alloc_call(cg);
                        if (!cg->failed) {
                            TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 0));
                            TRY(cg, rv_ld(cg->code, RV_T1, RV_SP, 8));
                            TRY(cg, rv_sd(cg->code, RV_T0, RV_A0, 0));
                            TRY(cg, rv_sd(cg->code, RV_T1, RV_A0, 8));
                            TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 16));
                            slot_store(cg, oslot + base, RV_A0);
                        }
                    } else if (callee->ret_type == LIR_T_F64) {
                        TRY(cg, rv_fmv_x_d(cg->code, RV_T0, 10u));
                        slot_store(cg, oslot + base, RV_T0);
                    } else if (callee->ret_type != LIR_T_VOID) {
                        slot_store(cg, oslot + base, RV_A0);
                    }
                    if (eextra > 0u) {
                        TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)eextra));
                        TRY(cg, rv_add(cg->code, RV_SP, RV_SP, RV_T0));
                    }
                } else if (argc <= 8u &&
                    lang_ir_tail_call_eligible(mod, fn, i,
                                               LANG_IR_TAIL_RISCV64)) {
                    TRY(cg, rv_mv(cg->code, RV_SP, RV_S0));
                    TRY(cg, rv_ld(cg->code, RV_RA, RV_SP, 8));
                    TRY(cg, rv_ld(cg->code, RV_S0, RV_SP, 0));
                    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 16));
                    TRY(cg, rv_jal_symbol(cg->code, RV_ZERO, nm, 0));
                    cg->tail_calls_native++;
                } else {
                    TRY(cg, rv_jal_symbol(cg->code, RV_RA, nm, 0));
                    if (callee->ret_type != LIR_T_VOID) {
                        slot_store(cg, oslot + base, RV_A0);
                    }
                    if (extra > 0u) {
                        TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)extra));
                        TRY(cg, rv_add(cg->code, RV_SP, RV_SP, RV_T0));
                    }
                }
                break;
            }
            case LIR_CALL_INDIRECT: {
                size_t argc = in->b;
                size_t base = d - argc - 1u;
                size_t extra = argc > 8u ? (argc - 8u) * 8u : 0u;
                if (extra % 16u != 0u) extra += 16u - (extra % 16u);
                slot_load(cg, oslot + base, RV_T5);
                if (cg->failed) break;
                if (extra > 0u) {
                    TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)extra));
                    TRY(cg, rv_sub(cg->code, RV_SP, RV_SP, RV_T0));
                }
                for (size_t k = 0; k < argc; k++) {
                    if (k < 8u) {
                        slot_load(cg, oslot + base + 1u + k,
                                  (RvReg)(RV_A0 + (int)k));
                    } else {
                        slot_load(cg, oslot + base + 1u + k, RV_T1);
                        if (cg->failed) break;
                        emit_st_off(cg, RV_T1, RV_SP,
                                    (int64_t)(8u * (k - 8u)));
                    }
                    if (cg->failed) break;
                }
                if (cg->failed) break;
                TRY(cg, rv_jalr(cg->code, RV_RA, RV_T5, 0));
                if (in->type != LIR_T_VOID) {
                    slot_store(cg, oslot + base, RV_A0);
                }
                if (extra > 0u) {
                    TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)extra));
                    TRY(cg, rv_add(cg->code, RV_SP, RV_SP, RV_T0));
                }
                break;
            }
            case LIR_CALL_BUILTIN:
                emit_builtin_call(&g, in, d);
                break;
            case LIR_RET:
                if (in->type != LIR_T_VOID) {
                    slot_load(cg, oslot + d - 1u, RV_A0);
                    if (cg->failed) break;
                }
                emit_epilogue(cg);
                break;
            default:
                cg_failf(cg, "unsupported opcode %d in emitter",
                         (int)in->op);
                break;
        }
        if (!cg->failed && rv_code_size(cg->code) > line_off) {
            cg_record_line(cg, line_off, in->line, in->col);
        }
    }
    size_t func_end = rv_code_size(cg->code);
    if (cg->n_fsyms > sym_idx) {
        cg->fsyms[sym_idx].size = func_end - cg->fsyms[sym_idx].off;
    }
    cg_end_debug_sequence(cg);
    if (!cg->failed) {
        uint64_t fsz = (uint64_t)frame;
        uint32_t frame_size = fsz > UINT32_MAX ? UINT32_MAX : (uint32_t)fsz;
        uint32_t decl_line = rv_fn_decl_line(fn);
        DwarfVarInfo *params = NULL;
        DwarfVarInfo *locals = NULL;
        size_t n_params = 0u, n_locals = 0u;
        cg_build_rv_vars(cg, mod, fn, decl_line, &params, &n_params,
                         &locals, &n_locals);
        if (!cg->failed) {
            DwarfLexBlock *blocks = NULL;
            size_t n_blocks = 0u;
            if (build_lex_blocks(fn, locals, n_locals, func_start, func_end,
                                 NULL, NULL, &blocks, &n_blocks) != 0) {
                cg_failf(cg,
                         "out of memory recording debug lexical blocks");
            }
            if (!cg->failed) {
                cg_add_dfunc(cg, fn->name, func_start, func_end, decl_line,
                             body_off, frame_size,
                             dwarf_type_for_ir(cg, mod, fn->ret_type), params,
                             n_params, locals, n_locals, blocks, n_blocks);
            }
            free_lex_blocks(blocks, n_blocks);
        }
        free(params);
        free(locals);
    }
    free(g.labels);
}

/* ---------------------------------------------------------------------- */
/* Raw-syscall runtime helpers (RV64I only; multiply/divide are software) */
/* ---------------------------------------------------------------------- */

static int helper_begin(Cg *cg, const char *name) {
    cg->cur_fn = name;
    cg->cur_pos = SIZE_MAX;
    int idx = fsym_add(cg, name, rv_code_size(cg->code));
    if (idx < 0) return -1;
    if (rv_asm_symbol(cg->code, name) != RV_OK) {
        cg_failf(cg, "failed to emit helper assembly symbol");
        return -1;
    }
    return idx;
}

static void helper_end(Cg *cg, int idx) {
    if (idx >= 0 && (size_t)idx < cg->n_fsyms) {
        size_t end = rv_code_size(cg->code);
        cg->fsyms[idx].size = end - cg->fsyms[idx].off;
    }
}

static void bind_label(Cg *cg, RvLabel l) {
    if (rv_label_bind(cg->code, l) != RV_OK) {
        cg_failf(cg, "failed to bind helper label");
    }
}

static void emit_rt_alloc(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_alloc");
    if (idx < 0) return;
    RvLabel have_size = cg_new_label(cg);
    RvLabel have_cur = cg_new_label(cg);
    RvLabel enough = cg_new_label(cg);
    RvLabel slow = cg_new_label(cg);
    RvLabel slow_len = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_addi(cg->code, RV_T0, RV_A0, 15));
    TRY(cg, rv_andi(cg->code, RV_T0, RV_T0, -16));
    TRY(cg, rv_bne(cg->code, RV_T0, RV_ZERO, have_size));
    TRY(cg, rv_li(cg->code, RV_T0, 16u));
    bind_label(cg, have_size);
    materialize_symbol(cg, RV_T1, "lang_heap_cur");
    if (cg->failed) return;
    TRY(cg, rv_ld(cg->code, RV_T2, RV_T1, 0));
    TRY(cg, rv_bne(cg->code, RV_T2, RV_ZERO, have_cur));
    emit_jump_far(cg, slow);
    if (cg->failed) return;
    bind_label(cg, have_cur);
    TRY(cg, rv_add(cg->code, RV_T3, RV_T2, RV_T0));
    materialize_symbol(cg, RV_T4, "lang_heap_end");
    if (cg->failed) return;
    TRY(cg, rv_ld(cg->code, RV_T5, RV_T4, 0));
    emit_branch_far(cg, RVC_BGEU, RV_T5, RV_T3, enough);
    if (cg->failed) return;
    emit_jump_far(cg, slow);
    if (cg->failed) return;
    bind_label(cg, enough);
    TRY(cg, rv_sd(cg->code, RV_T3, RV_T1, 0));
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T2));
    TRY(cg, rv_ret(cg->code));
    bind_label(cg, slow);
    /* T0 = required bytes; choose len = max(required, 1 MiB) */
    TRY(cg, rv_mv(cg->code, RV_T5, RV_T0));
    TRY(cg, rv_li(cg->code, RV_T6, 0x100000u));
    emit_branch_far(cg, RVC_BLTU, RV_T5, RV_T6, slow_len);
    if (cg->failed) return;
    TRY(cg, rv_mv(cg->code, RV_T6, RV_T5));
    bind_label(cg, slow_len);
    /* a0=0 addr, a1=len, a2=3 prot RW, a3=0x22 MAP_PRIVATE|ANON,
     * a4=-1 fd, a5=0 offset, a7=222 mmap */
    TRY(cg, rv_mv(cg->code, RV_A1, RV_T6));
    TRY(cg, rv_mv(cg->code, RV_A0, RV_ZERO));
    TRY(cg, rv_li(cg->code, RV_A2, 3u));
    TRY(cg, rv_li(cg->code, RV_A3, 0x22u));
    TRY(cg, rv_li(cg->code, RV_A4, (uint64_t)-1));
    TRY(cg, rv_li(cg->code, RV_A5, 0u));
    TRY(cg, rv_li(cg->code, RV_A7, 222u));
    TRY(cg, rv_ecall(cg->code));
    /* mmap returns negative errno on failure */
    RvLabel fail = cg_new_label(cg);
    RvLabel done = cg_new_label(cg);
    if (cg->failed) return;
    emit_branch_far(cg, RVC_BLT, RV_A0, RV_ZERO, fail);
    if (cg->failed) return;
    TRY(cg, rv_mv(cg->code, RV_T2, RV_A0));
    TRY(cg, rv_add(cg->code, RV_T3, RV_T2, RV_T5)); /* new cur */
    TRY(cg, rv_add(cg->code, RV_T4, RV_T2, RV_T6)); /* new end */
    materialize_symbol(cg, RV_T1, "lang_heap_cur");
    if (cg->failed) return;
    TRY(cg, rv_sd(cg->code, RV_T3, RV_T1, 0));
    materialize_symbol(cg, RV_T1, "lang_heap_end");
    if (cg->failed) return;
    TRY(cg, rv_sd(cg->code, RV_T4, RV_T1, 0));
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T2));
    emit_jump_far(cg, done);
    if (cg->failed) return;
    bind_label(cg, fail);
    TRY(cg, rv_mv(cg->code, RV_A0, RV_ZERO));
    bind_label(cg, done);
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_str_concat(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_str_concat");
    if (idx < 0) return;
    /* a0=left desc, a1=right desc -> a0=new desc. */
    RvLabel copy_a = cg_new_label(cg);
    RvLabel right_start = cg_new_label(cg);
    RvLabel copy_done = cg_new_label(cg);
    RvLabel byte_loop = cg_new_label(cg);
    RvLabel oom = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, -64));
    TRY(cg, rv_sd(cg->code, RV_RA, RV_SP, 56));
    TRY(cg, rv_sd(cg->code, RV_A0, RV_SP, 0));
    TRY(cg, rv_sd(cg->code, RV_A1, RV_SP, 8));
    TRY(cg, rv_ld(cg->code, RV_T0, RV_A0, 8));   /* alen */
    TRY(cg, rv_ld(cg->code, RV_T1, RV_A1, 8));   /* blen */
    TRY(cg, rv_add(cg->code, RV_T2, RV_T0, RV_T1)); /* total */
    TRY(cg, rv_sd(cg->code, RV_T2, RV_SP, 16));  /* total */
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T2));
    emit_rt_alloc_call(cg);
    if (cg->failed) return;
    TRY(cg, rv_sd(cg->code, RV_A0, RV_SP, 24)); /* data */
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 16));
    TRY(cg, rv_addi(cg->code, RV_T0, RV_T0, 1)); /* total+1? just bytes */
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T0));
    /* allocate descriptor 16 bytes using __lang_rt_alloc again */
    TRY(cg, rv_li(cg->code, RV_A0, 16u));
    emit_rt_alloc_call(cg);
    if (cg->failed) return;
    TRY(cg, rv_sd(cg->code, RV_A0, RV_SP, 32)); /* desc */
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 24)); /* data */
    TRY(cg, rv_sd(cg->code, RV_T0, RV_A0, 0));
    TRY(cg, rv_ld(cg->code, RV_T1, RV_SP, 16)); /* total */
    TRY(cg, rv_sd(cg->code, RV_T1, RV_A0, 8));
    /* copy left */
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 0)); /* left desc */
    TRY(cg, rv_ld(cg->code, RV_T1, RV_T0, 0)); /* left data */
    TRY(cg, rv_ld(cg->code, RV_T2, RV_T0, 8)); /* left len */
    TRY(cg, rv_ld(cg->code, RV_T3, RV_SP, 24)); /* dest */
    TRY(cg, rv_li(cg->code, RV_T4, 0u)); /* i */
    bind_label(cg, copy_a);
    TRY(cg, rv_bgeu(cg->code, RV_T4, RV_T2, right_start));
    TRY(cg, rv_add(cg->code, RV_T5, RV_T1, RV_T4));
    TRY(cg, rv_lbu(cg->code, RV_T5, RV_T5, 0));
    TRY(cg, rv_add(cg->code, RV_T6, RV_T3, RV_T4));
    TRY(cg, rv_sb(cg->code, RV_T5, RV_T6, 0));
    TRY(cg, rv_addi(cg->code, RV_T4, RV_T4, 1));
    emit_jump_far(cg, copy_a);
    if (cg->failed) return;
    bind_label(cg, right_start);
    RvLabel rb_loop = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 8)); /* right desc */
    TRY(cg, rv_ld(cg->code, RV_T1, RV_T0, 0)); /* right data */
    TRY(cg, rv_ld(cg->code, RV_T2, RV_T0, 8)); /* right len */
    TRY(cg, rv_ld(cg->code, RV_T3, RV_SP, 24)); /* dest */
    TRY(cg, rv_ld(cg->code, RV_A0, RV_SP, 0));
    TRY(cg, rv_ld(cg->code, RV_A0, RV_A0, 8)); /* left len */
    TRY(cg, rv_add(cg->code, RV_T3, RV_T3, RV_A0)); /* dest + alen */
    TRY(cg, rv_li(cg->code, RV_T4, 0u)); /* i */
    bind_label(cg, rb_loop);
    TRY(cg, rv_bgeu(cg->code, RV_T4, RV_T2, copy_done));
    TRY(cg, rv_add(cg->code, RV_T5, RV_T1, RV_T4));
    TRY(cg, rv_lbu(cg->code, RV_T5, RV_T5, 0));
    TRY(cg, rv_add(cg->code, RV_T6, RV_T3, RV_T4));
    TRY(cg, rv_sb(cg->code, RV_T5, RV_T6, 0));
    TRY(cg, rv_addi(cg->code, RV_T4, RV_T4, 1));
    emit_jump_far(cg, rb_loop);
    if (cg->failed) return;
    bind_label(cg, copy_done);
    TRY(cg, rv_ld(cg->code, RV_A0, RV_SP, 32)); /* desc */
    TRY(cg, rv_ld(cg->code, RV_RA, RV_SP, 56));
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 64));
    TRY(cg, rv_ret(cg->code));
    bind_label(cg, oom);
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 64));
    TRY(cg, rv_li(cg->code, RV_A0, 1u));
    TRY(cg, rv_li(cg->code, RV_A7, 94u));
    TRY(cg, rv_ecall(cg->code));
    TRY(cg, rv_ebreak(cg->code));
    helper_end(cg, idx);
    (void)byte_loop;
    (void)oom;
}

static void emit_rt_write(Cg *cg) {
    int idx = helper_begin(cg, rt_sym(cg, "__lang_rt_write", "lang_rv_write"));
    if (idx < 0) return;
    /* a0=fd, a1=buf, a2=len; returns a0=syscall result. */
    TRY(cg, rv_li(cg->code, RV_A7, 64u));
    TRY(cg, rv_ecall(cg->code));
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_mul128(Cg *cg) {
    int idx = helper_begin(cg, rt_sym(cg, "__lang_rt_mul128", "lang_rv_mul128"));
    if (idx < 0) return;
    /* a0 * a1 -> a0=low64, a1=high64 (unsigned 128-bit product). */
    RvLabel loop = cg_new_label(cg);
    RvLabel noadd = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_mv(cg->code, RV_T0, RV_A0)); /* mlo */
    TRY(cg, rv_li(cg->code, RV_T1, 0u));    /* mhi */
    TRY(cg, rv_mv(cg->code, RV_T2, RV_A1)); /* multiplier */
    TRY(cg, rv_li(cg->code, RV_T3, 0u));    /* acc_lo */
    TRY(cg, rv_li(cg->code, RV_T4, 0u));    /* acc_hi */
    TRY(cg, rv_li(cg->code, RV_T5, 64u));   /* count */
    bind_label(cg, loop);
    TRY(cg, rv_andi(cg->code, RV_A2, RV_T2, 1));
    TRY(cg, rv_beq(cg->code, RV_A2, RV_ZERO, noadd));
    TRY(cg, rv_add(cg->code, RV_A3, RV_T3, RV_T0));
    TRY(cg, rv_sltu(cg->code, RV_A4, RV_A3, RV_T3));
    TRY(cg, rv_mv(cg->code, RV_T3, RV_A3));
    TRY(cg, rv_add(cg->code, RV_T4, RV_T4, RV_T1));
    TRY(cg, rv_add(cg->code, RV_T4, RV_T4, RV_A4));
    bind_label(cg, noadd);
    TRY(cg, rv_srli(cg->code, RV_A3, RV_T0, 63u));
    TRY(cg, rv_slli(cg->code, RV_T0, RV_T0, 1u));
    TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, 1u));
    TRY(cg, rv_or(cg->code, RV_T1, RV_T1, RV_A3));
    TRY(cg, rv_srli(cg->code, RV_T2, RV_T2, 1u));
    TRY(cg, rv_addi(cg->code, RV_T5, RV_T5, -1));
    TRY(cg, rv_bne(cg->code, RV_T5, RV_ZERO, loop));
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T3));
    TRY(cg, rv_mv(cg->code, RV_A1, RV_T4));
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_udivmod(Cg *cg) {
    int idx = helper_begin(cg, rt_sym(cg, "__lang_rt_udivmod", "lang_rv_udivmod"));
    if (idx < 0) return;
    /* a0=dividend, a1=nonzero divisor -> a0=quotient, a1=remainder. */
    RvLabel loop = cg_new_label(cg);
    RvLabel do_sub = cg_new_label(cg);
    RvLabel no_sub = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, RV_T0, 0u));    /* rem */
    TRY(cg, rv_mv(cg->code, RV_T1, RV_A0)); /* shifting dividend */
    TRY(cg, rv_li(cg->code, RV_T2, 0u));    /* quotient */
    TRY(cg, rv_li(cg->code, RV_T3, 64u));   /* count */
    bind_label(cg, loop);
    TRY(cg, rv_srli(cg->code, RV_T4, RV_T1, 63u));
    TRY(cg, rv_slli(cg->code, RV_T1, RV_T1, 1u));
    TRY(cg, rv_srli(cg->code, RV_T5, RV_T0, 63u));
    TRY(cg, rv_slli(cg->code, RV_T0, RV_T0, 1u));
    TRY(cg, rv_or(cg->code, RV_T0, RV_T0, RV_T4));
    TRY(cg, rv_slli(cg->code, RV_T2, RV_T2, 1u));
    TRY(cg, rv_bne(cg->code, RV_T5, RV_ZERO, do_sub));
    TRY(cg, rv_sltu(cg->code, RV_T4, RV_T0, RV_A1));
    TRY(cg, rv_bne(cg->code, RV_T4, RV_ZERO, no_sub));
    bind_label(cg, do_sub);
    TRY(cg, rv_sub(cg->code, RV_T0, RV_T0, RV_A1));
    TRY(cg, rv_ori(cg->code, RV_T2, RV_T2, 1));
    bind_label(cg, no_sub);
    TRY(cg, rv_addi(cg->code, RV_T3, RV_T3, -1));
    TRY(cg, rv_bne(cg->code, RV_T3, RV_ZERO, loop));
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T2));
    TRY(cg, rv_mv(cg->code, RV_A1, RV_T0));
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_sdivmod(Cg *cg) {
    int idx = helper_begin(cg, rt_sym(cg, "__lang_rt_sdivmod", "lang_rv_sdivmod"));
    if (idx < 0) return;
    /* a0=dividend, a1=nonzero divisor (overflow already checked). */
    RvLabel qpos = cg_new_label(cg);
    RvLabel rpos = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, -32));
    TRY(cg, rv_sd(cg->code, RV_RA, RV_SP, 24));
    TRY(cg, rv_xor(cg->code, RV_T0, RV_A0, RV_A1));
    TRY(cg, rv_srli(cg->code, RV_T0, RV_T0, 63u));
    TRY(cg, rv_sd(cg->code, RV_T0, RV_SP, 16)); /* quotient sign */
    TRY(cg, rv_srli(cg->code, RV_T0, RV_A0, 63u));
    TRY(cg, rv_sd(cg->code, RV_T0, RV_SP, 8)); /* remainder sign */
    TRY(cg, rv_srai(cg->code, RV_T1, RV_A0, 63u));
    TRY(cg, rv_xor(cg->code, RV_T2, RV_A0, RV_T1));
    TRY(cg, rv_sub(cg->code, RV_T2, RV_T2, RV_T1));
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T2));
    TRY(cg, rv_srai(cg->code, RV_T1, RV_A1, 63u));
    TRY(cg, rv_xor(cg->code, RV_T2, RV_A1, RV_T1));
    TRY(cg, rv_sub(cg->code, RV_T2, RV_T2, RV_T1));
    TRY(cg, rv_mv(cg->code, RV_A1, RV_T2));
    TRY(cg, rv_jal_symbol(cg->code, RV_RA, rt_sym(cg, "__lang_rt_udivmod", "lang_rv_udivmod"), 0));
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 16));
    TRY(cg, rv_beq(cg->code, RV_T0, RV_ZERO, qpos));
    TRY(cg, rv_sub(cg->code, RV_A0, RV_ZERO, RV_A0));
    bind_label(cg, qpos);
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 8));
    TRY(cg, rv_beq(cg->code, RV_T0, RV_ZERO, rpos));
    TRY(cg, rv_sub(cg->code, RV_A1, RV_ZERO, RV_A1));
    bind_label(cg, rpos);
    TRY(cg, rv_ld(cg->code, RV_RA, RV_SP, 24));
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 32));
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_mul_i64_checked(Cg *cg) {
    int idx = helper_begin(cg, rt_sym(cg, "__lang_rt_mul_i64_checked", "lang_rv_mul_i64_checked"));
    if (idx < 0) return;
    /* a0 * a1 (signed 64) -> a0=product, a1=overflow flag (0/1). */
    RvLabel hi_ok = cg_new_label(cg);
    RvLabel ov_done = cg_new_label(cg);
    RvLabel pos_check = cg_new_label(cg);
    RvLabel pos_over = cg_new_label(cg);
    RvLabel prod_neg = cg_new_label(cg);
    RvLabel prod_done = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, -48));
    TRY(cg, rv_sd(cg->code, RV_RA, RV_SP, 40));
    TRY(cg, rv_xor(cg->code, RV_T0, RV_A0, RV_A1));
    TRY(cg, rv_srli(cg->code, RV_T0, RV_T0, 63u));
    TRY(cg, rv_sd(cg->code, RV_T0, RV_SP, 32)); /* result sign */
    TRY(cg, rv_srai(cg->code, RV_T1, RV_A0, 63u));
    TRY(cg, rv_xor(cg->code, RV_T2, RV_A0, RV_T1));
    TRY(cg, rv_sub(cg->code, RV_T2, RV_T2, RV_T1));
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T2));
    TRY(cg, rv_srai(cg->code, RV_T1, RV_A1, 63u));
    TRY(cg, rv_xor(cg->code, RV_T2, RV_A1, RV_T1));
    TRY(cg, rv_sub(cg->code, RV_T2, RV_T2, RV_T1));
    TRY(cg, rv_mv(cg->code, RV_A1, RV_T2));
    TRY(cg, rv_jal_symbol(cg->code, RV_RA, rt_sym(cg, "__lang_rt_mul128", "lang_rv_mul128"), 0));
    TRY(cg, rv_mv(cg->code, RV_T3, RV_A0)); /* low */
    TRY(cg, rv_mv(cg->code, RV_T4, RV_A1)); /* high */
    TRY(cg, rv_ld(cg->code, RV_T5, RV_SP, 32)); /* sign */
    TRY(cg, rv_li(cg->code, RV_A1, 0u));
    TRY(cg, rv_beq(cg->code, RV_T4, RV_ZERO, hi_ok));
    TRY(cg, rv_li(cg->code, RV_A1, 1u));
    TRY(cg, rv_jal(cg->code, RV_ZERO, ov_done));
    bind_label(cg, hi_ok);
    TRY(cg, rv_beq(cg->code, RV_T5, RV_ZERO, pos_check));
    TRY(cg, rv_li(cg->code, RV_T0, UINT64_C(0x8000000000000000)));
    TRY(cg, rv_sltu(cg->code, RV_T1, RV_T0, RV_T3));
    TRY(cg, rv_beq(cg->code, RV_T1, RV_ZERO, ov_done));
    TRY(cg, rv_li(cg->code, RV_A1, 1u));
    TRY(cg, rv_jal(cg->code, RV_ZERO, ov_done));
    bind_label(cg, pos_check);
    TRY(cg, rv_blt(cg->code, RV_T3, RV_ZERO, pos_over));
    TRY(cg, rv_jal(cg->code, RV_ZERO, ov_done));
    bind_label(cg, pos_over);
    TRY(cg, rv_li(cg->code, RV_A1, 1u));
    bind_label(cg, ov_done);
    TRY(cg, rv_beq(cg->code, RV_T5, RV_ZERO, prod_neg));
    TRY(cg, rv_sub(cg->code, RV_A0, RV_ZERO, RV_T3));
    TRY(cg, rv_jal(cg->code, RV_ZERO, prod_done));
    bind_label(cg, prod_neg);
    TRY(cg, rv_mv(cg->code, RV_A0, RV_T3));
    bind_label(cg, prod_done);
    TRY(cg, rv_ld(cg->code, RV_RA, RV_SP, 40));
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 48));
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_print_u64(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_print_u64");
    if (idx < 0) return;
    RvLabel nonzero = cg_new_label(cg);
    RvLabel loop = cg_new_label(cg);
    RvLabel write_num = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, -64));
    TRY(cg, rv_sd(cg->code, RV_RA, RV_SP, 56));
    TRY(cg, rv_sd(cg->code, RV_A0, RV_SP, 48));
    TRY(cg, rv_addi(cg->code, RV_T0, RV_SP, 32));
    TRY(cg, rv_sd(cg->code, RV_T0, RV_SP, 40));
    TRY(cg, rv_bne(cg->code, RV_A0, RV_ZERO, nonzero));
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 40));
    TRY(cg, rv_addi(cg->code, RV_T0, RV_T0, -1));
    TRY(cg, rv_li(cg->code, RV_T2, 48u));
    TRY(cg, rv_sb(cg->code, RV_T2, RV_T0, 0));
    TRY(cg, rv_sd(cg->code, RV_T0, RV_SP, 40));
    TRY(cg, rv_jal(cg->code, RV_ZERO, write_num));
    bind_label(cg, nonzero);
    bind_label(cg, loop);
    TRY(cg, rv_ld(cg->code, RV_A0, RV_SP, 40 + 8)); /* 48(sp) value */
    TRY(cg, rv_li(cg->code, RV_A1, 10u));
    TRY(cg, rv_jal_symbol(cg->code, RV_RA, rt_sym(cg, "__lang_rt_udivmod", "lang_rv_udivmod"), 0));
    TRY(cg, rv_sd(cg->code, RV_A0, RV_SP, 48));
    TRY(cg, rv_addi(cg->code, RV_T2, RV_A1, 48));
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 40));
    TRY(cg, rv_addi(cg->code, RV_T0, RV_T0, -1));
    TRY(cg, rv_sb(cg->code, RV_T2, RV_T0, 0));
    TRY(cg, rv_sd(cg->code, RV_T0, RV_SP, 40));
    TRY(cg, rv_bne(cg->code, RV_A0, RV_ZERO, loop));
    bind_label(cg, write_num);
    TRY(cg, rv_li(cg->code, RV_A0, 1u));
    TRY(cg, rv_ld(cg->code, RV_A1, RV_SP, 40));
    TRY(cg, rv_addi(cg->code, RV_T2, RV_SP, 32));
    TRY(cg, rv_sub(cg->code, RV_A2, RV_T2, RV_A1));
    TRY(cg, rv_jal_symbol(cg->code, RV_RA, rt_sym(cg, "__lang_rt_write", "lang_rv_write"), 0));
    TRY(cg, rv_ld(cg->code, RV_RA, RV_SP, 56));
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 64));
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_print_i64(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_print_i64");
    if (idx < 0) return;
    RvLabel positive = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, -32));
    TRY(cg, rv_sd(cg->code, RV_RA, RV_SP, 24));
    TRY(cg, rv_sd(cg->code, RV_A0, RV_SP, 16));
    TRY(cg, rv_bge(cg->code, RV_A0, RV_ZERO, positive));
    TRY(cg, rv_li(cg->code, RV_A0, 1u));
    materialize_symbol(cg, RV_A1, "lang_lit_minus");
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, RV_A2, 1u));
    TRY(cg, rv_jal_symbol(cg->code, RV_RA, rt_sym(cg, "__lang_rt_write", "lang_rv_write"), 0));
    TRY(cg, rv_ld(cg->code, RV_T0, RV_SP, 16));
    TRY(cg, rv_sub(cg->code, RV_T0, RV_ZERO, RV_T0));
    TRY(cg, rv_sd(cg->code, RV_T0, RV_SP, 16));
    bind_label(cg, positive);
    TRY(cg, rv_ld(cg->code, RV_A0, RV_SP, 16));
    TRY(cg, rv_jal_symbol(cg->code, RV_RA, "__lang_rt_print_u64", 0));
    TRY(cg, rv_ld(cg->code, RV_RA, RV_SP, 24));
    TRY(cg, rv_addi(cg->code, RV_SP, RV_SP, 32));
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_print_u32(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_print_u32");
    if (idx < 0) return;
    TRY(cg, rv_jal_symbol(cg->code, RV_ZERO, "__lang_rt_print_u64", 0));
    helper_end(cg, idx);
}

static void emit_rt_print_i32(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_print_i32");
    if (idx < 0) return;
    TRY(cg, rv_jal_symbol(cg->code, RV_ZERO, "__lang_rt_print_i64", 0));
    helper_end(cg, idx);
}

static void emit_rt_print_bool(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_print_bool");
    if (idx < 0) return;
    RvLabel false_label = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_beq(cg->code, RV_A0, RV_ZERO, false_label));
    materialize_symbol(cg, RV_A1, "lang_lit_true");
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, RV_A0, 1u));
    TRY(cg, rv_li(cg->code, RV_A2, 4u));
    TRY(cg, rv_jal_symbol(cg->code, RV_ZERO, rt_sym(cg, "__lang_rt_write", "lang_rv_write"), 0));
    bind_label(cg, false_label);
    materialize_symbol(cg, RV_A1, "lang_lit_false");
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, RV_A0, 1u));
    TRY(cg, rv_li(cg->code, RV_A2, 5u));
    TRY(cg, rv_jal_symbol(cg->code, RV_ZERO, rt_sym(cg, "__lang_rt_write", "lang_rv_write"), 0));
    helper_end(cg, idx);
}

static void emit_rt_str_eq(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_str_eq");
    if (idx < 0) return;
    RvLabel loop = cg_new_label(cg);
    RvLabel eq_true = cg_new_label(cg);
    RvLabel eq_false = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_ld(cg->code, RV_T0, RV_A0, 0));
    TRY(cg, rv_ld(cg->code, RV_T1, RV_A0, 8));
    TRY(cg, rv_ld(cg->code, RV_T2, RV_A1, 0));
    TRY(cg, rv_ld(cg->code, RV_T3, RV_A1, 8));
    TRY(cg, rv_li(cg->code, RV_A0, 0u));
    TRY(cg, rv_bne(cg->code, RV_T1, RV_T3, eq_false));
    TRY(cg, rv_li(cg->code, RV_T4, 0u));
    bind_label(cg, loop);
    TRY(cg, rv_bgeu(cg->code, RV_T4, RV_T1, eq_true));
    TRY(cg, rv_add(cg->code, RV_T5, RV_T0, RV_T4));
    TRY(cg, rv_lbu(cg->code, RV_T5, RV_T5, 0));
    TRY(cg, rv_add(cg->code, RV_T6, RV_T2, RV_T4));
    TRY(cg, rv_lbu(cg->code, RV_T6, RV_T6, 0));
    TRY(cg, rv_bne(cg->code, RV_T5, RV_T6, eq_false));
    TRY(cg, rv_addi(cg->code, RV_T4, RV_T4, 1));
    TRY(cg, rv_jal(cg->code, RV_ZERO, loop));
    bind_label(cg, eq_true);
    TRY(cg, rv_li(cg->code, RV_A0, 1u));
    bind_label(cg, eq_false);
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_str_cmp(Cg *cg) {
    int idx = helper_begin(cg, "__lang_rt_str_cmp");
    if (idx < 0) return;
    RvLabel have_min = cg_new_label(cg);
    RvLabel loop = cg_new_label(cg);
    RvLabel prefix_eq = cg_new_label(cg);
    RvLabel less = cg_new_label(cg);
    RvLabel greater = cg_new_label(cg);
    if (cg->failed) return;
    TRY(cg, rv_ld(cg->code, RV_T0, RV_A0, 0));
    TRY(cg, rv_ld(cg->code, RV_T1, RV_A0, 8));
    TRY(cg, rv_ld(cg->code, RV_T2, RV_A1, 0));
    TRY(cg, rv_ld(cg->code, RV_T3, RV_A1, 8));
    TRY(cg, rv_mv(cg->code, RV_T4, RV_T1));
    TRY(cg, rv_bltu(cg->code, RV_T1, RV_T3, have_min));
    TRY(cg, rv_mv(cg->code, RV_T4, RV_T3));
    bind_label(cg, have_min);
    TRY(cg, rv_li(cg->code, RV_T5, 0u));
    bind_label(cg, loop);
    TRY(cg, rv_bgeu(cg->code, RV_T5, RV_T4, prefix_eq));
    TRY(cg, rv_add(cg->code, RV_A2, RV_T0, RV_T5));
    TRY(cg, rv_lbu(cg->code, RV_A2, RV_A2, 0));
    TRY(cg, rv_add(cg->code, RV_A3, RV_T2, RV_T5));
    TRY(cg, rv_lbu(cg->code, RV_A3, RV_A3, 0));
    TRY(cg, rv_bltu(cg->code, RV_A2, RV_A3, less));
    TRY(cg, rv_bltu(cg->code, RV_A3, RV_A2, greater));
    TRY(cg, rv_addi(cg->code, RV_T5, RV_T5, 1));
    TRY(cg, rv_jal(cg->code, RV_ZERO, loop));
    bind_label(cg, prefix_eq);
    TRY(cg, rv_bltu(cg->code, RV_T1, RV_T3, less));
    TRY(cg, rv_bltu(cg->code, RV_T3, RV_T1, greater));
    TRY(cg, rv_li(cg->code, RV_A0, 0u));
    TRY(cg, rv_ret(cg->code));
    bind_label(cg, less);
    TRY(cg, rv_li(cg->code, RV_A0, (uint64_t)-1));
    TRY(cg, rv_ret(cg->code));
    bind_label(cg, greater);
    TRY(cg, rv_li(cg->code, RV_A0, 1u));
    TRY(cg, rv_ret(cg->code));
    helper_end(cg, idx);
}

static void emit_rt_init(Cg *cg, const LangIrModule *mod) {
    int idx = helper_begin(cg, "__lang_rt_init");
    if (idx < 0) return;
    for (size_t i = 0; i < mod->n_strings; i++) {
        char data_name[64];
        char desc_name[64];
        (void)snprintf(data_name, sizeof(data_name), "lang_str_data_%zu", i);
        (void)snprintf(desc_name, sizeof(desc_name), "lang_str_desc_%zu", i);
        materialize_symbol(cg, RV_T0, data_name);
        if (cg->failed) return;
        materialize_symbol(cg, RV_T1, desc_name);
        if (cg->failed) return;
        TRY(cg, rv_sd(cg->code, RV_T0, RV_T1, 0));
        TRY(cg, rv_li(cg->code, RV_T0, (uint64_t)mod->strings[i].len));
        TRY(cg, rv_sd(cg->code, RV_T0, RV_T1, 8));
    }
    if (mod->has_init) {
        char init_name[160];
        fn_symbol_name(mod, mod->init_func, init_name, sizeof(init_name));
        /* Tail-jump to the module global initializer so its `ret` returns
         * directly to the _start/linker-generated startup caller. */
        TRY(cg, rv_jal_symbol(cg->code, RV_ZERO, init_name, 0));
    } else {
        TRY(cg, rv_ret(cg->code));
    }
    helper_end(cg, idx);
}

static void emit_runtime_helpers(Cg *cg, const LangIrModule *mod) {
    emit_rt_mul128(cg);
    emit_rt_udivmod(cg);
    emit_rt_sdivmod(cg);
    emit_rt_mul_i64_checked(cg);
    if (!cg->shared_runtime) {
        emit_rt_write(cg);
        emit_rt_alloc(cg);
        emit_rt_print_u64(cg);
        emit_rt_print_i64(cg);
        emit_rt_print_u32(cg);
        emit_rt_print_i32(cg);
        emit_rt_print_bool(cg);
        emit_rt_str_concat(cg);
    }
    emit_rt_str_eq(cg);
    emit_rt_str_cmp(cg);
    emit_rt_init(cg, mod);
}

/* ---------------------------------------------------------------------- */
/* Trap blocks and startup                                                */
/* ---------------------------------------------------------------------- */

static void emit_trap_block(Cg *cg, RvLabel label, const char *msg_sym,
                            size_t msg_len, unsigned exit_code) {
    if (cg->failed) return;
    bind_label(cg, label);
    materialize_symbol(cg, RV_A1, msg_sym);
    if (cg->failed) return;
    TRY(cg, rv_li(cg->code, RV_A0, 2u));
    TRY(cg, rv_li(cg->code, RV_A2, (uint64_t)msg_len));
    TRY(cg, rv_li(cg->code, RV_A7, 64u));
    TRY(cg, rv_ecall(cg->code));
    TRY(cg, rv_li(cg->code, RV_A0, (uint64_t)exit_code));
    TRY(cg, rv_li(cg->code, RV_A7, 94u));
    TRY(cg, rv_ecall(cg->code));
    TRY(cg, rv_ebreak(cg->code));
}

static void emit_shared_fatal_block(Cg *cg, RvLabel label,
                                    const char *msg_sym) {
    if (cg->failed) return;
    bind_label(cg, label);
    materialize_symbol(cg, RV_A0, msg_sym);
    if (cg->failed) return;
    TRY(cg, rv_jal_symbol(cg->code, RV_ZERO, "lang_rt_fatal", 0));
}

static void emit_shared_trap_block(Cg *cg, RvLabel label,
                                   const char *code_sym,
                                   const char *msg_sym) {
    if (cg->failed) return;
    bind_label(cg, label);
    materialize_symbol(cg, RV_A0, code_sym);
    if (cg->failed) return;
    materialize_symbol(cg, RV_A1, msg_sym);
    if (cg->failed) return;
    TRY(cg, rv_jal_symbol(cg->code, RV_ZERO, "lang_rt_trap", 0));
}

static void emit_traps(Cg *cg) {
    cg->cur_fn = "__lang_traps";
    cg->cur_pos = SIZE_MAX;
    if (cg->shared_runtime) {
        bind_label(cg, cg->trap_r0001);
        TRY(cg, rv_jal_symbol(cg->code, RV_ZERO,
                              "lang_rt_trap_bounds", 0));
        bind_label(cg, cg->trap_r0002);
        TRY(cg, rv_jal_symbol(cg->code, RV_ZERO,
                              "lang_rt_trap_overflow", 0));
        bind_label(cg, cg->trap_r0003);
        TRY(cg, rv_jal_symbol(cg->code, RV_ZERO,
                              "lang_rt_trap_divzero", 0));
        emit_shared_fatal_block(cg, cg->trap_assert, "lang_msg_assert");
        emit_shared_fatal_block(cg, cg->trap_oom, "lang_msg_oom");
        emit_shared_trap_block(cg, cg->trap_cast, "lang_code_R0002",
                               "lang_msg_cast_range");
        emit_shared_trap_block(cg, cg->trap_contract, "lang_code_R0004",
                               "lang_msg_R0004");
        emit_shared_trap_block(cg, cg->trap_null, "lang_code_R0005",
                               "lang_msg_R0005");
        emit_shared_trap_block(cg, cg->trap_dangling_view, "lang_code_R0007",
                               "lang_msg_R0007");
        emit_shared_trap_block(cg, cg->trap_readonly_view, "lang_code_R0008",
                               "lang_msg_R0008");
        return;
    }
    emit_trap_block(cg, cg->trap_r0001, "lang_msg_R0001",
                    sizeof(k_msg_r0001) - 1u, 101u);
    emit_trap_block(cg, cg->trap_r0002, "lang_msg_R0002",
                    sizeof(k_msg_r0002) - 1u, 101u);
    emit_trap_block(cg, cg->trap_cast, "lang_msg_cast_range",
                    sizeof(k_msg_cast) - 1u, 101u);
    emit_trap_block(cg, cg->trap_r0003, "lang_msg_R0003",
                    sizeof(k_msg_r0003) - 1u, 101u);
    emit_trap_block(cg, cg->trap_contract, "lang_msg_R0004",
                    sizeof(k_msg_contract) - 1u, 101u);
    emit_trap_block(cg, cg->trap_assert, "lang_msg_assert",
                    sizeof(k_msg_assert) - 1u, 1u);
    emit_trap_block(cg, cg->trap_oom, "lang_msg_oom",
                    sizeof(k_msg_oom) - 1u, 1u);
    emit_trap_block(cg, cg->trap_null, "lang_msg_R0005",
                    sizeof(k_msg_null) - 1u, 101u);
    emit_trap_block(cg, cg->trap_dangling_view, "lang_msg_R0007",
                    sizeof(k_msg_dangling_view) - 1u, 101u);
    emit_trap_block(cg, cg->trap_readonly_view, "lang_msg_R0008",
                    sizeof(k_msg_readonly_view) - 1u, 101u);
}

static void emit_start(Cg *cg, const LangIrModule *mod, size_t main_idx) {
    cg->cur_fn = "_start";
    cg->cur_pos = SIZE_MAX;
    int idx = fsym_add(cg, "_start", rv_code_size(cg->code));
    if (idx < 0) return;
    if (rv_asm_symbol(cg->code, "_start") != RV_OK) {
        cg_failf(cg, "failed to emit _start assembly symbol");
        return;
    }
    TRY(cg, rv_andi(cg->code, RV_SP, RV_SP, -16));
    TRY(cg, rv_jal_symbol(cg->code, RV_RA, "__lang_rt_init", 0));
    char main_name[160];
    fn_symbol_name(mod, main_idx, main_name, sizeof(main_name));
    TRY(cg, rv_jal_symbol(cg->code, RV_RA, main_name, 0));
    if (mod->funcs[main_idx].ret_type == LIR_T_VOID) {
        TRY(cg, rv_li(cg->code, RV_A0, 0u));
    }
    TRY(cg, rv_li(cg->code, RV_A7, 94u));
    TRY(cg, rv_ecall(cg->code));
    TRY(cg, rv_ebreak(cg->code));
    helper_end(cg, idx);
}

/* ---------------------------------------------------------------------- */
/* Module build                                                           */
/* ---------------------------------------------------------------------- */

static int find_main(const LangIrModule *mod) {
    for (size_t i = 0; i < mod->n_funcs; i++) {
        if (!mod->funcs[i].is_extern && mod->funcs[i].name != NULL &&
            strcmp(mod->funcs[i].name, "main") == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void cg_free(Cg *cg) {
    if (cg->code != NULL) rv_code_free(cg->code);
    buf_free(&cg->rodata);
    for (size_t i = 0; i < cg->n_dsyms; i++) free(cg->dsyms[i].name);
    free(cg->dsyms);
    for (size_t i = 0; i < cg->n_fsyms; i++) free(cg->fsyms[i].name);
    free(cg->fsyms);
    for (size_t i = 0; i < cg->n_dfuncs; i++) {
        free(cg->dfuncs[i].name);
        free(cg->dfuncs[i].params);
        free(cg->dfuncs[i].locals);
        free_lex_blocks(cg->dfuncs[i].blocks, cg->dfuncs[i].n_blocks);
    }
    free(cg->dfuncs);
    free(cg->dline_rows);
    free(cg->dline_ends);
    if (cg->type_pool != NULL) dwarf_type_pool_free(cg->type_pool);
    free(cg->type_map);
    memset(cg, 0, sizeof(*cg));
}

static int cg_build(const LangIrModule *mod, LangIrIssueList *issues, Cg *cg,
                    int include_startup, int need_main, int shared_runtime) {
    memset(cg, 0, sizeof(*cg));
    cg->mod = mod;
    cg->issues = issues;
    cg->shared_runtime = shared_runtime;
    cg->source_path = mod != NULL ? mod->source_path : NULL;
    cg->code = rv_code_new();
    if (cg->code == NULL) {
        rv_issue(issues, NULL, SIZE_MAX, "out of memory creating code buffer");
        return 1;
    }
    cg->trap_r0001 = cg_new_label(cg);
    cg->trap_r0002 = cg_new_label(cg);
    cg->trap_cast = cg_new_label(cg);
    cg->trap_r0003 = cg_new_label(cg);
    cg->trap_contract = cg_new_label(cg);
    cg->trap_assert = cg_new_label(cg);
    cg->trap_oom = cg_new_label(cg);
    cg->trap_null = cg_new_label(cg);
    cg->trap_dangling_view = cg_new_label(cg);
    cg->trap_readonly_view = cg_new_label(cg);
    cg_init_data(cg, mod);
    cg_init_type_pool(cg, mod);
    if (cg->failed) goto fail;
    int main_idx = find_main(mod);
    if ((need_main || include_startup) && main_idx < 0) {
        rv_issue(issues, NULL, SIZE_MAX,
                 "cannot emit direct riscv64: missing main function");
        cg_free(cg);
        return 1;
    }
    if (cg->failed) goto fail;
    for (size_t fi = 0; fi < mod->n_funcs; fi++) {
        if (mod->funcs[fi].is_extern) continue;
        FnAnalysis an;
        if (analyze_function(mod, &mod->funcs[fi], &an, issues) != 0) {
            goto fail;
        }
        emit_function(cg, mod, fi, &an);
        analysis_free(&an);
        if (cg->failed) goto fail;
    }
    emit_runtime_helpers(cg, mod);
    if (cg->failed) goto fail;
    emit_traps(cg);
    if (cg->failed) goto fail;
    if (include_startup) {
        emit_start(cg, mod, (size_t)main_idx);
        if (cg->failed) goto fail;
    }
    return 0;
fail:
    cg_free(cg);
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Assembly writer                                                        */
/* ---------------------------------------------------------------------- */

static int write_asm_data(Cg *cg, FILE *out) {
    if (cg->rodata.len > 0u) {
        if (fputs(".section .rodata\n", out) == EOF) return -1;
        for (size_t i = 0; i < cg->n_dsyms; i++) {
            const DataSym *d = &cg->dsyms[i];
            if (d->sec != DS_RODATA) continue;
            if (fprintf(out, "%s:\n", d->name) < 0) return -1;
            for (size_t k = 0; k < d->size; k++) {
                if (k % 16u == 0u) {
                    if (fputs("\t.byte ", out) == EOF) return -1;
                } else if (fputs(", ", out) == EOF) {
                    return -1;
                }
                if (fprintf(out, "0x%02x", cg->rodata.data[d->off + k]) < 0)
                    return -1;
                if (k % 16u == 15u || k + 1u == d->size) {
                    if (fputc('\n', out) == EOF) return -1;
                }
            }
        }
    }
    if (cg->bss_len > 0u) {
        if (fputs(".section .bss\n\t.balign 8\n", out) == EOF) return -1;
        size_t cursor = 0;
        for (size_t i = 0; i < cg->n_dsyms; i++) {
            const DataSym *d = &cg->dsyms[i];
            if (d->sec != DS_BSS) continue;
            if (d->off > cursor) {
                if (fprintf(out, "\t.zero %zu\n", d->off - cursor) < 0)
                    return -1;
                cursor = d->off;
            }
            if (fprintf(out, "%s:\n", d->name) < 0) return -1;
            if (d->size > 0u && fprintf(out, "\t.zero %zu\n", d->size) < 0)
                return -1;
            cursor = d->off + d->size;
        }
    }
    if (fputs(".section .note.GNU-stack,\"\",@progbits\n", out) == EOF)
        return -1;
    return 0;
}

static size_t align_up(size_t n, size_t a) {
    if (a == 0) return n;
    size_t rem = n % a;
    return rem == 0 ? n : n + (a - rem);
}

static int build_symbol_values(Cg *cg, uint64_t code_base,
                               uint64_t ro_base, uint64_t bss_base,
                               RvSymVal **out_syms, size_t *out_n) {
    size_t n = cg->n_fsyms + cg->n_dsyms;
    RvSymVal *syms = (RvSymVal *)calloc(n == 0 ? 1u : n, sizeof(RvSymVal));
    if (syms == NULL) {
        cg_failf(cg, "out of memory building symbol values");
        return -1;
    }
    size_t k = 0;
    for (size_t i = 0; i < cg->n_fsyms; i++) {
        syms[k].name = cg->fsyms[i].name;
        syms[k].value = code_base + (uint64_t)cg->fsyms[i].off;
        k++;
    }
    for (size_t i = 0; i < cg->n_dsyms; i++) {
        syms[k].name = cg->dsyms[i].name;
        uint64_t base = cg->dsyms[i].sec == DS_RODATA ? ro_base : bss_base;
        syms[k].value = base + (uint64_t)cg->dsyms[i].off;
        k++;
    }
    *out_syms = syms;
    *out_n = k;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* ELF64 relocatable object writer                                        */
/* ---------------------------------------------------------------------- */

static int rv_emit_debug_rela(Buf *out, const DwarfRelocList *rl,
                              const uint32_t symmap[DWARF_RELOC_TARGET_COUNT]) {
    if (rl == NULL) return 0;
    for (size_t i = 0; i < rl->n; i++) {
        const DwarfReloc *dr = &rl->v[i];
        if ((int)dr->target < 0 ||
            dr->target >= DWARF_RELOC_TARGET_COUNT ||
            symmap[dr->target] == 0u) {
            return -1;
        }
        if (dr->size != 4u && dr->size != 8u) {
            return -1;
        }
        uint32_t rtype = dr->size == 4u ? 1u : 2u; /* R_RISCV_32 / 64 */
        uint64_t info = ((uint64_t)symmap[dr->target] << 32) |
                        (uint64_t)rtype;
        if (buf_u64(out, (uint64_t)dr->offset) != 0 ||
            buf_u64(out, info) != 0 ||
            buf_u64(out, dr->addend) != 0) {
            return -1;
        }
    }
    return 0;
}

static int emit_object_elf(Cg *cg, uint8_t **out_buf, size_t *out_len) {
    uint8_t *text = NULL;
    size_t text_len = 0;
    RvReloc *relocs = NULL;
    size_t nrel = 0;
    char **extra = NULL;
    size_t nextra = 0;
    uint8_t *debug_data = NULL;
    size_t debug_len = 0;
    DwarfSections dw;
    DwarfRelocList line_relocs;
    memset(&dw, 0, sizeof(dw));
    memset(&line_relocs, 0, sizeof(line_relocs));
    uint32_t *name_off = NULL;
    Buf strtab = {0};
    Buf symtab = {0};
    Buf rela = {0};
    Buf rela_dline = {0};
    Buf rela_dinfo = {0};
    Buf rela_eh = {0};
    Buf shstr = {0};
    Buf file = {0};
    char err[128];
    err[0] = '\0';
    int frc = rv_code_finalize(cg->code, 0u, NULL, 0u, 1, &text, &text_len,
                               &relocs, &nrel, err, sizeof(err));
    if (frc != RV_OK) {
        rv_issue(cg->issues, cg->cur_fn, cg->cur_pos,
                 "finalizing RV64I object failed: %s",
                 err[0] != '\0' ? err : "unknown error");
        return 1;
    }
    if (cg_build_debug_line(cg, 0, 0u, &debug_data, &debug_len) != 0) {
        goto fail;
    }
    if (cg_build_dwarf_sections(cg, 0, 0u, &dw) != 0) {
        goto fail;
    }
    if (debug_len > 0u &&
        dwarf_line_collect_relocs(debug_data, debug_len, &line_relocs) != 0) {
        rv_issue(cg->issues, cg->cur_fn, cg->cur_pos,
                 "failed to collect .debug_line relocations");
        goto fail;
    }
    unsigned idx_text = 1u, idx_ro = 2u, idx_data = 3u, idx_bss = 4u;
    unsigned idx_rela_text = 5u;
    unsigned idx_symtab = 6u, idx_strtab = 7u, idx_shstr = 8u, idx_note = 9u;
    unsigned idx_dline = 10u, idx_dinfo = 11u, idx_dabbrev = 12u;
    unsigned idx_dstr = 13u, idx_eh = 14u;
    unsigned next = 15u;
    int idx_rela_dline = line_relocs.n > 0u ? (int)next++ : -1;
    int idx_rela_dinfo = dw.info_relocs.n > 0u ? (int)next++ : -1;
    int idx_rela_eh = dw.eh_frame_relocs.n > 0u ? (int)next++ : -1;
    size_t nsec = (size_t)next;
    if (nsec > 20u) goto fail;
    size_t first_dsym = 1u + 4u + 5u;
    size_t first_fsym = first_dsym + cg->n_dsyms;
    if (nrel > 0u) {
        extra = (char **)calloc(nrel, sizeof(char *));
        if (extra == NULL) goto oom;
        for (size_t i = 0; i < nrel; i++) {
            const char *nm = relocs[i].symbol;
            int found = 0;
            for (size_t d = 0; d < cg->n_dsyms && !found; d++) {
                if (strcmp(cg->dsyms[d].name, nm) == 0) found = 1;
            }
            for (size_t f = 0; f < cg->n_fsyms && !found; f++) {
                if (strcmp(cg->fsyms[f].name, nm) == 0) found = 1;
            }
            for (size_t e = 0; e < nextra && !found; e++) {
                if (strcmp(extra[e], nm) == 0) found = 1;
            }
            if (!found) extra[nextra++] = relocs[i].symbol;
        }
    }
    size_t nsyms = first_fsym + cg->n_fsyms + nextra;
    name_off = (uint32_t *)calloc(nsyms, sizeof(uint32_t));
    if (name_off == NULL || buf_u8(&strtab, 0) != 0) goto oom;
    for (size_t i = 0; i < cg->n_dsyms; i++) {
        size_t idx = first_dsym + i;
        name_off[idx] = (uint32_t)strtab.len;
        if (buf_str(&strtab, cg->dsyms[i].name) != 0 ||
            buf_u8(&strtab, 0) != 0)
            goto oom;
    }
    for (size_t i = 0; i < cg->n_fsyms; i++) {
        size_t idx = first_fsym + i;
        name_off[idx] = (uint32_t)strtab.len;
        if (buf_str(&strtab, cg->fsyms[i].name) != 0 ||
            buf_u8(&strtab, 0) != 0)
            goto oom;
    }
    for (size_t i = 0; i < nextra; i++) {
        size_t idx = first_fsym + cg->n_fsyms + i;
        name_off[idx] = (uint32_t)strtab.len;
        if (buf_str(&strtab, extra[i]) != 0 || buf_u8(&strtab, 0) != 0)
            goto oom;
    }
    for (unsigned i = 0; i < 24u; i++) {
        if (buf_u8(&symtab, 0) != 0) goto oom;
    }
    for (unsigned i = 0; i < 4u; i++) {
        if (buf_u32(&symtab, 0u) != 0 ||
            buf_u8(&symtab, 0x03u) != 0 || /* STB_LOCAL | STT_SECTION */
            buf_u8(&symtab, 0u) != 0 ||
            buf_u16(&symtab, (uint16_t)(1u + i)) != 0 ||
            buf_u64(&symtab, 0u) != 0 || buf_u64(&symtab, 0u) != 0)
            goto oom;
    }
    {
        const unsigned dbg_shndx[5] = {idx_dline, idx_dinfo, idx_dabbrev,
                                       idx_dstr, idx_eh};
        for (unsigned i = 0; i < 5u; i++) {
            if (buf_u32(&symtab, 0u) != 0 ||
                buf_u8(&symtab, 0x03u) != 0 ||
                buf_u8(&symtab, 0u) != 0 ||
                buf_u16(&symtab, (uint16_t)dbg_shndx[i]) != 0 ||
                buf_u64(&symtab, 0u) != 0 || buf_u64(&symtab, 0u) != 0)
                goto oom;
        }
    }
    for (size_t i = 0; i < cg->n_dsyms; i++) {
        size_t idx = first_dsym + i;
        const DataSym *d = &cg->dsyms[i];
        if (buf_u32(&symtab, name_off[idx]) != 0 ||
            buf_u8(&symtab, 0x01u) != 0 || /* STB_LOCAL | STT_OBJECT */
            buf_u8(&symtab, 0u) != 0 ||
            buf_u16(&symtab, d->sec == DS_RODATA ? (uint16_t)idx_ro
                                                 : (uint16_t)idx_bss) != 0 ||
            buf_u64(&symtab, (uint64_t)d->off) != 0 ||
            buf_u64(&symtab, (uint64_t)d->size) != 0)
            goto oom;
    }
    for (size_t i = 0; i < cg->n_fsyms; i++) {
        size_t idx = first_fsym + i;
        const FuncSym *f = &cg->fsyms[i];
        if (buf_u32(&symtab, name_off[idx]) != 0 ||
            buf_u8(&symtab, 0x12u) != 0 || /* STB_GLOBAL | STT_FUNC */
            buf_u8(&symtab, 0u) != 0 || buf_u16(&symtab, (uint16_t)idx_text) != 0 ||
            buf_u64(&symtab, (uint64_t)f->off) != 0 ||
            buf_u64(&symtab, (uint64_t)f->size) != 0)
            goto oom;
    }
    for (size_t i = 0; i < nextra; i++) {
        size_t idx = first_fsym + cg->n_fsyms + i;
        if (buf_u32(&symtab, name_off[idx]) != 0 ||
            buf_u8(&symtab, 0x10u) != 0 || /* STB_GLOBAL | STT_NOTYPE */
            buf_u8(&symtab, 0u) != 0 || buf_u16(&symtab, 0u) != 0 ||
            buf_u64(&symtab, 0u) != 0 || buf_u64(&symtab, 0u) != 0)
            goto oom;
    }
    for (size_t i = 0; i < nrel; i++) {
        int symidx = -1;
        for (size_t d = 0; d < cg->n_dsyms; d++) {
            if (strcmp(cg->dsyms[d].name, relocs[i].symbol) == 0) {
                symidx = (int)(first_dsym + d);
                break;
            }
        }
        if (symidx < 0) {
            for (size_t f = 0; f < cg->n_fsyms; f++) {
                if (strcmp(cg->fsyms[f].name, relocs[i].symbol) == 0) {
                    symidx = (int)(first_fsym + f);
                    break;
                }
            }
        }
        if (symidx < 0) {
            for (size_t e = 0; e < nextra; e++) {
                if (strcmp(extra[e], relocs[i].symbol) == 0) {
                    symidx = (int)(first_fsym + cg->n_fsyms + e);
                    break;
                }
            }
        }
        if (symidx < 0) {
            rv_issue(cg->issues, cg->cur_fn, cg->cur_pos,
                     "relocation references unknown symbol '%s'",
                     relocs[i].symbol);
            goto fail;
        }
        uint64_t info = ((uint64_t)(uint32_t)symidx << 32) |
                        (uint64_t)relocs[i].type;
        if (buf_u64(&rela, (uint64_t)relocs[i].offset) != 0 ||
            buf_u64(&rela, info) != 0 ||
            buf_u64(&rela, (uint64_t)relocs[i].addend) != 0)
            goto oom;
    }
    {
        uint32_t symmap[DWARF_RELOC_TARGET_COUNT] = {0};
        symmap[DWARF_RELOC_TEXT] = 1u; /* .text section symbol */
        symmap[DWARF_RELOC_ABBREV] = 1u + 4u + 2u;
        symmap[DWARF_RELOC_STR] = 1u + 4u + 3u;
        symmap[DWARF_RELOC_LINE] = 1u + 4u + 0u;
        if (rv_emit_debug_rela(&rela_dline, &line_relocs, symmap) != 0 ||
            rv_emit_debug_rela(&rela_dinfo, &dw.info_relocs, symmap) != 0 ||
            rv_emit_debug_rela(&rela_eh, &dw.eh_frame_relocs, symmap) != 0) {
            rv_issue(cg->issues, cg->cur_fn, cg->cur_pos,
                     "failed to encode RISC-V DWARF relocations");
            goto fail;
        }
    }
    if (buf_u8(&shstr, 0) != 0) goto oom;
    const char *sec_name_str[20];
    memset(sec_name_str, 0, sizeof(sec_name_str));
    sec_name_str[idx_text] = ".text";
    sec_name_str[idx_ro] = ".rodata";
    sec_name_str[idx_data] = ".data";
    sec_name_str[idx_bss] = ".bss";
    sec_name_str[idx_rela_text] = ".rela.text";
    sec_name_str[idx_symtab] = ".symtab";
    sec_name_str[idx_strtab] = ".strtab";
    sec_name_str[idx_shstr] = ".shstrtab";
    sec_name_str[idx_note] = ".note.GNU-stack";
    sec_name_str[idx_dline] = ".debug_line";
    sec_name_str[idx_dinfo] = ".debug_info";
    sec_name_str[idx_dabbrev] = ".debug_abbrev";
    sec_name_str[idx_dstr] = ".debug_str";
    sec_name_str[idx_eh] = ".eh_frame";
    if (idx_rela_dline >= 0)
        sec_name_str[idx_rela_dline] = ".rela.debug_line";
    if (idx_rela_dinfo >= 0)
        sec_name_str[idx_rela_dinfo] = ".rela.debug_info";
    if (idx_rela_eh >= 0)
        sec_name_str[idx_rela_eh] = ".rela.eh_frame";
    uint32_t sec_name_off[20] = {0};
    for (size_t i = 1; i < nsec; i++) {
        if (sec_name_str[i] == NULL) goto fail;
        sec_name_off[i] = (uint32_t)shstr.len;
        if (buf_str(&shstr, sec_name_str[i]) != 0 ||
            buf_u8(&shstr, 0) != 0)
            goto oom;
    }
    if (buf_zeros(&file, 64u) != 0) goto oom_file;
    size_t text_off = align_up(file.len, 4u);
    if (buf_zeros(&file, text_off - file.len) != 0 ||
        buf_append(&file, text, text_len) != 0)
        goto oom_file;
    size_t ro_off = file.len;
    if (buf_append(&file, cg->rodata.data, cg->rodata.len) != 0) goto oom_file;
    size_t data_off = align_up(file.len, 8u);
    if (buf_zeros(&file, data_off - file.len) != 0) goto oom_file;
    size_t bss_off = file.len;
    size_t rela_off = align_up(file.len, 8u);
    if (buf_zeros(&file, rela_off - file.len) != 0 ||
        buf_append(&file, rela.data, rela.len) != 0)
        goto oom_file;
    size_t dline_off = file.len;
    if (buf_append(&file, debug_data, debug_len) != 0) goto oom_file;
    size_t dinfo_off = file.len;
    if (buf_append(&file, dw.info, dw.info_len) != 0) goto oom_file;
    size_t dabbrev_off = file.len;
    if (buf_append(&file, dw.abbrev, dw.abbrev_len) != 0) goto oom_file;
    size_t dstr_off = file.len;
    if (buf_append(&file, dw.str, dw.str_len) != 0) goto oom_file;
    size_t eh_off = align_up(file.len, 8u);
    if (buf_zeros(&file, eh_off - file.len) != 0 ||
        buf_append(&file, dw.eh_frame, dw.eh_frame_len) != 0)
        goto oom_file;
    size_t rela_dline_off = 0u;
    if (idx_rela_dline >= 0) {
        rela_dline_off = align_up(file.len, 8u);
        if (buf_zeros(&file, rela_dline_off - file.len) != 0 ||
            buf_append(&file, rela_dline.data, rela_dline.len) != 0)
            goto oom_file;
    }
    size_t rela_dinfo_off = 0u;
    if (idx_rela_dinfo >= 0) {
        rela_dinfo_off = align_up(file.len, 8u);
        if (buf_zeros(&file, rela_dinfo_off - file.len) != 0 ||
            buf_append(&file, rela_dinfo.data, rela_dinfo.len) != 0)
            goto oom_file;
    }
    size_t rela_eh_off = 0u;
    if (idx_rela_eh >= 0) {
        rela_eh_off = align_up(file.len, 8u);
        if (buf_zeros(&file, rela_eh_off - file.len) != 0 ||
            buf_append(&file, rela_eh.data, rela_eh.len) != 0)
            goto oom_file;
    }
    size_t symtab_off = align_up(file.len, 8u);
    if (buf_zeros(&file, symtab_off - file.len) != 0 ||
        buf_append(&file, symtab.data, symtab.len) != 0)
        goto oom_file;
    size_t strtab_off = file.len;
    if (buf_append(&file, strtab.data, strtab.len) != 0) goto oom_file;
    size_t shstr_off = file.len;
    if (buf_append(&file, shstr.data, shstr.len) != 0) goto oom_file;
    size_t note_off = file.len;
    size_t shoff = align_up(file.len, 8u);
    if (buf_zeros(&file, shoff - file.len) != 0 ||
        buf_zeros(&file, nsec * 64u) != 0)
        goto oom_file;
    uint8_t *h = file.data;
    h[0] = 0x7fu; h[1] = 'E'; h[2] = 'L'; h[3] = 'F';
    h[4] = 2; h[5] = 1; h[6] = 1;
    put_u16(h + 16, 1u);      /* ET_REL */
    put_u16(h + 18, 243u);    /* EM_RISCV */
    put_u32(h + 20, 1u);
    put_u64(h + 24, 0u);
    put_u64(h + 32, 0u);
    put_u64(h + 40, (uint64_t)shoff);
    put_u32(h + 48, 0u);
    put_u16(h + 52, 64u);
    put_u16(h + 54, 0u);
    put_u16(h + 56, 0u);
    put_u16(h + 58, 64u);
    put_u16(h + 60, (uint16_t)nsec);
    put_u16(h + 62, (uint16_t)idx_shstr);
    struct Shdr {
        unsigned idx;
        uint32_t type;
        uint64_t flags, addr, off, size, align, entsize;
        uint32_t link, info;
    } sh[20];
    size_t nsh = 0u;
#define RV_ADD_SH(idx_, type_, flags_, off_, size_, align_, entsize_, link_, info_) \
    do { \
        sh[nsh].idx = (idx_); sh[nsh].type = (type_); sh[nsh].flags = (flags_); \
        sh[nsh].addr = 0u; sh[nsh].off = (off_); sh[nsh].size = (size_); \
        sh[nsh].align = (align_); sh[nsh].entsize = (entsize_); \
        sh[nsh].link = (link_); sh[nsh].info = (info_); nsh++; \
    } while (0)
    RV_ADD_SH(idx_text, 1u, 6u, (uint64_t)text_off, (uint64_t)text_len,
              4u, 0u, 0u, 0u);
    RV_ADD_SH(idx_ro, 1u, 2u, (uint64_t)ro_off,
              (uint64_t)cg->rodata.len, 1u, 0u, 0u, 0u);
    RV_ADD_SH(idx_data, 1u, 3u, (uint64_t)data_off, 0u, 8u, 0u, 0u, 0u);
    RV_ADD_SH(idx_bss, 8u, 3u, (uint64_t)bss_off, (uint64_t)cg->bss_len,
              8u, 0u, 0u, 0u);
    RV_ADD_SH(idx_rela_text, 4u, 0u, (uint64_t)rela_off,
              (uint64_t)rela.len, 8u, 24u, idx_symtab, idx_text);
    RV_ADD_SH(idx_symtab, 2u, 0u, (uint64_t)symtab_off,
              (uint64_t)symtab.len, 8u, 24u, idx_strtab,
              (uint32_t)first_fsym);
    RV_ADD_SH(idx_strtab, 3u, 0u, (uint64_t)strtab_off,
              (uint64_t)strtab.len, 1u, 0u, 0u, 0u);
    RV_ADD_SH(idx_shstr, 3u, 0u, (uint64_t)shstr_off,
              (uint64_t)shstr.len, 1u, 0u, 0u, 0u);
    RV_ADD_SH(idx_note, 1u, 0u, (uint64_t)note_off, 0u, 1u, 0u, 0u, 0u);
    RV_ADD_SH(idx_dline, 1u, 0u, (uint64_t)dline_off, (uint64_t)debug_len,
              1u, 0u, 0u, 0u);
    RV_ADD_SH(idx_dinfo, 1u, 0u, (uint64_t)dinfo_off,
              (uint64_t)dw.info_len, 1u, 0u, 0u, 0u);
    RV_ADD_SH(idx_dabbrev, 1u, 0u, (uint64_t)dabbrev_off,
              (uint64_t)dw.abbrev_len, 1u, 0u, 0u, 0u);
    RV_ADD_SH(idx_dstr, 1u, 0u, (uint64_t)dstr_off,
              (uint64_t)dw.str_len, 1u, 0u, 0u, 0u);
    RV_ADD_SH(idx_eh, 1u, 0u, (uint64_t)eh_off,
              (uint64_t)dw.eh_frame_len, 8u, 0u, 0u, 0u);
    if (idx_rela_dline >= 0) {
        RV_ADD_SH((unsigned)idx_rela_dline, 4u, 0x40u,
                  (uint64_t)rela_dline_off, (uint64_t)rela_dline.len, 8u,
                  24u, idx_symtab, idx_dline);
    }
    if (idx_rela_dinfo >= 0) {
        RV_ADD_SH((unsigned)idx_rela_dinfo, 4u, 0x40u,
                  (uint64_t)rela_dinfo_off, (uint64_t)rela_dinfo.len, 8u,
                  24u, idx_symtab, idx_dinfo);
    }
    if (idx_rela_eh >= 0) {
        RV_ADD_SH((unsigned)idx_rela_eh, 4u, 0x40u,
                  (uint64_t)rela_eh_off, (uint64_t)rela_eh.len, 8u,
                  24u, idx_symtab, idx_eh);
    }
#undef RV_ADD_SH
    for (size_t i = 0; i < nsh; i++) {
        uint8_t *q = file.data + shoff + (size_t)sh[i].idx * 64u;
        put_u32(q + 0, sec_name_off[sh[i].idx]);
        put_u32(q + 4, sh[i].type);
        put_u64(q + 8, sh[i].flags);
        put_u64(q + 16, sh[i].addr);
        put_u64(q + 24, sh[i].off);
        put_u64(q + 32, sh[i].size);
        put_u32(q + 40, sh[i].link);
        put_u32(q + 44, sh[i].info);
        put_u64(q + 48, sh[i].align);
        put_u64(q + 56, sh[i].entsize);
    }
    free(extra);
    free(name_off);
    buf_free(&strtab);
    buf_free(&symtab);
    buf_free(&rela);
    buf_free(&rela_dline);
    buf_free(&rela_dinfo);
    buf_free(&rela_eh);
    buf_free(&shstr);
    free(text);
    rv_relocs_free(relocs, nrel);
    free(line_relocs.v);
    if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
    dwarf_sections_free(&dw);
    *out_buf = file.data;
    *out_len = file.len;
    return 0;
oom_file:
    buf_free(&file);
oom:
    rv_issue(cg->issues, cg->cur_fn, cg->cur_pos,
             "out of memory writing RISC-V object");
fail:
    free(extra);
    free(name_off);
    buf_free(&strtab);
    buf_free(&symtab);
    buf_free(&rela);
    buf_free(&rela_dline);
    buf_free(&rela_dinfo);
    buf_free(&rela_eh);
    buf_free(&shstr);
    free(text);
    rv_relocs_free(relocs, nrel);
    free(line_relocs.v);
    if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
    dwarf_sections_free(&dw);
    return 1;
}

/* ---------------------------------------------------------------------- */
/* ELF64 executable writer                                                */
/* ---------------------------------------------------------------------- */

static int emit_executable_elf(Cg *cg, uint8_t **out_buf, size_t *out_len) {
    size_t code_len = rv_code_size(cg->code);
    size_t ro_len = cg->rodata.len;
    size_t bss_len = cg->bss_len;
    unsigned phnum = bss_len > 0u ? 2u : 1u;
    size_t code_off = 64u + (size_t)phnum * 56u;
    size_t rodata_off = align_up(code_off + code_len, 8u);
    size_t rx_end = rodata_off + ro_len;
    size_t rw_off = phnum == 2u ? align_up(rx_end, 0x1000u) : rx_end;
    uint64_t base = DIRECT_RISCV64_BASE_VADDR;
    uint64_t ro_base = base + (uint64_t)rodata_off;
    uint64_t bss_base = base + (uint64_t)rw_off;
    int start_idx = -1;
    for (size_t i = 0; i < cg->n_fsyms; i++) {
        if (strcmp(cg->fsyms[i].name, "_start") == 0) {
            start_idx = (int)i;
            break;
        }
    }
    if (start_idx < 0) {
        rv_issue(cg->issues, NULL, SIZE_MAX,
                 "cannot emit direct riscv64 executable: missing _start");
        return 1;
    }
    RvSymVal *syms = NULL;
    size_t nsyms_vals = 0;
    if (build_symbol_values(cg, base + (uint64_t)code_off, ro_base, bss_base,
                            &syms, &nsyms_vals) != 0)
        return 1;
    uint8_t *text = NULL;
    size_t text_len = 0;
    RvReloc *relocs = NULL;
    size_t nrel = 0;
    char err[128];
    err[0] = '\0';
    int frc = rv_code_finalize(cg->code, base + (uint64_t)code_off, syms,
                               nsyms_vals, 0, &text, &text_len, &relocs,
                               &nrel, err, sizeof(err));
    free(syms);
    if (frc != RV_OK) {
        rv_issue(cg->issues, cg->cur_fn, cg->cur_pos,
                 "finalizing RV64I executable failed: %s",
                 err[0] != '\0' ? err : "unknown error");
        free(text);
        rv_relocs_free(relocs, nrel);
        return 1;
    }
    rv_relocs_free(relocs, nrel);
    if (text_len != code_len) {
        rv_issue(cg->issues, NULL, SIZE_MAX,
                 "finalized code size mismatch");
        free(text);
        return 1;
    }
    uint64_t entry = base + (uint64_t)code_off +
                     (uint64_t)cg->fsyms[start_idx].off;
    size_t nsyms = 1u + cg->n_dsyms + cg->n_fsyms;
    uint32_t *name_off = NULL;
    Buf strtab = {0}, symtab = {0}, shstr = {0}, file = {0};
    uint8_t *debug_data = NULL;
    size_t debug_len = 0;
    DwarfSections dw;
    memset(&dw, 0, sizeof(dw));
    uint8_t *eh_hdr = NULL;
    size_t eh_hdr_len = 0;
    if (cg_build_debug_line(cg, 1, code_off, &debug_data, &debug_len) != 0)
        goto fail;
    if (cg_build_dwarf_sections(cg, 1, code_off, &dw) != 0) goto fail;
    name_off = (uint32_t *)calloc(nsyms, sizeof(uint32_t));
    if (name_off == NULL || buf_u8(&strtab, 0) != 0) goto oom;
    for (size_t i = 0; i < cg->n_dsyms; i++) {
        size_t idx = 1u + i;
        name_off[idx] = (uint32_t)strtab.len;
        if (buf_str(&strtab, cg->dsyms[i].name) != 0 ||
            buf_u8(&strtab, 0) != 0)
            goto oom;
    }
    for (size_t i = 0; i < cg->n_fsyms; i++) {
        size_t idx = 1u + cg->n_dsyms + i;
        name_off[idx] = (uint32_t)strtab.len;
        if (buf_str(&strtab, cg->fsyms[i].name) != 0 ||
            buf_u8(&strtab, 0) != 0)
            goto oom;
    }
    for (unsigned i = 0; i < 24u; i++) {
        if (buf_u8(&symtab, 0) != 0) goto oom;
    }
    for (size_t i = 0; i < cg->n_dsyms; i++) {
        size_t idx = 1u + i;
        const DataSym *d = &cg->dsyms[i];
        uint64_t val = (d->sec == DS_RODATA ? ro_base : bss_base) +
                       (uint64_t)d->off;
        if (buf_u32(&symtab, name_off[idx]) != 0 ||
            buf_u8(&symtab, 0x01u) != 0 || buf_u8(&symtab, 0u) != 0 ||
            buf_u16(&symtab, d->sec == DS_RODATA ? 2u : 4u) != 0 ||
            buf_u64(&symtab, val) != 0 ||
            buf_u64(&symtab, (uint64_t)d->size) != 0)
            goto oom;
    }
    for (size_t i = 0; i < cg->n_fsyms; i++) {
        size_t idx = 1u + cg->n_dsyms + i;
        const FuncSym *f = &cg->fsyms[i];
        uint64_t val = base + (uint64_t)code_off + (uint64_t)f->off;
        if (buf_u32(&symtab, name_off[idx]) != 0 ||
            buf_u8(&symtab, 0x12u) != 0 || buf_u8(&symtab, 0u) != 0 ||
            buf_u16(&symtab, 1u) != 0 || buf_u64(&symtab, val) != 0 ||
            buf_u64(&symtab, (uint64_t)f->size) != 0)
            goto oom;
    }
    unsigned idx_text = 1u, idx_ro = 2u, idx_data = 3u, idx_bss = 4u;
    unsigned idx_symtab = 5u, idx_strtab = 6u, idx_shstr = 7u, idx_note = 8u;
    unsigned idx_dline = 9u, idx_dinfo = 10u, idx_dabbrev = 11u;
    unsigned idx_dstr = 12u, idx_eh = 13u, idx_eh_hdr = 14u;
    int have_eh_hdr = 0;
    size_t nsec = 14u;
    if (buf_u8(&shstr, 0) != 0) goto oom;
    const char *sec_name_str[15];
    memset(sec_name_str, 0, sizeof(sec_name_str));
    sec_name_str[idx_text] = ".text";
    sec_name_str[idx_ro] = ".rodata";
    sec_name_str[idx_data] = ".data";
    sec_name_str[idx_bss] = ".bss";
    sec_name_str[idx_symtab] = ".symtab";
    sec_name_str[idx_strtab] = ".strtab";
    sec_name_str[idx_shstr] = ".shstrtab";
    sec_name_str[idx_note] = ".note.GNU-stack";
    sec_name_str[idx_dline] = ".debug_line";
    sec_name_str[idx_dinfo] = ".debug_info";
    sec_name_str[idx_dabbrev] = ".debug_abbrev";
    sec_name_str[idx_dstr] = ".debug_str";
    sec_name_str[idx_eh] = ".eh_frame";
    sec_name_str[idx_eh_hdr] = ".eh_frame_hdr";
    uint32_t sec_name_off[15] = {0};
    for (unsigned i = 1; i < 14u; i++) {
        sec_name_off[i] = (uint32_t)shstr.len;
        if (buf_str(&shstr, sec_name_str[i]) != 0 ||
            buf_u8(&shstr, 0) != 0)
            goto oom;
    }
    if (dw.eh_frame_len > 0u && dw.eh_frame != NULL) {
        have_eh_hdr = 1;
        nsec = 15u;
        sec_name_off[idx_eh_hdr] = (uint32_t)shstr.len;
        if (buf_str(&shstr, sec_name_str[idx_eh_hdr]) != 0 ||
            buf_u8(&shstr, 0) != 0)
            goto oom;
    } else {
        idx_eh_hdr = 0u;
    }
    if (buf_zeros(&file, code_off) != 0 ||
        buf_append(&file, text, text_len) != 0)
        goto oom_file;
    if (buf_zeros(&file, rodata_off - file.len) != 0 ||
        buf_append(&file, cg->rodata.data, ro_len) != 0)
        goto oom_file;
    if (phnum == 2u) {
        if (buf_zeros(&file, rw_off - file.len) != 0) goto oom_file;
    } else if (buf_align(&file, 8u) != 0) {
        goto oom_file;
    }
    size_t dline_off = file.len;
    if (buf_append(&file, debug_data, debug_len) != 0) goto oom_file;
    size_t dinfo_off = file.len;
    if (buf_append(&file, dw.info, dw.info_len) != 0) goto oom_file;
    size_t dabbrev_off = file.len;
    if (buf_append(&file, dw.abbrev, dw.abbrev_len) != 0) goto oom_file;
    size_t dstr_off = file.len;
    if (buf_append(&file, dw.str, dw.str_len) != 0) goto oom_file;
    size_t eh_off = align_up(file.len, 8u);
    if (buf_zeros(&file, eh_off - file.len) != 0 ||
        buf_append(&file, dw.eh_frame, dw.eh_frame_len) != 0)
        goto oom_file;
    size_t eh_hdr_off = 0u;
    if (have_eh_hdr) {
        eh_hdr_off = align_up(file.len, 8u);
        uint64_t eh_vaddr = base + (uint64_t)eh_off;
        uint64_t hdr_vaddr = base + (uint64_t)eh_hdr_off;
        if (dwarf_eh_frame_hdr_build(dw.eh_frame, dw.eh_frame_len, eh_vaddr,
                                     hdr_vaddr, &eh_hdr, &eh_hdr_len) != 0 ||
            eh_hdr == NULL || eh_hdr_len == 0u) {
            rv_issue(cg->issues, NULL, SIZE_MAX,
                     "failed to build RISC-V .eh_frame_hdr section");
            goto fail;
        }
        if (buf_zeros(&file, eh_hdr_off - file.len) != 0 ||
            buf_append(&file, eh_hdr, eh_hdr_len) != 0)
            goto oom_file;
    }
    size_t symtab_off = align_up(file.len, 8u);
    if (buf_zeros(&file, symtab_off - file.len) != 0 ||
        buf_append(&file, symtab.data, symtab.len) != 0)
        goto oom_file;
    size_t strtab_off = file.len;
    if (buf_append(&file, strtab.data, strtab.len) != 0) goto oom_file;
    size_t shstr_off = file.len;
    if (buf_append(&file, shstr.data, shstr.len) != 0) goto oom_file;
    size_t note_off = file.len;
    size_t shoff = align_up(file.len, 8u);
    if (buf_zeros(&file, shoff - file.len) != 0 ||
        buf_zeros(&file, nsec * 64u) != 0)
        goto oom_file;
    uint8_t *h = file.data;
    h[0] = 0x7fu; h[1] = 'E'; h[2] = 'L'; h[3] = 'F';
    h[4] = 2; h[5] = 1; h[6] = 1;
    put_u16(h + 16, 2u);      /* ET_EXEC */
    put_u16(h + 18, 243u);    /* EM_RISCV */
    put_u32(h + 20, 1u);
    put_u64(h + 24, entry);
    put_u64(h + 32, 64u);
    put_u64(h + 40, (uint64_t)shoff);
    put_u32(h + 48, 0u);
    put_u16(h + 52, 64u);
    put_u16(h + 54, 56u);
    put_u16(h + 56, (uint16_t)phnum);
    put_u16(h + 58, 64u);
    put_u16(h + 60, (uint16_t)nsec);
    put_u16(h + 62, (uint16_t)idx_shstr);
    uint8_t *ph = h + 64;
    put_u32(ph + 0, 1u);
    put_u32(ph + 4, 5u);
    put_u64(ph + 8, 0u);
    put_u64(ph + 16, base);
    put_u64(ph + 24, base);
    put_u64(ph + 32, (uint64_t)rx_end);
    put_u64(ph + 40, (uint64_t)rx_end);
    put_u64(ph + 48, 0x1000u);
    if (phnum == 2u) {
        uint8_t *p1 = ph + 56;
        put_u32(p1 + 0, 1u);
        put_u32(p1 + 4, 6u);
        put_u64(p1 + 8, (uint64_t)rw_off);
        put_u64(p1 + 16, bss_base);
        put_u64(p1 + 24, bss_base);
        put_u64(p1 + 32, 0u);
        put_u64(p1 + 40, (uint64_t)bss_len);
        put_u64(p1 + 48, 0x1000u);
    }
    size_t data_off = phnum == 2u ? rw_off : rx_end;
    uint64_t data_addr = phnum == 2u ? bss_base : 0u;
    uint64_t bss_addr = phnum == 2u ? bss_base : 0u;
    size_t bss_off = phnum == 2u ? rw_off : rx_end;
    struct Shdr {
        unsigned idx;
        uint32_t type;
        uint64_t flags, addr, off, size, align, entsize;
        uint32_t link, info;
    } sh[15];
    size_t nsh = 0u;
#define RV_EXEC_SH(idx_, type_, flags_, addr_, off_, size_, align_, entsize_, link_, info_) \
    do { \
        sh[nsh].idx = (idx_); sh[nsh].type = (type_); sh[nsh].flags = (flags_); \
        sh[nsh].addr = (addr_); sh[nsh].off = (off_); sh[nsh].size = (size_); \
        sh[nsh].align = (align_); sh[nsh].entsize = (entsize_); \
        sh[nsh].link = (link_); sh[nsh].info = (info_); nsh++; \
    } while (0)
    RV_EXEC_SH(idx_text, 1u, 6u, base + (uint64_t)code_off,
               (uint64_t)code_off, (uint64_t)text_len, 4u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_ro, 1u, 2u, ro_base, (uint64_t)rodata_off,
               (uint64_t)ro_len, 1u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_data, 1u, 3u, data_addr, (uint64_t)data_off, 0u, 8u, 0u,
               0u, 0u);
    RV_EXEC_SH(idx_bss, 8u, 3u, bss_addr, (uint64_t)bss_off,
               (uint64_t)bss_len, 8u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_symtab, 2u, 0u, 0u, (uint64_t)symtab_off,
               (uint64_t)symtab.len, 8u, 24u, idx_strtab,
               (uint32_t)(1u + cg->n_dsyms));
    RV_EXEC_SH(idx_strtab, 3u, 0u, 0u, (uint64_t)strtab_off,
               (uint64_t)strtab.len, 1u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_shstr, 3u, 0u, 0u, (uint64_t)shstr_off,
               (uint64_t)shstr.len, 1u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_note, 1u, 0u, 0u, (uint64_t)note_off, 0u, 1u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_dline, 1u, 0u, 0u, (uint64_t)dline_off,
               (uint64_t)debug_len, 1u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_dinfo, 1u, 0u, 0u, (uint64_t)dinfo_off,
               (uint64_t)dw.info_len, 1u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_dabbrev, 1u, 0u, 0u, (uint64_t)dabbrev_off,
               (uint64_t)dw.abbrev_len, 1u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_dstr, 1u, 0u, 0u, (uint64_t)dstr_off,
               (uint64_t)dw.str_len, 1u, 0u, 0u, 0u);
    RV_EXEC_SH(idx_eh, 1u, 0u, base + (uint64_t)eh_off, (uint64_t)eh_off,
               (uint64_t)dw.eh_frame_len, 8u, 0u, 0u, 0u);
    if (have_eh_hdr) {
        RV_EXEC_SH(idx_eh_hdr, 1u, 0u, base + (uint64_t)eh_hdr_off,
                   (uint64_t)eh_hdr_off, (uint64_t)eh_hdr_len, 8u, 0u, 0u,
                   0u);
    }
#undef RV_EXEC_SH
    for (size_t i = 0; i < nsh; i++) {
        uint8_t *q = file.data + shoff + (size_t)sh[i].idx * 64u;
        put_u32(q + 0, sec_name_off[sh[i].idx]);
        put_u32(q + 4, sh[i].type);
        put_u64(q + 8, sh[i].flags);
        put_u64(q + 16, sh[i].addr);
        put_u64(q + 24, sh[i].off);
        put_u64(q + 32, sh[i].size);
        put_u32(q + 40, sh[i].link);
        put_u32(q + 44, sh[i].info);
        put_u64(q + 48, sh[i].align);
        put_u64(q + 56, sh[i].entsize);
    }
    free(name_off);
    buf_free(&strtab);
    buf_free(&symtab);
    buf_free(&shstr);
    free(text);
    free(eh_hdr);
    if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
    dwarf_sections_free(&dw);
    *out_buf = file.data;
    *out_len = file.len;
    return 0;
oom_file:
    buf_free(&file);
oom:
    rv_issue(cg->issues, NULL, SIZE_MAX,
             "out of memory writing RISC-V executable");
fail:
    free(name_off);
    buf_free(&strtab);
    buf_free(&symtab);
    buf_free(&shstr);
    buf_free(&file);
    free(text);
    free(eh_hdr);
    if (debug_data != NULL) dwarf_line_free_buffer(debug_data);
    dwarf_sections_free(&dw);
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

int direct_riscv64_analyze_module(const LangIrModule *mod,
                                  LangIrIssueList *issues) {
    if (mod == NULL) return 1;
    for (size_t fi = 0; fi < mod->n_funcs; fi++) {
        if (mod->funcs[fi].is_extern) continue;
        FnAnalysis an;
        int rc = analyze_function(mod, &mod->funcs[fi], &an, issues);
        analysis_free(&an);
        if (rc != 0) return 1;
    }
    return 0;
}

int direct_riscv64_emit_asm(const LangIrModule *mod, FILE *out,
                            LangIrIssueList *issues) {
    if (mod == NULL || out == NULL) return 1;
    Cg cg;
    if (cg_build(mod, issues, &cg, 1, 1, 0) != 0) return 1;
    int rc = 0;
    if (fputs(rv_code_asm(cg.code), out) == EOF || write_asm_data(&cg, out) != 0 ||
        fflush(out) != 0 || ferror(out)) {
        rv_issue(issues, NULL, SIZE_MAX,
                 "failed to write RV64I assembly output");
        rc = 1;
    }
    cg_free(&cg);
    return rc;
}

int direct_riscv64_emit_object_runtime(const LangIrModule *mod,
                                       int include_startup,
                                       int shared_runtime,
                                       uint8_t **out_buf, size_t *out_len,
                                       LangIrIssueList *issues) {
    if (mod == NULL || out_buf == NULL || out_len == NULL) return 1;
    *out_buf = NULL;
    *out_len = 0;
    Cg cg;
    if (cg_build(mod, issues, &cg, include_startup ? 1 : 0,
                 include_startup ? 1 : 0, shared_runtime ? 1 : 0) != 0)
        return 1;
    int rc = emit_object_elf(&cg, out_buf, out_len);
    cg_free(&cg);
    return rc;
}

int direct_riscv64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                               size_t *out_len, LangIrIssueList *issues) {
    return direct_riscv64_emit_object_runtime(mod, 0, 0, out_buf, out_len,
                                              issues);
}

int direct_riscv64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                                   size_t *out_len, LangIrIssueList *issues) {
    if (mod == NULL || out_buf == NULL || out_len == NULL) return 1;
    *out_buf = NULL;
    *out_len = 0;
    Cg cg;
    if (cg_build(mod, issues, &cg, 1, 1, 0) != 0) return 1;
    int rc = emit_executable_elf(&cg, out_buf, out_len);
    cg_free(&cg);
    return rc;
}

void direct_riscv64_free(uint8_t *buf) { free(buf); }
