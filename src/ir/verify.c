#include "verify.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct VerifyCtx {
  const LangIrModule *m;
  const LangIrFunction *fn;
  const char *fn_name;
  LangIrIssueList *issues;
  size_t fi;
  uint32_t *label_pos;
  uint32_t n_labels;
  int fn_errors;
} VerifyCtx;

typedef struct VState {
  int seen;
  uint32_t *stack;
  size_t depth;
  size_t cap;
  unsigned char *init;
} VState;

static void v_issue(VerifyCtx *c, size_t instr, const char *fmt, ...) {
  char buf[200];
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  const char *fname = c->fn_name != NULL ? c->fn_name : "?";
  (void)lang_ir_issue_add(c->issues, "E0000", fname, instr, "%s", buf);
  c->fn_errors++;
}

static void v_issue_fn(VerifyCtx *c, const char *fmt, ...) {
  char buf[200];
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  const char *fname = c->fn_name != NULL ? c->fn_name : "?";
  (void)lang_ir_issue_add(c->issues, "E0000", fname, SIZE_MAX, "%s", buf);
  c->fn_errors++;
}

/* ---------------------------------------------------------------------- */
/* Abstract state helpers                                                 */
/* ---------------------------------------------------------------------- */

static void vstate_free(VState *s) {
  free(s->stack);
  free(s->init);
  memset(s, 0, sizeof(*s));
}

static int vstate_copy(VState *dst, const VState *src, size_t n_locals) {
  memset(dst, 0, sizeof(*dst));
  dst->seen = 1;
  dst->depth = src->depth;
  dst->cap = src->depth == 0 ? 1u : src->depth;
  dst->stack = (uint32_t *)malloc(dst->cap * sizeof(uint32_t));
  if (dst->stack == NULL) {
    return -1;
  }
  if (src->depth > 0) {
    memcpy(dst->stack, src->stack, src->depth * sizeof(uint32_t));
  }
  size_t n = n_locals == 0 ? 1u : n_locals;
  dst->init = (unsigned char *)calloc(n, 1u);
  if (dst->init == NULL) {
    free(dst->stack);
    dst->stack = NULL;
    return -1;
  }
  if (n_locals > 0 && src->init != NULL) {
    memcpy(dst->init, src->init, n_locals);
  }
  return 0;
}

static int v_push(VerifyCtx *c, VState *s, uint32_t type, size_t at) {
  if (s->depth >= 4096u) {
    v_issue(c, at, "abstract operand stack exceeds limit");
    return 0;
  }
  if (s->depth == s->cap) {
    size_t nc = s->cap == 0 ? 8u : s->cap * 2u;
    uint32_t *grown =
        (uint32_t *)realloc(s->stack, nc * sizeof(uint32_t));
    if (grown == NULL) {
      v_issue(c, at, "out of memory in verifier");
      return 0;
    }
    s->stack = grown;
    s->cap = nc;
  }
  s->stack[s->depth++] = type;
  return 1;
}

static int v_pop_any(VerifyCtx *c, VState *s, size_t at, uint32_t *out) {
  if (s->depth == 0) {
    v_issue(c, at, "operand stack underflow");
    return 0;
  }
  s->depth--;
  if (out != NULL) {
    *out = s->stack[s->depth];
  }
  return 1;
}

static int v_pop(VerifyCtx *c, VState *s, uint32_t want, size_t at) {
  uint32_t got = 0;
  if (!v_pop_any(c, s, at, &got)) {
    return 0;
  }
  if (got != want) {
    char gb[64];
    char wb[64];
    lang_ir_type_format(c->m, got, gb, sizeof(gb));
    lang_ir_type_format(c->m, want, wb, sizeof(wb));
    v_issue(c, at, "operand type mismatch: expected %s, found %s", wb, gb);
    return 0;
  }
  return 1;
}

static int v_peek(VerifyCtx *c, const VState *s, size_t at, uint32_t *out) {
  if (s->depth == 0) {
    v_issue(c, at, "operand stack underflow");
    return 0;
  }
  *out = s->stack[s->depth - 1u];
  return 1;
}

static int v_merge(VerifyCtx *c, VState *states, size_t target,
                   const VState *src, int *changed) {
  VState *dst = &states[target];
  *changed = 0;
  if (!dst->seen) {
    if (vstate_copy(dst, src, c->fn->n_locals) != 0) {
      v_issue(c, target, "out of memory in verifier");
      return 0;
    }
    *changed = 1;
    return 1;
  }
  if (dst->depth != src->depth) {
    v_issue(c, target,
            "stack depth mismatch at control-flow join: %zu vs %zu",
            dst->depth, src->depth);
    return 0;
  }
  for (size_t i = 0; i < dst->depth; i++) {
    if (dst->stack[i] != src->stack[i]) {
      char ab[64];
      char bb[64];
      lang_ir_type_format(c->m, dst->stack[i], ab, sizeof(ab));
      lang_ir_type_format(c->m, src->stack[i], bb, sizeof(bb));
      v_issue(c, target,
              "stack type mismatch at control-flow join: %s vs %s", ab, bb);
      return 0;
    }
  }
  for (size_t i = 0; i < c->fn->n_locals; i++) {
    if (src->init != NULL && src->init[i] != 0 && dst->init[i] != 0) {
      /* stays initialized */
    } else if (dst->init[i] != 0) {
      dst->init[i] = 0;
      *changed = 1;
    }
  }
  return 1;
}

static int v_enqueue(size_t **queue, size_t *qlen, size_t *qcap,
                     size_t index) {
  if (*qlen == *qcap) {
    size_t nc = *qcap == 0 ? 32u : *qcap * 2u;
    size_t *grown = (size_t *)realloc(*queue, nc * sizeof(size_t));
    if (grown == NULL) {
      return -1;
    }
    *queue = grown;
    *qcap = nc;
  }
  (*queue)[(*qlen)++] = index;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Structural checks                                                      */
/* ---------------------------------------------------------------------- */

static int check_type_table(const LangIrModule *m, LangIrIssueList *issues) {
  int failed = 0;
  if (m->n_types < LANG_IR_PRIM_COUNT) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "type table has fewer than %u primitive types",
                            (unsigned)LANG_IR_PRIM_COUNT);
    return 1;
  }
  for (unsigned i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    if (m->types[i].kind != (LangIrTypeKind)i) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "primitive type %u has wrong kind", i);
      failed = 1;
    }
  }
  for (size_t i = LANG_IR_PRIM_COUNT; i < m->n_types; i++) {
    const LangIrType *t = &m->types[i];
    if (t->kind == LIR_T_ARRAY) {
      if (t->elem >= i) {
        (void)lang_ir_issue_add(
            issues, "E0000", NULL, SIZE_MAX,
            "array type %zu has invalid element type %u", i,
            (unsigned)t->elem);
        failed = 1;
      }
      if (t->len < 0) {
        (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                                "array type %zu has negative length", i);
        failed = 1;
      }
    } else if (t->kind == LIR_T_STRUCT) {
      if (t->name == NULL || t->name[0] == '\0') {
        (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                                "struct type %zu has no name", i);
        failed = 1;
      }
      for (uint32_t f = 0; f < t->n_fields; f++) {
        uint32_t ft = t->fields[f].type;
        if (ft >= i || ft == LIR_T_VOID) {
          (void)lang_ir_issue_add(
              issues, "E0000", NULL, SIZE_MAX,
              "struct type %zu field %u has invalid type %u", i,
              (unsigned)f, (unsigned)ft);
          failed = 1;
        }
        if (t->fields[f].name == NULL || t->fields[f].name[0] == '\0') {
          (void)lang_ir_issue_add(
              issues, "E0000", NULL, SIZE_MAX,
              "struct type %zu field %u has no name", i, (unsigned)f);
          failed = 1;
        }
      }
    } else if (t->kind == LIR_T_ENUM) {
      if (t->name == NULL || t->name[0] == '\0') {
        (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                                "enum type %zu has no name", i);
        failed = 1;
      }
      for (uint32_t v = 0; v < t->n_variants; v++) {
        if (t->variants[v].name == NULL ||
            t->variants[v].name[0] == '\0') {
          (void)lang_ir_issue_add(
              issues, "E0000", NULL, SIZE_MAX,
              "enum type %zu variant %u has no name", i, (unsigned)v);
          failed = 1;
        }
        for (uint32_t p = 0; p < t->variants[v].n_payload; p++) {
          uint32_t pt = t->variants[v].payload_types[p];
          if (pt >= i || pt == LIR_T_VOID) {
            (void)lang_ir_issue_add(
                issues, "E0000", NULL, SIZE_MAX,
                "enum type %zu variant %u payload %u has invalid type %u", i,
                (unsigned)v, (unsigned)p, (unsigned)pt);
            failed = 1;
          }
        }
      }
    } else if (t->kind == LIR_T_FN) {
      if (t->n_fn_params > LANG_FN_VALUE_MAX_PARAMS) {
        (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                                "function type %zu has too many parameters",
                                i);
        failed = 1;
      }
      if (t->n_fn_params > 0u && t->fn_params == NULL) {
        (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                                "function type %zu has null parameter table",
                                i);
        failed = 1;
      }
      for (uint32_t fp = 0u; fp < t->n_fn_params && t->fn_params != NULL;
           fp++) {
        if (t->fn_params[fp] >= i || t->fn_params[fp] == LIR_T_VOID) {
          (void)lang_ir_issue_add(
              issues, "E0000", NULL, SIZE_MAX,
              "function type %zu parameter %u has invalid type %u", i,
              (unsigned)fp, (unsigned)t->fn_params[fp]);
          failed = 1;
        }
      }
      if (t->fn_ret != LIR_T_VOID && t->fn_ret >= i) {
        (void)lang_ir_issue_add(
            issues, "E0000", NULL, SIZE_MAX,
            "function type %zu has invalid return type %u", i,
            (unsigned)t->fn_ret);
        failed = 1;
      }
    } else if (t->kind < LIR_T_VOID || t->kind > LIR_T_STR) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "type %zu has invalid kind", i);
      failed = 1;
    } else {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "type %zu duplicates a primitive type", i);
      failed = 1;
    }
  }
  for (size_t i = 0; i < m->n_strings; i++) {
    if (m->strings[i].len > 0 && m->strings[i].data == NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "string %zu has null data", i);
      failed = 1;
    }
  }
  for (size_t i = 0; i < m->n_globals; i++) {
    if (m->globals[i].name == NULL || m->globals[i].name[0] == '\0') {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "global %zu has no name", i);
      failed = 1;
    }
    if (m->globals[i].type >= m->n_types ||
        m->globals[i].type == LIR_T_VOID) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "global %zu has invalid type", i);
      failed = 1;
    }
  }
  return failed;
}

static int check_function_structure(const LangIrModule *m, size_t fi,
                                    LangIrIssueList *issues,
                                    VerifyCtx *out_ctx) {
  const LangIrFunction *fn = &m->funcs[fi];
  VerifyCtx c;
  memset(&c, 0, sizeof(c));
  c.m = m;
  c.fn = fn;
  c.fn_name = fn->name != NULL ? fn->name : "?";
  c.issues = issues;
  c.fi = fi;
  if (fn->name == NULL || fn->name[0] == '\0') {
    v_issue_fn(&c, "function %zu has no name", fi);
  }
  if (fn->ret_type >= m->n_types) {
    v_issue_fn(&c, "invalid return type %u", (unsigned)fn->ret_type);
  }
  if (fn->n_params > 0 && fn->param_types == NULL) {
    v_issue_fn(&c, "null parameter type array");
  }
  for (size_t i = 0; i < fn->n_params; i++) {
    if (fn->param_types[i] >= m->n_types ||
        fn->param_types[i] == LIR_T_VOID) {
      v_issue_fn(&c, "invalid parameter type at %zu", i);
    }
  }
  if (!fn->is_extern) {
    if (fn->n_locals < fn->n_params) {
      v_issue_fn(&c, "local table smaller than parameter list");
    }
    for (size_t i = 0; i < fn->n_locals; i++) {
      if (fn->locals[i].name == NULL) {
        v_issue_fn(&c, "local %zu has no name", i);
      }
      if (fn->locals[i].type >= m->n_types ||
          fn->locals[i].type == LIR_T_VOID) {
        v_issue_fn(&c, "local %zu has invalid type", i);
      }
      if (i < fn->n_params && fn->locals[i].type != fn->param_types[i]) {
        v_issue_fn(&c, "parameter %zu local type mismatch", i);
      }
    }
    if (fn->n_instrs == 0) {
      v_issue_fn(&c, "function body is empty");
    }
  } else if (fn->n_instrs != 0) {
    v_issue_fn(&c, "extern function has instructions");
  }
  c.n_labels = fn->n_labels;
  size_t nl = fn->n_labels == 0 ? 1u : (size_t)fn->n_labels;
  c.label_pos = (uint32_t *)malloc(nl * sizeof(uint32_t));
  if (c.label_pos == NULL) {
    v_issue_fn(&c, "out of memory in verifier");
    *out_ctx = c;
    return -1;
  }
  for (size_t i = 0; i < nl; i++) {
    c.label_pos[i] = LANG_IR_NO_INDEX;
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if ((int)in->op < (int)LIR_NOP ||
        (int)in->op >= (int)LIR_OP_COUNT) {
      v_issue(&c, i, "invalid opcode %d", (int)in->op);
      continue;
    }
    if (in->type != LANG_IR_NO_INDEX && in->type >= m->n_types) {
      v_issue(&c, i, "invalid type index %u", (unsigned)in->type);
      continue;
    }
    switch (in->op) {
      case LIR_LABEL:
        if (in->a >= fn->n_labels) {
          v_issue(&c, i, "label id %u out of range", (unsigned)in->a);
        } else if (c.label_pos[in->a] != LANG_IR_NO_INDEX) {
          v_issue(&c, i, "duplicate definition of label L%u",
                  (unsigned)in->a);
        } else {
          c.label_pos[in->a] = (uint32_t)i;
        }
        break;
      case LIR_JMP:
      case LIR_JZ:
      case LIR_JNZ:
        if (in->a >= fn->n_labels) {
          v_issue(&c, i, "jump target label %u out of range",
                  (unsigned)in->a);
        }
        break;
      case LIR_PUSH_I32:
        if (in->type != LIR_T_I32) {
          v_issue(&c, i, "push.i32 requires type i32");
        }
        break;
      case LIR_PUSH_I64:
        if (in->type != LIR_T_I64) {
          v_issue(&c, i, "push.i64 requires type i64");
        }
        break;
      case LIR_PUSH_U32:
        if (in->type != LIR_T_U32) {
          v_issue(&c, i, "push.u32 requires type u32");
        }
        break;
      case LIR_PUSH_U64:
        if (in->type != LIR_T_U64) {
          v_issue(&c, i, "push.u64 requires type u64");
        }
        break;
      case LIR_PUSH_BOOL:
        if (in->type != LIR_T_BOOL) {
          v_issue(&c, i, "push.bool requires type bool");
        }
        break;
      case LIR_PUSH_F64:
        if (in->type != LIR_T_F64) {
          v_issue(&c, i, "push.f64 requires type f64");
        }
        break;
      case LIR_PUSH_STR:
        if (in->type != LIR_T_STR) {
          v_issue(&c, i, "push.str requires type str");
        }
        if (in->a >= m->n_strings) {
          v_issue(&c, i, "string index %u out of range", (unsigned)in->a);
        }
        break;
      case LIR_FN_ADDR:
        if (in->type != LIR_T_U64 &&
            (in->type >= m->n_types ||
             m->types[in->type].kind != LIR_T_FN)) {
          v_issue(&c, i, "fn.addr requires type u64 or fn");
        }
        if (in->a >= m->n_funcs) {
          v_issue(&c, i, "function index %u out of range", (unsigned)in->a);
        }
        break;
      case LIR_LOAD_LOCAL:
      case LIR_STORE_LOCAL:
        if (in->a >= fn->n_locals) {
          v_issue(&c, i, "local index %u out of range", (unsigned)in->a);
        } else if (in->type != fn->locals[in->a].type) {
          v_issue(&c, i, "local access type mismatch");
        }
        break;
      case LIR_LOAD_GLOBAL:
      case LIR_STORE_GLOBAL:
        if (in->a >= m->n_globals) {
          v_issue(&c, i, "global index %u out of range", (unsigned)in->a);
        } else if (in->type != m->globals[in->a].type) {
          v_issue(&c, i, "global access type mismatch");
        }
        break;
      case LIR_ARRAY_NEW:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_ARRAY) {
          v_issue(&c, i, "array.new requires an array type");
        } else if (in->a != (uint32_t)m->types[in->type].len) {
          v_issue(&c, i, "array.new count does not match array length");
        }
        break;
      case LIR_ARRAY_GET:
      case LIR_ARRAY_SET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_ARRAY) {
          v_issue(&c, i, "array operation requires an array type");
        }
        break;
      case LIR_STR_LEN:
      case LIR_STR_GET:
        if (in->type != LIR_T_U32) {
          v_issue(&c, i, "string operation must produce u32");
        }
        break;
      case LIR_CAST:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            !(lang_ir_type_is_numeric(m, in->type) ||
              in->type == LIR_T_BOOL ||
              m->types[in->type].kind == LIR_T_STR ||
              m->types[in->type].kind == LIR_T_ARRAY ||
              m->types[in->type].kind == LIR_T_STRUCT ||
              m->types[in->type].kind == LIR_T_ENUM)) {
          v_issue(&c, i, "cast target must be numeric, bool, or pointer-like");
        }
        break;
      case LIR_NOT:
        if (in->type != LIR_T_BOOL) {
          v_issue(&c, i, "not requires type bool");
        }
        break;
      case LIR_NEG:
      case LIR_BITNOT:
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
      case LIR_MOD:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR:
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types) {
          v_issue(&c, i, "operation missing type");
        }
        break;
      case LIR_CALL:
        if (in->a >= m->n_funcs) {
          v_issue(&c, i, "call target %u out of range", (unsigned)in->a);
        } else {
          const LangIrFunction *callee = &m->funcs[in->a];
          if ((size_t)in->b != callee->n_params) {
            v_issue(&c, i, "call argument count mismatch: %u vs %zu",
                    (unsigned)in->b, callee->n_params);
          }
          if (in->type != callee->ret_type) {
            v_issue(&c, i, "call result type mismatch");
          }
        }
        break;
      case LIR_CALL_INDIRECT:
        if (in->a >= m->n_types || m->types[in->a].kind != LIR_T_FN) {
          v_issue(&c, i, "call.indirect requires a function type");
        } else {
          const LangIrType *ft = &m->types[in->a];
          if (in->b != ft->n_fn_params) {
            v_issue(&c, i, "call.indirect argument count mismatch");
          }
          if (in->type != ft->fn_ret) {
            v_issue(&c, i, "call.indirect result type mismatch");
          }
        }
        break;
      case LIR_CALL_BUILTIN:
        if (in->a >= (uint32_t)LIR_B_COUNT) {
          v_issue(&c, i, "unknown builtin id %u", (unsigned)in->a);
        } else {
          if ((int)in->b != lang_ir_builtin_arity(in->a)) {
            v_issue(&c, i, "builtin arity mismatch");
          }
          if (in->type != lang_ir_builtin_ret_type(in->a)) {
            v_issue(&c, i, "builtin call result type mismatch");
          }
        }
        break;
      case LIR_STRUCT_NEW:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_STRUCT) {
          v_issue(&c, i, "struct.new requires a struct type");
        } else if (in->a != m->types[in->type].n_fields) {
          v_issue(&c, i, "struct.new count does not match field count");
        }
        break;
      case LIR_STRUCT_GET:
      case LIR_STRUCT_SET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_STRUCT) {
          v_issue(&c, i, "struct operation requires a struct type");
        } else if (in->a >= m->types[in->type].n_fields) {
          v_issue(&c, i, "struct field index %u out of range",
                  (unsigned)in->a);
        }
        break;
      case LIR_ENUM_NEW:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_ENUM) {
          v_issue(&c, i, "enum.new requires an enum type");
        } else {
          const LangIrType *et = &m->types[in->type];
          if (in->a >= et->n_variants) {
            v_issue(&c, i, "enum variant %u out of range", (unsigned)in->a);
          } else if (in->b != et->variants[in->a].n_payload) {
            v_issue(&c, i, "enum.new payload count mismatch");
          }
        }
        break;
      case LIR_ENUM_TAG:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_ENUM) {
          v_issue(&c, i, "enum.tag requires an enum type");
        }
        break;
      case LIR_ENUM_PAYLOAD:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_ENUM) {
          v_issue(&c, i, "enum.payload requires an enum type");
        } else {
          const LangIrType *et = &m->types[in->type];
          if (in->a >= et->n_variants) {
            v_issue(&c, i, "enum variant %u out of range",
                    (unsigned)in->a);
          } else if (in->b >= et->variants[in->a].n_payload) {
            v_issue(&c, i, "enum payload index %u out of range",
                    (unsigned)in->b);
          }
        }
        break;
      case LIR_BOX_NEW:
      case LIR_BOX_GET:
      case LIR_BOX_SET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind == LIR_T_VOID) {
          v_issue(&c, i, "box operation requires a non-void element type");
        }
        break;
      case LIR_BOX_FREE:
        if (in->type != LIR_T_I64) {
          v_issue(&c, i, "box.free must have i64 handle type");
        }
        break;
      case LIR_RET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types) {
          v_issue(&c, i, "ret missing type");
        } else if (in->type != fn->ret_type) {
          v_issue(&c, i, "ret type does not match function return type");
        }
        break;
      default:
        break;
    }
  }
  for (uint32_t l = 0; l < fn->n_labels; l++) {
    if (c.label_pos[l] == LANG_IR_NO_INDEX) {
      v_issue_fn(&c, "label L%u is never defined", (unsigned)l);
    }
  }
  *out_ctx = c;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Abstract interpretation                                                */
/* ---------------------------------------------------------------------- */

static int check_function_dataflow(VerifyCtx *c) {
  const LangIrFunction *fn = c->fn;
  const LangIrModule *m = c->m;
  if (fn->is_extern || fn->n_instrs == 0) {
    return 0;
  }
  VState *states =
      (VState *)calloc(fn->n_instrs, sizeof(VState));
  if (states == NULL) {
    v_issue_fn(c, "out of memory in verifier");
    return -1;
  }
  size_t *queue = NULL;
  size_t qlen = 0;
  size_t qcap = 0;
  size_t n_locals = fn->n_locals;
  size_t init_n = n_locals == 0 ? 1u : n_locals;
  unsigned char *init0 = (unsigned char *)calloc(init_n, 1u);
  if (init0 == NULL) {
    free(states);
    v_issue_fn(c, "out of memory in verifier");
    return -1;
  }
  for (size_t i = 0; i < fn->n_params && i < n_locals; i++) {
    init0[i] = 1;
  }
  VState entry;
  memset(&entry, 0, sizeof(entry));
  entry.seen = 1;
  entry.init = init0;
  entry.depth = 0;
  int entry_changed = 0;
  if (v_merge(c, states, 0, &entry, &entry_changed) != 0) {
    if (v_enqueue(&queue, &qlen, &qcap, 0) != 0) {
      v_issue_fn(c, "out of memory in verifier");
    }
  } else {
    (void)lang_ir_issue_add(c->issues, "E0000", c->fn_name, 0,
                            "failed to seed verifier state");
  }
  free(init0);

  int ok = 0;
  while (qlen > 0 && ok == 0) {
    size_t pos = 0;
    /* FIFO pop from front would be O(n); process in reverse is deterministic
     * but changes order. Use index and periodically compact for simplicity. */
    /* Find first element and shift is fine for test-sized functions. */
    pos = queue[0];
    if (qlen > 1) {
      memmove(&queue[0], &queue[1], (qlen - 1u) * sizeof(size_t));
    }
    qlen--;
    if (!states[pos].seen) {
      continue;
    }
    VState cur;
    if (vstate_copy(&cur, &states[pos], n_locals) != 0) {
      v_issue(c, pos, "out of memory in verifier");
      ok = -1;
      break;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    size_t next = pos + 1u;
    int fallthrough = 1;
    int jump_target = -1;
    int conditional = 0;
    size_t before = c->issues->count;
    switch (in->op) {
      case LIR_NOP:
        break;
      case LIR_LABEL:
        break;
      case LIR_PUSH_I32:
      case LIR_PUSH_I64:
      case LIR_PUSH_U32:
      case LIR_PUSH_U64:
      case LIR_PUSH_BOOL:
      case LIR_PUSH_F64:
      case LIR_PUSH_STR:
      case LIR_FN_ADDR:
        if (!v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_LOAD_LOCAL:
        if (cur.init != NULL && in->a < n_locals && cur.init[in->a] == 0) {
          v_issue(c, pos,
                  "local %u ('%s') read before initialization",
                  (unsigned)in->a,
                  fn->locals[in->a].name != NULL
                      ? fn->locals[in->a].name
                      : "?");
          ok = -1;
        } else if (!v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_STORE_LOCAL:
        if (!v_pop(c, &cur, in->type, pos)) {
          ok = -1;
        } else if (in->a < n_locals) {
          cur.init[in->a] = 1;
        }
        break;
      case LIR_LOAD_GLOBAL:
        if (!v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_STORE_GLOBAL:
        if (!v_pop(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_ARRAY_NEW: {
        const LangIrType *t = &m->types[in->type];
        for (uint32_t i = 0; i < in->a; i++) {
          if (!v_pop(c, &cur, t->elem, pos)) {
            ok = -1;
            break;
          }
        }
        if (ok == 0 && !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_ARRAY_GET: {
        const LangIrType *t = &m->types[in->type];
        uint32_t idx_t = 0;
        if (!v_pop_any(c, &cur, pos, &idx_t)) {
          ok = -1;
          break;
        }
        if (!lang_ir_type_is_integer(m, idx_t)) {
          char ib[64];
          lang_ir_type_format(m, idx_t, ib, sizeof(ib));
          v_issue(c, pos, "array index must be an integer, found %s", ib);
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, in->type, pos)) {
          ok = -1;
          break;
        }
        if (!v_push(c, &cur, t->elem, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_ARRAY_SET: {
        const LangIrType *t = &m->types[in->type];
        uint32_t idx_t = 0;
        if (!v_pop(c, &cur, t->elem, pos)) {
          ok = -1;
          break;
        }
        if (!v_pop_any(c, &cur, pos, &idx_t)) {
          ok = -1;
          break;
        }
        if (!lang_ir_type_is_integer(m, idx_t)) {
          char ib[64];
          lang_ir_type_format(m, idx_t, ib, sizeof(ib));
          v_issue(c, pos, "array index must be an integer, found %s", ib);
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, in->type, pos)) {
          ok = -1;
          break;
        }
        if (!v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_STRUCT_NEW: {
        const LangIrType *t = &m->types[in->type];
        for (uint32_t k = t->n_fields; k > 0; k--) {
          if (!v_pop(c, &cur, t->fields[k - 1u].type, pos)) {
            ok = -1;
            break;
          }
        }
        if (ok == 0 && !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_STRUCT_GET: {
        const LangIrType *t = &m->types[in->type];
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, t->fields[in->a].type, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_STRUCT_SET: {
        const LangIrType *t = &m->types[in->type];
        if (!v_pop(c, &cur, t->fields[in->a].type, pos) ||
            !v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_ENUM_NEW: {
        const LangIrType *t = &m->types[in->type];
        const LangIrVariant *v = &t->variants[in->a];
        for (uint32_t k = v->n_payload; k > 0; k--) {
          if (!v_pop(c, &cur, v->payload_types[k - 1u], pos)) {
            ok = -1;
            break;
          }
        }
        if (ok == 0 && !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_ENUM_TAG:
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, LIR_T_I32, pos)) {
          ok = -1;
        }
        break;
      case LIR_ENUM_PAYLOAD: {
        const LangIrType *t = &m->types[in->type];
        uint32_t pt = t->variants[in->a].payload_types[in->b];
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, pt, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_BOX_NEW:
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      case LIR_BOX_GET:
        if (!v_pop(c, &cur, LIR_T_I64, pos) ||
            !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_BOX_SET:
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_pop(c, &cur, LIR_T_I64, pos) ||
            !v_push(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      case LIR_BOX_FREE:
        if (!v_pop(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      case LIR_LADDR_LOCAL:
        if (in->a >= n_locals) {
          v_issue(c, pos, "local index out of range");
          ok = -1;
        } else if (!v_push(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      case LIR_LADDR_GLOBAL:
        if (in->a >= m->n_globals) {
          v_issue(c, pos, "global index out of range");
          ok = -1;
        } else if (!v_push(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      case LIR_LFIELD_ADDR:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_STRUCT ||
            in->a >= m->types[in->type].n_fields) {
          v_issue(c, pos, "lfield.addr requires a valid struct field");
          ok = -1;
        } else if (!v_pop(c, &cur, LIR_T_I64, pos) ||
                   !v_push(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      case LIR_LARRAY_ADDR: {
        uint32_t idx_t = 0;
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind != LIR_T_ARRAY) {
          v_issue(c, pos, "larray.addr requires an array type");
          ok = -1;
          break;
        }
        if (!v_pop_any(c, &cur, pos, &idx_t)) {
          ok = -1;
          break;
        }
        if (!lang_ir_type_is_integer(m, idx_t)) {
          v_issue(c, pos, "array index must be an integer");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, LIR_T_I64, pos) ||
            !v_push(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_PTR_LOAD:
        if (!v_pop(c, &cur, LIR_T_I64, pos) ||
            !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_PTR_STORE:
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_pop(c, &cur, LIR_T_I64, pos) ||
            !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_VIEW_NEW:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types ||
            m->types[in->type].kind == LIR_T_VOID) {
          v_issue(c, pos, "view.new requires a non-void pointee type");
          ok = -1;
        } else if (!v_pop(c, &cur, LIR_T_I64, pos) ||
                   !v_pop(c, &cur, LIR_T_I64, pos) ||
                   !v_push(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      case LIR_VIEW_GET:
      case LIR_VIEW_SET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= m->n_types) {
          v_issue(c, pos, "view access requires a pointee type");
          ok = -1;
        } else if (in->op == LIR_VIEW_GET) {
          if (!v_pop(c, &cur, LIR_T_I64, pos) ||
              !v_push(c, &cur, in->type, pos)) {
            ok = -1;
          }
        } else if (!v_pop(c, &cur, in->type, pos) ||
                   !v_pop(c, &cur, LIR_T_I64, pos) ||
                   !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_VIEW_TARGET:
        if (!v_pop(c, &cur, LIR_T_I64, pos) ||
            !v_push(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
        }
        break;
      case LIR_VIEW_INDEX_ADDR:
      case LIR_VIEW_INDEX_GET:
      case LIR_VIEW_INDEX_SET: {
        uint32_t idx_t = 0;
        if (in->op == LIR_VIEW_INDEX_SET) {
          if (!v_pop(c, &cur, in->type, pos)) {
            ok = -1;
            break;
          }
        }
        if (!v_pop_any(c, &cur, pos, &idx_t)) {
          ok = -1;
          break;
        }
        if (!lang_ir_type_is_integer(m, idx_t)) {
          v_issue(c, pos, "view index must be an integer");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, LIR_T_I64, pos)) {
          ok = -1;
          break;
        }
        uint32_t push_t = in->op == LIR_VIEW_INDEX_ADDR ? LIR_T_I64
                                                        : in->type;
        if (!v_push(c, &cur, push_t, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_STR_LEN:
        if (!v_pop(c, &cur, LIR_T_STR, pos) ||
            !v_push(c, &cur, LIR_T_U32, pos)) {
          ok = -1;
        }
        break;
      case LIR_STR_GET: {
        uint32_t idx_t = 0;
        if (!v_pop_any(c, &cur, pos, &idx_t)) {
          ok = -1;
          break;
        }
        if (!lang_ir_type_is_integer(m, idx_t)) {
          v_issue(c, pos, "string index must be an integer");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, LIR_T_STR, pos) ||
            !v_push(c, &cur, LIR_T_U32, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_CAST: {
        uint32_t src_t = 0;
        if (!v_pop_any(c, &cur, pos, &src_t)) {
          ok = -1;
          break;
        }
        int src_ptr = src_t < m->n_types &&
                      (m->types[src_t].kind == LIR_T_STR ||
                       m->types[src_t].kind == LIR_T_ARRAY ||
                       m->types[src_t].kind == LIR_T_STRUCT ||
                       m->types[src_t].kind == LIR_T_ENUM);
        if (!(lang_ir_type_is_numeric(m, src_t) || src_t == LIR_T_BOOL ||
              src_ptr)) {
          v_issue(c, pos, "cast operand must be numeric, bool, or pointer-like");
          ok = -1;
          break;
        }
        if (!v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_NEG:
        if (!lang_ir_type_is_numeric(m, in->type)) {
          v_issue(c, pos, "neg requires a numeric type");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_NOT:
        if (!v_pop(c, &cur, LIR_T_BOOL, pos) ||
            !v_push(c, &cur, LIR_T_BOOL, pos)) {
          ok = -1;
        }
        break;
      case LIR_BITNOT:
        if (!lang_ir_type_is_integer(m, in->type)) {
          v_issue(c, pos, "bitnot requires an integer type");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
        if (!lang_ir_type_is_numeric(m, in->type) &&
            !(in->op == LIR_ADD && in->type == LIR_T_STR)) {
          v_issue(c, pos, "arithmetic requires a numeric type");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_MOD:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR:
        if (!lang_ir_type_is_integer(m, in->type)) {
          v_issue(c, pos, "operator requires an integer type");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, in->type, pos)) {
          ok = -1;
        }
        break;
      case LIR_EQ:
      case LIR_NE: {
        int allowed = lang_ir_type_is_numeric(m, in->type) ||
                      in->type == LIR_T_BOOL || in->type == LIR_T_STR;
        if (!allowed) {
          v_issue(c, pos, "equality comparison type is not supported");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, LIR_T_BOOL, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE:
        if (!lang_ir_type_is_numeric(m, in->type) &&
            in->type != LIR_T_STR) {
          v_issue(c, pos,
                  "ordering comparison requires numeric or str operands");
          ok = -1;
          break;
        }
        if (!v_pop(c, &cur, in->type, pos) ||
            !v_pop(c, &cur, in->type, pos) ||
            !v_push(c, &cur, LIR_T_BOOL, pos)) {
          ok = -1;
        }
        break;
      case LIR_DUP: {
        uint32_t top = 0;
        if (!v_peek(c, &cur, pos, &top) ||
            !v_push(c, &cur, top, pos)) {
          ok = -1;
        }
        break;
      }
      case LIR_POP:
        if (!v_pop_any(c, &cur, pos, NULL)) {
          ok = -1;
        }
        break;
      case LIR_JMP:
        fallthrough = 0;
        jump_target = (int)in->a;
        break;
      case LIR_JZ:
      case LIR_JNZ:
        if (!v_pop(c, &cur, LIR_T_BOOL, pos)) {
          ok = -1;
        }
        conditional = 1;
        jump_target = (int)in->a;
        break;
      case LIR_CALL: {
        const LangIrFunction *callee = &m->funcs[in->a];
        for (size_t k = callee->n_params; k > 0; k--) {
          if (!v_pop(c, &cur, callee->param_types[k - 1u], pos)) {
            ok = -1;
            break;
          }
        }
        if (ok == 0 && callee->ret_type != LIR_T_VOID) {
          if (!v_push(c, &cur, callee->ret_type, pos)) {
            ok = -1;
          }
        }
        break;
      }
      case LIR_CALL_INDIRECT: {
        if (in->a >= m->n_types || m->types[in->a].kind != LIR_T_FN) {
          v_issue(c, pos, "call.indirect requires a function type");
          ok = -1;
          break;
        }
        const LangIrType *ft = &m->types[in->a];
        if (in->b != ft->n_fn_params || in->type != ft->fn_ret) {
          v_issue(c, pos, "call.indirect signature mismatch");
          ok = -1;
          break;
        }
        for (uint32_t k = in->b; k > 0; k--) {
          if (!v_pop(c, &cur, ft->fn_params[k - 1u], pos)) {
            ok = -1;
            break;
          }
        }
        if (ok == 0 && !v_pop(c, &cur, in->a, pos)) {
          ok = -1;
        }
        if (ok == 0 && ft->fn_ret != LIR_T_VOID) {
          if (!v_push(c, &cur, ft->fn_ret, pos)) {
            ok = -1;
          }
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        for (uint32_t k = in->b; k > 0; k--) {
          uint32_t want = lang_ir_builtin_arg_type(in->a, k - 1u);
          if (!v_pop(c, &cur, want, pos)) {
            ok = -1;
            break;
          }
        }
        if (ok == 0) {
          uint32_t rt = lang_ir_builtin_ret_type(in->a);
          if (rt != LIR_T_VOID && !v_push(c, &cur, rt, pos)) {
            ok = -1;
          }
        }
        break;
      }
      case LIR_RET:
        fallthrough = 0;
        if (in->type != LIR_T_VOID) {
          if (!v_pop(c, &cur, in->type, pos)) {
            ok = -1;
          }
        }
        break;
      default:
        v_issue(c, pos, "unhandled opcode in verifier");
        ok = -1;
        break;
    }
    (void)before;
    if (ok != 0) {
      vstate_free(&cur);
      break;
    }
    if (conditional && c->label_pos[in->a] != LANG_IR_NO_INDEX) {
      size_t target = c->label_pos[in->a];
      int changed = 0;
      if (!v_merge(c, states, target, &cur, &changed)) {
        ok = -1;
      } else if (changed &&
                 v_enqueue(&queue, &qlen, &qcap, target) != 0) {
        v_issue(c, pos, "out of memory in verifier");
        ok = -1;
      }
    }
    if (conditional && next >= fn->n_instrs) {
      v_issue(c, pos, "conditional jump falls off end of function");
      ok = -1;
    } else if (fallthrough && next < fn->n_instrs && ok == 0) {
      int changed = 0;
      if (!v_merge(c, states, next, &cur, &changed)) {
        ok = -1;
      } else if (changed && v_enqueue(&queue, &qlen, &qcap, next) != 0) {
        v_issue(c, pos, "out of memory in verifier");
        ok = -1;
      }
    } else if (fallthrough && next >= fn->n_instrs && ok == 0) {
      v_issue(c, pos, "control falls off end of function");
      ok = -1;
    }
    if (!fallthrough && jump_target >= 0 && ok == 0) {
      size_t target = c->label_pos[in->a];
      int changed = 0;
      if (!v_merge(c, states, target, &cur, &changed)) {
        ok = -1;
      } else if (changed && v_enqueue(&queue, &qlen, &qcap, target) != 0) {
        v_issue(c, pos, "out of memory in verifier");
        ok = -1;
      }
    }
    vstate_free(&cur);
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    vstate_free(&states[i]);
  }
  free(states);
  free(queue);
  return ok;
}

int lang_ir_verify_module(const LangIrModule *mod, LangIrIssueList *issues) {
  if (issues == NULL) {
    return 1;
  }
  if (mod == NULL) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "no IR module to verify");
    return 1;
  }
  size_t before = issues->count;
  if (check_type_table(mod, issues) != 0) {
    /* Keep checking functions for a fuller deterministic report. */
  }
  if (mod->has_init) {
    if (mod->init_func >= mod->n_funcs) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "init function index out of range");
    } else if (mod->funcs[mod->init_func].is_extern) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "init function cannot be extern");
    }
  }
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    VerifyCtx c;
    memset(&c, 0, sizeof(c));
    if (check_function_structure(mod, fi, issues, &c) != 0) {
      continue;
    }
    if (c.fn_errors == 0) {
      (void)check_function_dataflow(&c);
    }
    free(c.label_pos);
  }
  return issues->count > before ? 1 : 0;
}
