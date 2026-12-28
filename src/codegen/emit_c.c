#include "emit_c.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Naming                                                                 */
/* ---------------------------------------------------------------------- */

static void sanitize_ident(const char *s, char *out, size_t cap) {
  if (cap == 0) {
    return;
  }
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
  if (n == 0 && cap > 1u) {
    out[n++] = 'f';
  }
  out[n] = '\0';
}

static void c_type(const LangIrModule *m, uint32_t t, char *buf, size_t cap) {
  if (m == NULL || t >= m->n_types) {
    snprintf(buf, cap, "void");
    return;
  }
  switch (m->types[t].kind) {
    case LIR_T_VOID:
      snprintf(buf, cap, "void");
      break;
    case LIR_T_BOOL:
      snprintf(buf, cap, "bool");
      break;
    case LIR_T_I32:
      snprintf(buf, cap, "int32_t");
      break;
    case LIR_T_I64:
      snprintf(buf, cap, "int64_t");
      break;
    case LIR_T_U32:
      snprintf(buf, cap, "uint32_t");
      break;
    case LIR_T_U64:
      snprintf(buf, cap, "uint64_t");
      break;
    case LIR_T_F64:
      snprintf(buf, cap, "double");
      break;
    case LIR_T_STR:
      snprintf(buf, cap, "LangStr");
      break;
    case LIR_T_ARRAY:
      snprintf(buf, cap, "LangArr_%u", (unsigned)t);
      break;
    case LIR_T_STRUCT:
      snprintf(buf, cap, "LangStruct_%u", (unsigned)t);
      break;
    case LIR_T_ENUM:
      snprintf(buf, cap, "LangEnum_%u", (unsigned)t);
      break;
    default:
      snprintf(buf, cap, "void");
      break;
  }
}

static void c_zero_expr(const LangIrModule *m, uint32_t t, char *buf,
                        size_t cap) {
  if (m == NULL || t >= m->n_types) {
    snprintf(buf, cap, "0");
    return;
  }
  switch (m->types[t].kind) {
    case LIR_T_BOOL:
      snprintf(buf, cap, "false");
      break;
    case LIR_T_F64:
      snprintf(buf, cap, "0.0");
      break;
    case LIR_T_STR:
      snprintf(buf, cap, "(LangStr){0}");
      break;
    case LIR_T_ARRAY:
      snprintf(buf, cap, "(LangArr_%u){0}", (unsigned)t);
      break;
    case LIR_T_STRUCT:
      snprintf(buf, cap, "(LangStruct_%u){0}", (unsigned)t);
      break;
    case LIR_T_ENUM:
      snprintf(buf, cap, "(LangEnum_%u){0}", (unsigned)t);
      break;
    default:
      snprintf(buf, cap, "0");
      break;
  }
}

static void c_fn_name(const LangIrFunction *fn, size_t fi, char *buf,
                      size_t cap) {
  char san[65];
  sanitize_ident(fn->name, san, sizeof(san));
  snprintf(buf, cap, "lang_fn_%zu_%s", fi, san);
}

static void c_global_name(const LangIrGlobal *g, size_t gi, char *buf,
                          size_t cap) {
  char san[65];
  sanitize_ident(g->name, san, sizeof(san));
  snprintf(buf, cap, "lang_g_%zu_%s", gi, san);
}

static void c_var_name(char *buf, size_t cap, size_t depth, uint32_t type) {
  snprintf(buf, cap, "s_%zu_%u", depth, (unsigned)type);
}

/* ---------------------------------------------------------------------- */
/* Stack analysis for code emission                                       */
/* ---------------------------------------------------------------------- */

typedef struct VarPair {
  size_t depth;
  uint32_t type;
} VarPair;

typedef struct EmitFnInfo {
  size_t *depth_before; /* SIZE_MAX when unreachable */
  uint32_t *top1;
  uint32_t *top2;
  VarPair *vars;
  size_t n_vars;
  size_t cap_vars;
} EmitFnInfo;

typedef struct CState {
  int seen;
  uint32_t *stack;
  size_t depth;
  size_t cap;
} CState;

static void cinfo_free(EmitFnInfo *info) {
  free(info->depth_before);
  free(info->top1);
  free(info->top2);
  free(info->vars);
  memset(info, 0, sizeof(*info));
}

static int cinfo_add_var(EmitFnInfo *info, size_t depth, uint32_t type) {
  for (size_t i = 0; i < info->n_vars; i++) {
    if (info->vars[i].depth == depth && info->vars[i].type == type) {
      return 0;
    }
  }
  if (info->n_vars == info->cap_vars) {
    size_t nc = info->cap_vars == 0 ? 16u : info->cap_vars * 2u;
    VarPair *grown =
        (VarPair *)realloc(info->vars, nc * sizeof(VarPair));
    if (grown == NULL) {
      return -1;
    }
    info->vars = grown;
    info->cap_vars = nc;
  }
  info->vars[info->n_vars].depth = depth;
  info->vars[info->n_vars].type = type;
  info->n_vars++;
  return 0;
}

static void cstate_free(CState *s) {
  free(s->stack);
  memset(s, 0, sizeof(*s));
}

static int cstate_copy(CState *dst, const CState *src) {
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
  return 0;
}

static int cstate_push(CState *s, uint32_t type) {
  if (s->depth == s->cap) {
    size_t nc = s->cap == 0 ? 8u : s->cap * 2u;
    uint32_t *grown =
        (uint32_t *)realloc(s->stack, nc * sizeof(uint32_t));
    if (grown == NULL) {
      return -1;
    }
    s->stack = grown;
    s->cap = nc;
  }
  s->stack[s->depth++] = type;
  return 0;
}

static void cstate_pop(CState *s, size_t n) {
  if (n > s->depth) {
    s->depth = 0;
  } else {
    s->depth -= n;
  }
}

static int c_merge(CState *states, size_t target, const CState *src,
                   int *changed) {
  CState *dst = &states[target];
  *changed = 0;
  if (!dst->seen) {
    if (cstate_copy(dst, src) != 0) {
      return -1;
    }
    *changed = 1;
  }
  /* Verified IR guarantees identical stacks at joins. */
  return 0;
}

static int c_enqueue(size_t **queue, size_t *qlen, size_t *qcap,
                     size_t idx) {
  if (*qlen == *qcap) {
    size_t nc = *qcap == 0 ? 32u : *qcap * 2u;
    size_t *grown = (size_t *)realloc(*queue, nc * sizeof(size_t));
    if (grown == NULL) {
      return -1;
    }
    *queue = grown;
    *qcap = nc;
  }
  (*queue)[(*qlen)++] = idx;
  return 0;
}

static int analyze_function(const LangIrModule *m, const LangIrFunction *fn,
                            size_t fi, EmitFnInfo *info,
                            LangIrIssueList *issues) {
  (void)fi;
  memset(info, 0, sizeof(*info));
  size_t n = fn->n_instrs;
  info->depth_before = (size_t *)malloc((n == 0 ? 1u : n) * sizeof(size_t));
  info->top1 =
      (uint32_t *)malloc((n == 0 ? 1u : n) * sizeof(uint32_t));
  info->top2 =
      (uint32_t *)malloc((n == 0 ? 1u : n) * sizeof(uint32_t));
  if (info->depth_before == NULL || info->top1 == NULL ||
      info->top2 == NULL) {
    cinfo_free(info);
    (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                            "out of memory in C emitter");
    return 1;
  }
  for (size_t i = 0; i < n; i++) {
    info->depth_before[i] = SIZE_MAX;
    info->top1[i] = LANG_IR_NO_INDEX;
    info->top2[i] = LANG_IR_NO_INDEX;
  }
  uint32_t *label_pos = NULL;
  if (fn->n_labels > 0) {
    label_pos =
        (uint32_t *)malloc(fn->n_labels * sizeof(uint32_t));
    if (label_pos == NULL) {
      cinfo_free(info);
      (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                              "out of memory in C emitter");
      return 1;
    }
    for (uint32_t l = 0; l < fn->n_labels; l++) {
      label_pos[l] = LANG_IR_NO_INDEX;
    }
  }
  for (size_t i = 0; i < n; i++) {
    if (fn->instrs[i].op == LIR_LABEL &&
        fn->instrs[i].a < fn->n_labels) {
      label_pos[fn->instrs[i].a] = (uint32_t)i;
    }
  }
  CState *states = (CState *)calloc(n == 0 ? 1u : n, sizeof(CState));
  if (states == NULL) {
    free(label_pos);
    cinfo_free(info);
    (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                            "out of memory in C emitter");
    return 1;
  }
  size_t *queue = NULL;
  size_t qlen = 0;
  size_t qcap = 0;
  int rc = 0;
  if (n > 0) {
    states[0].seen = 1;
    states[0].stack = NULL;
    states[0].depth = 0;
    states[0].cap = 0;
    if (c_enqueue(&queue, &qlen, &qcap, 0) != 0) {
      rc = 1;
    }
  }
  while (qlen > 0 && rc == 0) {
    size_t pos = queue[0];
    if (qlen > 1) {
      memmove(&queue[0], &queue[1], (qlen - 1u) * sizeof(size_t));
    }
    qlen--;
    const CState *base = &states[pos];
    info->depth_before[pos] = base->depth;
    if (base->depth >= 1) {
      info->top1[pos] = base->stack[base->depth - 1u];
    }
    if (base->depth >= 2) {
      info->top2[pos] = base->stack[base->depth - 2u];
    }
    CState cur;
    if (cstate_copy(&cur, base) != 0) {
      rc = 1;
      break;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    int fallthrough = 1;
    int jump_label = -1;
    int conditional = 0;
    switch (in->op) {
      case LIR_NOP:
      case LIR_LABEL:
      case LIR_JMP:
        if (in->op == LIR_JMP) {
          fallthrough = 0;
          jump_label = (int)in->a;
        }
        break;
      case LIR_RET:
        fallthrough = 0;
        if (in->type != LIR_T_VOID) {
          cstate_pop(&cur, 1);
        }
        break;
      case LIR_PUSH_I32:
      case LIR_PUSH_I64:
      case LIR_PUSH_U32:
      case LIR_PUSH_U64:
      case LIR_PUSH_BOOL:
      case LIR_PUSH_F64:
      case LIR_PUSH_STR:
      case LIR_LOAD_LOCAL:
      case LIR_LOAD_GLOBAL:
        if (cstate_push(&cur, in->type) != 0 ||
            cinfo_add_var(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STORE_LOCAL:
      case LIR_STORE_GLOBAL:
        cstate_pop(&cur, 1);
        break;
      case LIR_ARRAY_NEW:
        cstate_pop(&cur, in->a);
        if (cstate_push(&cur, in->type) != 0 ||
            cinfo_add_var(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ARRAY_GET: {
        uint32_t elem = m->types[in->type].elem;
        cstate_pop(&cur, 2);
        if (cstate_push(&cur, elem) != 0 ||
            cinfo_add_var(info, cur.depth, elem) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_ARRAY_SET:
        cstate_pop(&cur, 3);
        if (cstate_push(&cur, in->type) != 0 ||
            cinfo_add_var(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STRUCT_NEW:
        cstate_pop(&cur, in->a);
        if (cstate_push(&cur, in->type) != 0 ||
            cinfo_add_var(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STRUCT_GET: {
        uint32_t ft = m->types[in->type].fields[in->a].type;
        cstate_pop(&cur, 1);
        if (cstate_push(&cur, ft) != 0 ||
            cinfo_add_var(info, cur.depth, ft) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_STRUCT_SET:
        cstate_pop(&cur, 2);
        if (cstate_push(&cur, in->type) != 0 ||
            cinfo_add_var(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_NEW:
        cstate_pop(&cur, in->b);
        if (cstate_push(&cur, in->type) != 0 ||
            cinfo_add_var(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_TAG:
        cstate_pop(&cur, 1);
        if (cstate_push(&cur, LIR_T_I32) != 0 ||
            cinfo_add_var(info, cur.depth, LIR_T_I32) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_PAYLOAD: {
        uint32_t pt =
            m->types[in->type].variants[in->a].payload_types[in->b];
        cstate_pop(&cur, 1);
        if (cstate_push(&cur, pt) != 0 ||
            cinfo_add_var(info, cur.depth, pt) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_STR_LEN:
        cstate_pop(&cur, 1);
        if (cstate_push(&cur, LIR_T_U32) != 0 ||
            cinfo_add_var(info, cur.depth, LIR_T_U32) != 0) {
          rc = 1;
        }
        break;
      case LIR_STR_GET:
        cstate_pop(&cur, 2);
        if (cstate_push(&cur, LIR_T_U32) != 0 ||
            cinfo_add_var(info, cur.depth, LIR_T_U32) != 0) {
          rc = 1;
        }
        break;
      case LIR_CAST:
      case LIR_NEG:
      case LIR_NOT:
      case LIR_BITNOT:
        cstate_pop(&cur, 1);
        if (cstate_push(&cur, in->type) != 0 ||
            cinfo_add_var(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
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
        cstate_pop(&cur, 2);
        if (cstate_push(&cur, in->type) != 0 ||
            cinfo_add_var(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE:
        cstate_pop(&cur, 2);
        if (cstate_push(&cur, LIR_T_BOOL) != 0 ||
            cinfo_add_var(info, cur.depth, LIR_T_BOOL) != 0) {
          rc = 1;
        }
        break;
      case LIR_DUP: {
        uint32_t top = 0;
        if (cur.depth > 0) {
          top = cur.stack[cur.depth - 1u];
        }
        if (cstate_push(&cur, top) != 0 ||
            cinfo_add_var(info, cur.depth, top) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_POP:
        cstate_pop(&cur, 1);
        break;
      case LIR_JZ:
      case LIR_JNZ:
        cstate_pop(&cur, 1);
        conditional = 1;
        jump_label = (int)in->a;
        break;
      case LIR_CALL: {
        const LangIrFunction *callee = &m->funcs[in->a];
        cstate_pop(&cur, callee->n_params);
        if (callee->ret_type != LIR_T_VOID) {
          if (cstate_push(&cur, callee->ret_type) != 0 ||
              cinfo_add_var(info, cur.depth, callee->ret_type) != 0) {
            rc = 1;
          }
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        cstate_pop(&cur, in->b);
        uint32_t rt = lang_ir_builtin_ret_type(in->a);
        if (rt != LIR_T_VOID) {
          if (cstate_push(&cur, rt) != 0 ||
              cinfo_add_var(info, cur.depth, rt) != 0) {
            rc = 1;
          }
        }
        break;
      }
      default:
        break;
    }
    if (rc != 0) {
      cstate_free(&cur);
      break;
    }
    int changed = 0;
    if (conditional && jump_label >= 0 && label_pos != NULL &&
        (uint32_t)jump_label < fn->n_labels &&
        label_pos[jump_label] != LANG_IR_NO_INDEX) {
      size_t target = label_pos[jump_label];
      if (c_merge(states, target, &cur, &changed) != 0 ||
          (changed &&
           c_enqueue(&queue, &qlen, &qcap, target) != 0)) {
        rc = 1;
      }
    }
    if (fallthrough && pos + 1u < n && rc == 0) {
      changed = 0;
      if (c_merge(states, pos + 1u, &cur, &changed) != 0 ||
          (changed &&
           c_enqueue(&queue, &qlen, &qcap, pos + 1u) != 0)) {
        rc = 1;
      }
    }
    if (!fallthrough && !conditional && jump_label >= 0 &&
        label_pos != NULL && (uint32_t)jump_label < fn->n_labels &&
        label_pos[jump_label] != LANG_IR_NO_INDEX && rc == 0) {
      size_t target = label_pos[jump_label];
      changed = 0;
      if (c_merge(states, target, &cur, &changed) != 0 ||
          (changed &&
           c_enqueue(&queue, &qlen, &qcap, target) != 0)) {
        rc = 1;
      }
    }
    cstate_free(&cur);
  }
  for (size_t i = 0; i < n; i++) {
    cstate_free(&states[i]);
  }
  free(states);
  free(label_pos);
  free(queue);
  if (rc != 0) {
    cinfo_free(info);
    (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                            "out of memory in C emitter");
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Runtime helpers preamble                                               */
/* ---------------------------------------------------------------------- */

static void emit_preamble(FILE *out) {
  fputs("/* Generated by the Lang C backend. Do not edit. */\n"
        "#include <stdbool.h>\n"
        "#include <stddef.h>\n"
        "#include <stdint.h>\n"
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n"
        "#include <inttypes.h>\n"
        "\n"
        "typedef struct LangStr {\n"
        "  const unsigned char *data;\n"
        "  size_t len;\n"
        "} LangStr;\n"
        "\n"
        "void lang_rt_trap(const char *code, const char *msg) {\n"
        "  (void)fprintf(stderr, \"lang: runtime error [%s]: %s\\n\", code, "
        "msg);\n"
        "  (void)fflush(stderr);\n"
        "  exit(101);\n"
        "}\n"
        "void lang_rt_bounds(size_t idx, size_t len) {\n"
        "  if (idx >= len) lang_rt_trap(\"R0001\", \"index out of "
        "bounds\");\n"
        "}\n"
        "int32_t lang_rt_add_i32(int32_t a, int32_t b) {\n"
        "  if ((b > 0 && a > INT32_MAX - b) ||\n"
        "      (b < 0 && a < INT32_MIN - b)) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return a + b;\n"
        "}\n"
        "int32_t lang_rt_sub_i32(int32_t a, int32_t b) {\n"
        "  if ((b < 0 && a > INT32_MAX + b) ||\n"
        "      (b > 0 && a < INT32_MIN + b)) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return a - b;\n"
        "}\n"
        "int32_t lang_rt_mul_i32(int32_t a, int32_t b) {\n"
        "  int64_t r = (int64_t)a * (int64_t)b;\n"
        "  if (r > INT32_MAX || r < INT32_MIN) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return (int32_t)r;\n"
        "}\n"
        "int32_t lang_rt_neg_i32(int32_t a) {\n"
        "  if (a == INT32_MIN) lang_rt_trap(\"R0002\", \"integer "
        "overflow\");\n"
        "  return -a;\n"
        "}\n"
        "int64_t lang_rt_add_i64(int64_t a, int64_t b) {\n"
        "  if ((b > 0 && a > INT64_MAX - b) ||\n"
        "      (b < 0 && a < INT64_MIN - b)) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return a + b;\n"
        "}\n"
        "int64_t lang_rt_sub_i64(int64_t a, int64_t b) {\n"
        "  if ((b < 0 && a > INT64_MAX + b) ||\n"
        "      (b > 0 && a < INT64_MIN + b)) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return a - b;\n"
        "}\n"
        "int64_t lang_rt_mul_i64(int64_t a, int64_t b) {\n"
        "  int64_t r = 0;\n"
        "  if (__builtin_mul_overflow(a, b, &r)) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return r;\n"
        "}\n"
        "int64_t lang_rt_neg_i64(int64_t a) {\n"
        "  if (a == INT64_MIN) lang_rt_trap(\"R0002\", \"integer "
        "overflow\");\n"
        "  return -a;\n"
        "}\n"
        "int32_t lang_rt_div_i32(int32_t a, int32_t b) {\n"
        "  if (b == 0) lang_rt_trap(\"R0003\", \"divide by zero\");\n"
        "  if (a == INT32_MIN && b == -1) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return a / b;\n"
        "}\n"
        "int32_t lang_rt_mod_i32(int32_t a, int32_t b) {\n"
        "  if (b == 0) lang_rt_trap(\"R0003\", \"divide by zero\");\n"
        "  if (a == INT32_MIN && b == -1) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return a % b;\n"
        "}\n"
        "int64_t lang_rt_div_i64(int64_t a, int64_t b) {\n"
        "  if (b == 0) lang_rt_trap(\"R0003\", \"divide by zero\");\n"
        "  if (a == INT64_MIN && b == -1) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return a / b;\n"
        "}\n"
        "int64_t lang_rt_mod_i64(int64_t a, int64_t b) {\n"
        "  if (b == 0) lang_rt_trap(\"R0003\", \"divide by zero\");\n"
        "  if (a == INT64_MIN && b == -1) lang_rt_trap(\"R0002\", "
        "\"integer overflow\");\n"
        "  return a % b;\n"
        "}\n"
        "uint32_t lang_rt_div_u32(uint32_t a, uint32_t b) {\n"
        "  if (b == 0u) lang_rt_trap(\"R0003\", \"divide by zero\");\n"
        "  return a / b;\n"
        "}\n"
        "uint32_t lang_rt_mod_u32(uint32_t a, uint32_t b) {\n"
        "  if (b == 0u) lang_rt_trap(\"R0003\", \"divide by zero\");\n"
        "  return a % b;\n"
        "}\n"
        "uint64_t lang_rt_div_u64(uint64_t a, uint64_t b) {\n"
        "  if (b == 0u) lang_rt_trap(\"R0003\", \"divide by zero\");\n"
        "  return a / b;\n"
        "}\n"
        "uint64_t lang_rt_mod_u64(uint64_t a, uint64_t b) {\n"
        "  if (b == 0u) lang_rt_trap(\"R0003\", \"divide by zero\");\n"
        "  return a % b;\n"
        "}\n", out);
  fputs("bool lang_rt_str_eq(LangStr a, LangStr b) {\n"
        "  if (a.len != b.len) return false;\n"
        "  if (a.len == 0) return true;\n"
        "  return memcmp(a.data, b.data, a.len) == 0;\n"
        "}\n"
        "int lang_rt_str_cmp(LangStr a, LangStr b) {\n"
        "  size_t n = a.len < b.len ? a.len : b.len;\n"
        "  int c = n > 0 ? memcmp(a.data, b.data, n) : 0;\n"
        "  if (c != 0) return c;\n"
        "  if (a.len < b.len) return -1;\n"
        "  if (a.len > b.len) return 1;\n"
        "  return 0;\n"
        "}\n"
        "uint64_t lang_rt_str_len(LangStr s) {\n"
        "  return (uint64_t)s.len;\n"
        "}\n"
        "void lang_rt_fatal(const char *msg) {\n"
        "  (void)fprintf(stderr, \"lang: runtime error: %s\\n\", msg);\n"
        "  (void)fflush(stderr);\n"
        "  exit(1);\n"
        "}\n"
        "LangStr lang_rt_str_concat(LangStr a, LangStr b) {\n"
        "  if (a.len > SIZE_MAX - b.len) lang_rt_fatal(\"string too large\");\n"
        "  size_t total = a.len + b.len;\n"
        "  unsigned char *p = (unsigned char *)malloc(total == 0 ? 1 : "
        "total);\n"
        "  if (p == NULL) lang_rt_fatal(\"out of memory\");\n"
        "  if (a.len > 0) memcpy(p, a.data, a.len);\n"
        "  if (b.len > 0) memcpy(p + a.len, b.data, b.len);\n"
        "  return (LangStr){ p, total };\n"
        "}\n"
        "void lang_rt_assert(bool v) {\n"
        "  if (!v) lang_rt_fatal(\"assertion failed\");\n"
        "}\n"
        "void lang_rt_print_str(LangStr s) {\n"
        "  if (s.len > 0) (void)fwrite(s.data, 1, s.len, stdout);\n"
        "}\n"
        "void lang_rt_print_i32(int32_t v) {\n"
        "  (void)fprintf(stdout, \"%\" PRId32, v);\n"
        "}\n"
        "void lang_rt_print_i64(int64_t v) {\n"
        "  (void)fprintf(stdout, \"%\" PRId64, v);\n"
        "}\n"
        "void lang_rt_print_u32(uint32_t v) {\n"
        "  (void)fprintf(stdout, \"%\" PRIu32, v);\n"
        "}\n"
        "void lang_rt_print_u64(uint64_t v) {\n"
        "  (void)fprintf(stdout, \"%\" PRIu64, v);\n"
        "}\n"
        "void lang_rt_print_bool(bool v) {\n"
        "  (void)fputs(v ? \"true\" : \"false\", stdout);\n"
        "}\n"
        "void lang_rt_print_nl(void) {\n"
        "  (void)fputc('\\n', stdout);\n"
        "}\n"
        "void lang_rt_eprint_str(LangStr s) {\n"
        "  if (s.len > 0) (void)fwrite(s.data, 1, s.len, stderr);\n"
        "}\n"
        "void lang_rt_eprint_nl(void) {\n"
        "  (void)fputc('\\n', stderr);\n"
        "}\n"
        "\n", out);
}

static void emit_strings(const LangIrModule *m, FILE *out) {
  for (size_t i = 0; i < m->n_strings; i++) {
    const LangIrString *s = &m->strings[i];
    if (s->len == 0) {
      fprintf(out, "const unsigned char lang_str_%zu[1] = {0};\n", i);
      continue;
    }
    fprintf(out, "const unsigned char lang_str_%zu[%zu] = {", i, s->len);
    for (size_t k = 0; k < s->len; k++) {
      if (k > 0) {
        fputc(',', out);
      }
      if (k % 16u == 0u) {
        fputs("\n  ", out);
      }
      fprintf(out, "0x%02x", (unsigned)s->data[k]);
    }
    fputs("\n};\n", out);
  }
  if (m->n_strings > 0) {
    fputc('\n', out);
  }
}

static void emit_typedefs(const LangIrModule *m, FILE *out) {
  for (size_t i = LANG_IR_PRIM_COUNT; i < m->n_types; i++) {
    const LangIrType *t = &m->types[i];
    if (t->kind == LIR_T_ARRAY) {
      char eb[128];
      c_type(m, t->elem, eb, sizeof(eb));
      long long len = (long long)t->len;
      if (len <= 0) {
        len = 1;
      }
      fprintf(out, "typedef struct LangArr_%zu {\n  %s data[%lld];\n} "
                   "LangArr_%zu;\n",
              i, eb, len, i);
    } else if (t->kind == LIR_T_STRUCT) {
      fprintf(out, "typedef struct LangStruct_%zu {\n", i);
      if (t->n_fields == 0) {
        fputs("  char _pad;\n", out);
      }
      for (uint32_t f = 0; f < t->n_fields; f++) {
        char fb[128];
        c_type(m, t->fields[f].type, fb, sizeof(fb));
        fprintf(out, "  %s f_%u;\n", fb, (unsigned)f);
      }
      fprintf(out, "} LangStruct_%zu;\n", i);
    } else if (t->kind == LIR_T_ENUM) {
      fprintf(out, "typedef struct LangEnum_%zu {\n  int32_t tag;\n  union {\n",
              i);
      if (t->n_variants == 0) {
        fputs("    char _pad;\n", out);
      }
      for (uint32_t v = 0; v < t->n_variants; v++) {
        if (t->variants[v].n_payload == 0) {
          fprintf(out, "    char v_%u;\n", (unsigned)v);
          continue;
        }
        fputs("    struct {\n", out);
        for (uint32_t p = 0; p < t->variants[v].n_payload; p++) {
          char pb[128];
          c_type(m, t->variants[v].payload_types[p], pb, sizeof(pb));
          fprintf(out, "      %s p_%u;\n", pb, (unsigned)p);
        }
        fprintf(out, "    } v_%u;\n", (unsigned)v);
      }
      fprintf(out, "  } u;\n} LangEnum_%zu;\n", i);
    }
  }
  if (m->n_types > LANG_IR_PRIM_COUNT) {
    fputc('\n', out);
  }
}

static void emit_proto_types(const LangIrModule *m, const uint32_t *types,
                             size_t n, FILE *out) {
  if (n == 0) {
    fputs("void", out);
    return;
  }
  for (size_t i = 0; i < n; i++) {
    char tb[128];
    c_type(m, types[i], tb, sizeof(tb));
    if (i > 0) {
      fputs(", ", out);
    }
    fputs(tb, out);
  }
}

static void emit_globals(const LangIrModule *m, FILE *out) {
  for (size_t i = 0; i < m->n_globals; i++) {
    char tb[128];
    char gname[128];
    c_type(m, m->globals[i].type, tb, sizeof(tb));
    c_global_name(&m->globals[i], i, gname, sizeof(gname));
    fprintf(out, "%s %s;\n", tb, gname);
  }
  if (m->n_globals > 0) {
    fputc('\n', out);
  }
}

static void emit_prototypes(const LangIrModule *m, FILE *out) {
  for (size_t i = 0; i < m->n_funcs; i++) {
    const LangIrFunction *fn = &m->funcs[i];
    char rb[128];
    char fname[160];
    c_type(m, fn->ret_type, rb, sizeof(rb));
    if (fn->is_extern) {
      fprintf(out, "extern %s %s(", rb, fn->name);
    } else {
      c_fn_name(fn, i, fname, sizeof(fname));
      fprintf(out, "%s %s(", rb, fname);
    }
    emit_proto_types(m, fn->param_types, fn->n_params, out);
    fputs(");\n", out);
  }
  fputc('\n', out);
}

/* ---------------------------------------------------------------------- */
/* Instruction emission                                                   */
/* ---------------------------------------------------------------------- */

static int op_pops(const LangIrModule *m, const LangIrFunction *fn,
                   const LangIrInstr *in) {
  (void)fn;
  switch (in->op) {
    case LIR_STORE_LOCAL:
    case LIR_STORE_GLOBAL:
    case LIR_NEG:
    case LIR_NOT:
    case LIR_BITNOT:
    case LIR_POP:
    case LIR_STR_LEN:
    case LIR_CAST:
      return 1;
    case LIR_JZ:
    case LIR_JNZ:
      return 1;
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
    case LIR_ARRAY_GET:
    case LIR_STR_GET:
      return 2;
    case LIR_ARRAY_SET:
      return 3;
    case LIR_ARRAY_NEW:
      return (int)in->a;
    case LIR_STRUCT_NEW:
      return (int)in->a;
    case LIR_STRUCT_GET:
    case LIR_ENUM_TAG:
    case LIR_ENUM_PAYLOAD:
      return 1;
    case LIR_STRUCT_SET:
      return 2;
    case LIR_ENUM_NEW:
      return (int)in->b;
    case LIR_CALL:
      return (int)m->funcs[in->a].n_params;
    case LIR_CALL_BUILTIN:
      return (int)in->b;
    case LIR_RET:
      return in->type == LIR_T_VOID ? 0 : 1;
    default:
      return 0;
  }
}

static int op_has_result(const LangIrInstr *in) {
  switch (in->op) {
    case LIR_PUSH_I32:
    case LIR_PUSH_I64:
    case LIR_PUSH_U32:
    case LIR_PUSH_U64:
    case LIR_PUSH_BOOL:
    case LIR_PUSH_F64:
    case LIR_PUSH_STR:
    case LIR_LOAD_LOCAL:
    case LIR_LOAD_GLOBAL:
    case LIR_ARRAY_NEW:
    case LIR_ARRAY_GET:
    case LIR_ARRAY_SET:
    case LIR_STRUCT_NEW:
    case LIR_STRUCT_GET:
    case LIR_STRUCT_SET:
    case LIR_ENUM_NEW:
    case LIR_ENUM_TAG:
    case LIR_ENUM_PAYLOAD:
    case LIR_STR_LEN:
    case LIR_STR_GET:
    case LIR_CAST:
    case LIR_NEG:
    case LIR_NOT:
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
    case LIR_DUP:
      return 1;
    case LIR_CALL:
      return in->type != LIR_T_VOID;
    case LIR_CALL_BUILTIN:
      return lang_ir_builtin_ret_type(in->a) != LIR_T_VOID;
    default:
      return 0;
  }
}

static uint32_t result_type(const LangIrModule *m, const LangIrInstr *in,
                            uint32_t top1) {
  switch (in->op) {
    case LIR_ARRAY_GET:
      return m->types[in->type].elem;
    case LIR_STRUCT_GET:
      return m->types[in->type].fields[in->a].type;
    case LIR_ENUM_TAG:
      return LIR_T_I32;
    case LIR_ENUM_PAYLOAD:
      return m->types[in->type].variants[in->a].payload_types[in->b];
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
    case LIR_NOT:
      return LIR_T_BOOL;
    case LIR_DUP:
      return top1;
    case LIR_STR_LEN:
    case LIR_STR_GET:
      return LIR_T_U32;
    case LIR_CALL_BUILTIN:
      return lang_ir_builtin_ret_type(in->a);
    default:
      return in->type;
  }
}

static void emit_var_assign(FILE *out, const char *varname) {
  fprintf(out, "  (void)%s;\n", varname);
}

static int emit_function(const LangIrModule *m, const LangIrFunction *fn,
                         size_t fi, FILE *out) {
  EmitFnInfo info;
  LangIrIssueList local_issues;
  lang_ir_issues_init(&local_issues);
  if (analyze_function(m, fn, fi, &info, &local_issues) != 0) {
    lang_ir_issues_free(&local_issues);
    return 1;
  }
  lang_ir_issues_free(&local_issues);
  char rb[128];
  char fname[160];
  c_type(m, fn->ret_type, rb, sizeof(rb));
  c_fn_name(fn, fi, fname, sizeof(fname));
  fprintf(out, "%s %s(", rb, fname);
  if (fn->n_params == 0) {
    fputs("void", out);
  } else {
    for (size_t i = 0; i < fn->n_params; i++) {
      char tb[128];
      c_type(m, fn->param_types[i], tb, sizeof(tb));
      if (i > 0) {
        fputs(", ", out);
      }
      fprintf(out, "%s l_%zu", tb, i);
    }
  }
  fputs(") {\n", out);
  for (size_t i = 0; i < fn->n_locals; i++) {
    char tb[128];
    char zb[128];
    c_type(m, fn->locals[i].type, tb, sizeof(tb));
    c_zero_expr(m, fn->locals[i].type, zb, sizeof(zb));
    if (i < fn->n_params) {
      fprintf(out, "  (void)l_%zu;\n", i);
    } else {
      fprintf(out, "  %s l_%zu = %s;\n  (void)l_%zu;\n", tb, i, zb, i);
    }
  }
  for (size_t i = 0; i < info.n_vars; i++) {
    char tb[128];
    char zb[128];
    char vn[64];
    c_type(m, info.vars[i].type, tb, sizeof(tb));
    c_zero_expr(m, info.vars[i].type, zb, sizeof(zb));
    c_var_name(vn, sizeof(vn), info.vars[i].depth, info.vars[i].type);
    fprintf(out, "  %s %s = %s;\n", tb, vn, zb);
  }
  /* Temporary storage for array updates (avoid aliasing source/result). */
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (info.depth_before[i] != SIZE_MAX && in->op == LIR_ARRAY_SET) {
      char tb[128];
      char zb[128];
      c_type(m, in->type, tb, sizeof(tb));
      c_zero_expr(m, in->type, zb, sizeof(zb));
      fprintf(out, "  %s a_set_%zu = %s;\n", tb, i, zb);
    }
  }
  /* Which labels are referenced by jumps (avoid unused C labels). */
  unsigned char *label_used = NULL;
  if (fn->n_labels > 0) {
    label_used = (unsigned char *)calloc(fn->n_labels, 1u);
    if (label_used == NULL) {
      cinfo_free(&info);
      return 1;
    }
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (info.depth_before[i] == SIZE_MAX) {
        continue;
      }
      if ((in->op == LIR_JMP || in->op == LIR_JZ ||
           in->op == LIR_JNZ) &&
          in->a < fn->n_labels) {
        label_used[in->a] = 1;
      }
    }
  }
  for (size_t pos = 0; pos < fn->n_instrs; pos++) {
    if (info.depth_before[pos] == SIZE_MAX) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    size_t d = info.depth_before[pos];
    uint32_t top1 = info.top1[pos];
    uint32_t top2 = info.top2[pos];
    int pops = op_pops(m, fn, in);
    int has_res = op_has_result(in);
    uint32_t rtype = has_res ? result_type(m, in, top1) : LIR_T_VOID;
    size_t rdepth = d == (size_t)pops ? 0 : d - (size_t)pops;
    if (has_res) {
      rdepth = d - (size_t)pops + 1u;
    }
    char resvar[64];
    resvar[0] = '\0';
    if (has_res) {
      c_var_name(resvar, sizeof(resvar), rdepth, rtype);
    }
    char vtop[64];
    char vsecond[64];
    vtop[0] = '\0';
    vsecond[0] = '\0';
    if (d >= 1) {
      c_var_name(vtop, sizeof(vtop), d, top1);
    }
    if (d >= 2) {
      c_var_name(vsecond, sizeof(vsecond), d - 1u, top2);
    }
    switch (in->op) {
      case LIR_NOP:
        break;
      case LIR_LABEL:
        if (label_used != NULL && in->a < fn->n_labels &&
            label_used[in->a] != 0) {
          fprintf(out, "L_%zu_%u: ;\n", fi, (unsigned)in->a);
        }
        break;
      case LIR_PUSH_I32:
        fprintf(out, "  %s = (int32_t)%lld;\n", resvar,
                (long long)in->i64);
        emit_var_assign(out, resvar);
        break;
      case LIR_PUSH_I64:
        fprintf(out, "  %s = (int64_t)%lldLL;\n", resvar,
                (long long)in->i64);
        emit_var_assign(out, resvar);
        break;
      case LIR_PUSH_U32:
        fprintf(out, "  %s = (uint32_t)%lluU;\n", resvar,
                (unsigned long long)in->u64);
        emit_var_assign(out, resvar);
        break;
      case LIR_PUSH_U64:
        fprintf(out, "  %s = (uint64_t)%lluULL;\n", resvar,
                (unsigned long long)in->u64);
        emit_var_assign(out, resvar);
        break;
      case LIR_PUSH_BOOL:
        fprintf(out, "  %s = %s;\n", resvar,
                in->u64 != 0 ? "true" : "false");
        emit_var_assign(out, resvar);
        break;
      case LIR_PUSH_F64:
        fprintf(out, "  %s = %a;\n", resvar, in->f64);
        emit_var_assign(out, resvar);
        break;
      case LIR_PUSH_STR:
        fprintf(out, "  %s = (LangStr){ lang_str_%u, (size_t)%zu };\n",
                resvar, (unsigned)in->a, m->strings[in->a].len);
        emit_var_assign(out, resvar);
        break;
      case LIR_LOAD_LOCAL:
        fprintf(out, "  %s = l_%u;\n", resvar, (unsigned)in->a);
        emit_var_assign(out, resvar);
        break;
      case LIR_STORE_LOCAL:
        fprintf(out, "  l_%u = %s;\n", (unsigned)in->a, vtop);
        break;
      case LIR_LOAD_GLOBAL: {
        char gname[128];
        c_global_name(&m->globals[in->a], in->a, gname, sizeof(gname));
        fprintf(out, "  %s = %s;\n", resvar, gname);
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_STORE_GLOBAL: {
        char gname[128];
        c_global_name(&m->globals[in->a], in->a, gname, sizeof(gname));
        fprintf(out, "  %s = %s;\n", gname, vtop);
        break;
      }
      case LIR_ARRAY_NEW: {
        char tb[128];
        c_type(m, in->type, tb, sizeof(tb));
        if (in->a == 0) {
          fprintf(out, "  %s = (%s){0};\n", resvar, tb);
        } else {
          const LangIrType *t = &m->types[in->type];
          char eb[128];
          c_type(m, t->elem, eb, sizeof(eb));
          fprintf(out, "  %s = (%s){ .data = { ", resvar, tb);
          for (uint32_t k = 0; k < in->a; k++) {
            char ev[64];
            size_t edepth = d - (size_t)in->a + 1u + (size_t)k;
            c_var_name(ev, sizeof(ev), edepth, t->elem);
            if (k > 0) {
              fputs(", ", out);
            }
            fputs(ev, out);
          }
          fputs(" } };\n", out);
          (void)eb;
        }
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_ARRAY_GET: {
        const LangIrType *t = &m->types[in->type];
        char arrv[64];
        c_var_name(arrv, sizeof(arrv), d - 1u, in->type);
        fprintf(out,
                "  lang_rt_bounds((size_t)(%s), (size_t)%lld);\n"
                "  %s = %s.data[(size_t)(%s)];\n",
                vtop, (long long)(t->len < 0 ? 0 : t->len), resvar, arrv,
                vtop);
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_ARRAY_SET: {
        char arrv[64];
        c_var_name(arrv, sizeof(arrv), d - 2u, in->type);
        const LangIrType *t = &m->types[in->type];
        fprintf(out,
                "  a_set_%zu = %s;\n"
                "  lang_rt_bounds((size_t)(%s), (size_t)%lld);\n"
                "  a_set_%zu.data[(size_t)(%s)] = %s;\n"
                "  %s = a_set_%zu;\n",
                pos, arrv, vsecond,
                (long long)(t->len < 0 ? 0 : t->len), pos, vsecond, vtop,
                resvar, pos);
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_STRUCT_NEW: {
        char tb[128];
        c_type(m, in->type, tb, sizeof(tb));
        if (in->a == 0) {
          fprintf(out, "  %s = (%s){0};\n", resvar, tb);
        } else {
          const LangIrType *t = &m->types[in->type];
          fprintf(out, "  %s = (%s){", resvar, tb);
          for (uint32_t k = 0; k < in->a; k++) {
            char fv[64];
            size_t fdepth = d - (size_t)in->a + 1u + (size_t)k;
            c_var_name(fv, sizeof(fv), fdepth, t->fields[k].type);
            if (k > 0) {
              fputs(", ", out);
            }
            fprintf(out, ".f_%u = %s", (unsigned)k, fv);
          }
          fputs(" };\n", out);
        }
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_STRUCT_GET: {
        const LangIrType *t = &m->types[in->type];
        char ftb[128];
        c_type(m, t->fields[in->a].type, ftb, sizeof(ftb));
        (void)ftb;
        fprintf(out, "  %s = %s.f_%u;\n", resvar, vtop,
                (unsigned)in->a);
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_STRUCT_SET:
        fprintf(out, "  %s.f_%u = %s;\n", resvar, (unsigned)in->a, vtop);
        emit_var_assign(out, resvar);
        break;
      case LIR_ENUM_NEW: {
        const LangIrType *t = &m->types[in->type];
        char tb[128];
        c_type(m, in->type, tb, sizeof(tb));
        if (in->b == 0) {
          fprintf(out, "  %s = (%s){ .tag = %d };\n", resvar, tb,
                  (int)in->a);
        } else {
          const LangIrVariant *v = &t->variants[in->a];
          fprintf(out, "  %s = (%s){ .tag = %d, .u.v_%u = {", resvar, tb,
                  (int)in->a, (unsigned)in->a);
          for (uint32_t k = 0; k < in->b; k++) {
            char pv[64];
            size_t pdepth = d - (size_t)in->b + 1u + (size_t)k;
            c_var_name(pv, sizeof(pv), pdepth, v->payload_types[k]);
            if (k > 0) {
              fputs(", ", out);
            }
            fprintf(out, ".p_%u = %s", (unsigned)k, pv);
          }
          fputs(" } };\n", out);
        }
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_ENUM_TAG:
        fprintf(out, "  %s = %s.tag;\n", resvar, vtop);
        emit_var_assign(out, resvar);
        break;
      case LIR_ENUM_PAYLOAD:
        fprintf(out, "  %s = %s.u.v_%u.p_%u;\n", resvar, vtop,
                (unsigned)in->a, (unsigned)in->b);
        emit_var_assign(out, resvar);
        break;
      case LIR_STR_LEN: {
        char sv[64];
        c_var_name(sv, sizeof(sv), d, LIR_T_STR);
        fprintf(out, "  %s = (uint32_t)%s.len;\n", resvar, sv);
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_STR_GET: {
        char sv[64];
        c_var_name(sv, sizeof(sv), d - 1u, LIR_T_STR);
        fprintf(out,
                "  lang_rt_bounds((size_t)(%s), %s.len);\n"
                "  %s = (uint32_t)%s.data[(size_t)(%s)];\n",
                vtop, sv, resvar, sv, vtop);
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_CAST: {
        char tb[128];
        c_type(m, in->type, tb, sizeof(tb));
        LangTypeKind src_kind = (LangTypeKind)in->a;
        if (src_kind == LANG_TYPE_U8) {
          fprintf(out, "  %s = (uint32_t)(uint8_t)%s;\n", resvar, vtop);
        } else if (src_kind == LANG_TYPE_U16) {
          fprintf(out, "  %s = (uint32_t)(uint16_t)%s;\n", resvar, vtop);
        } else if (src_kind == LANG_TYPE_I8) {
          fprintf(out, "  %s = (int32_t)(int8_t)%s;\n", resvar, vtop);
        } else if (src_kind == LANG_TYPE_I16) {
          fprintf(out, "  %s = (int32_t)(int16_t)%s;\n", resvar, vtop);
        } else {
          fprintf(out, "  %s = (%s)%s;\n", resvar, tb, vtop);
        }
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_NEG: {
        char v[64];
        c_var_name(v, sizeof(v), d, in->type);
        if (in->type == LIR_T_I32) {
          fprintf(out, "  %s = lang_rt_neg_i32(%s);\n", v, v);
        } else if (in->type == LIR_T_I64) {
          fprintf(out, "  %s = lang_rt_neg_i64(%s);\n", v, v);
        } else if (in->type == LIR_T_U32) {
          fprintf(out, "  %s = (uint32_t)(0u - %s);\n", v, v);
        } else if (in->type == LIR_T_U64) {
          fprintf(out, "  %s = (uint64_t)(0ULL - %s);\n", v, v);
        } else {
          fprintf(out, "  %s = -%s;\n", v, v);
        }
        emit_var_assign(out, v);
        break;
      }
      case LIR_NOT: {
        char v[64];
        c_var_name(v, sizeof(v), d, LIR_T_BOOL);
        fprintf(out, "  %s = !%s;\n", v, v);
        emit_var_assign(out, v);
        break;
      }
      case LIR_BITNOT: {
        char v[64];
        c_var_name(v, sizeof(v), d, in->type);
        fprintf(out, "  %s = ~%s;\n", v, v);
        emit_var_assign(out, v);
        break;
      }
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL: {
        char lhs[64];
        char rhs[64];
        c_var_name(lhs, sizeof(lhs), d - 1u, in->type);
        c_var_name(rhs, sizeof(rhs), d, in->type);
        if (in->op == LIR_ADD && in->type == LIR_T_STR) {
          fprintf(out, "  %s = lang_rt_str_concat(%s, %s);\n", lhs, lhs,
                  rhs);
          emit_var_assign(out, lhs);
          break;
        }
        const char *fnc = NULL;
        const char *op = NULL;
        if (in->type == LIR_T_I32) {
          fnc = in->op == LIR_ADD
                    ? "lang_rt_add_i32"
                    : (in->op == LIR_SUB ? "lang_rt_sub_i32"
                                         : "lang_rt_mul_i32");
        } else if (in->type == LIR_T_I64) {
          fnc = in->op == LIR_ADD
                    ? "lang_rt_add_i64"
                    : (in->op == LIR_SUB ? "lang_rt_sub_i64"
                                         : "lang_rt_mul_i64");
        } else {
          op = in->op == LIR_ADD ? "+" : (in->op == LIR_SUB ? "-" : "*");
        }
        if (fnc != NULL) {
          fprintf(out, "  %s = %s(%s, %s);\n", lhs, fnc, lhs, rhs);
        } else {
          fprintf(out, "  %s = %s %s %s;\n", lhs, lhs, op, rhs);
        }
        emit_var_assign(out, lhs);
        break;
      }
      case LIR_DIV:
      case LIR_MOD: {
        char lhs[64];
        char rhs[64];
        c_var_name(lhs, sizeof(lhs), d - 1u, in->type);
        c_var_name(rhs, sizeof(rhs), d, in->type);
        const char *fnc = NULL;
        if (in->type == LIR_T_I32) {
          fnc = in->op == LIR_DIV ? "lang_rt_div_i32" : "lang_rt_mod_i32";
        } else if (in->type == LIR_T_I64) {
          fnc = in->op == LIR_DIV ? "lang_rt_div_i64" : "lang_rt_mod_i64";
        } else if (in->type == LIR_T_U32) {
          fnc = in->op == LIR_DIV ? "lang_rt_div_u32" : "lang_rt_mod_u32";
        } else if (in->type == LIR_T_U64) {
          fnc = in->op == LIR_DIV ? "lang_rt_div_u64" : "lang_rt_mod_u64";
        }
        if (fnc != NULL) {
          fprintf(out, "  %s = %s(%s, %s);\n", lhs, fnc, lhs, rhs);
        } else {
          fprintf(out, "  %s = %s / %s;\n", lhs, lhs, rhs);
        }
        emit_var_assign(out, lhs);
        break;
      }
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR: {
        char lhs[64];
        char rhs[64];
        c_var_name(lhs, sizeof(lhs), d - 1u, in->type);
        c_var_name(rhs, sizeof(rhs), d, in->type);
        const char *op = in->op == LIR_BITAND
                             ? "&"
                             : (in->op == LIR_BITOR
                                    ? "|"
                                    : (in->op == LIR_BITXOR
                                           ? "^"
                                           : (in->op == LIR_SHL ? "<<" : ">>")));
        fprintf(out, "  %s = %s %s %s;\n", lhs, lhs, op, rhs);
        emit_var_assign(out, lhs);
        break;
      }
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE: {
        char lhs[64];
        char rhs[64];
        c_var_name(lhs, sizeof(lhs), d - 1u, in->type);
        c_var_name(rhs, sizeof(rhs), d, in->type);
        if ((in->op == LIR_EQ || in->op == LIR_NE) &&
            in->type == LIR_T_STR) {
          fprintf(out, "  %s = %slang_rt_str_eq(%s, %s);\n", resvar,
                  in->op == LIR_NE ? "!" : "", lhs, rhs);
        } else if (in->type == LIR_T_STR) {
          const char *op = in->op == LIR_LT   ? "<"
                           : in->op == LIR_LE ? "<="
                           : in->op == LIR_GT ? ">"
                                              : ">=";
          fprintf(out, "  %s = lang_rt_str_cmp(%s, %s) %s 0;\n", resvar,
                  lhs, rhs, op);
        } else {
          const char *op = "==";
          switch (in->op) {
            case LIR_EQ:
              op = "==";
              break;
            case LIR_NE:
              op = "!=";
              break;
            case LIR_LT:
              op = "<";
              break;
            case LIR_LE:
              op = "<=";
              break;
            case LIR_GT:
              op = ">";
              break;
            case LIR_GE:
              op = ">=";
              break;
            default:
              break;
          }
          fprintf(out, "  %s = %s %s %s;\n", resvar, lhs, op, rhs);
        }
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_DUP: {
        char src[64];
        c_var_name(src, sizeof(src), d, top1);
        fprintf(out, "  %s = %s;\n", resvar, src);
        emit_var_assign(out, resvar);
        break;
      }
      case LIR_POP:
        break;
      case LIR_JMP:
        fprintf(out, "  goto L_%zu_%u;\n", fi, (unsigned)in->a);
        break;
      case LIR_JZ:
        fprintf(out, "  if (!%s) goto L_%zu_%u;\n", vtop, fi,
                (unsigned)in->a);
        break;
      case LIR_JNZ:
        fprintf(out, "  if (%s) goto L_%zu_%u;\n", vtop, fi,
                (unsigned)in->a);
        break;
      case LIR_CALL: {
        const LangIrFunction *callee = &m->funcs[in->a];
        char cname[160];
        if (callee->is_extern) {
          snprintf(cname, sizeof(cname), "%s", callee->name);
        } else {
          c_fn_name(callee, in->a, cname, sizeof(cname));
        }
        if (has_res) {
          fprintf(out, "  %s = ", resvar);
        } else {
          fputs("  ", out);
        }
        fprintf(out, "%s(", cname);
        for (size_t k = 0; k < callee->n_params; k++) {
          char av[64];
          size_t adepth = d - callee->n_params + 1u + k;
          c_var_name(av, sizeof(av), adepth, callee->param_types[k]);
          if (k > 0) {
            fputs(", ", out);
          }
          fputs(av, out);
        }
        fputs(");\n", out);
        if (has_res) {
          emit_var_assign(out, resvar);
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        const char *helper = "lang_rt_print_nl";
        switch (in->a) {
          case LIR_B_PRINT_STR:
            helper = "lang_rt_print_str";
            break;
          case LIR_B_PRINT_I32:
            helper = "lang_rt_print_i32";
            break;
          case LIR_B_PRINT_I64:
            helper = "lang_rt_print_i64";
            break;
          case LIR_B_PRINT_U32:
            helper = "lang_rt_print_u32";
            break;
          case LIR_B_PRINT_U64:
            helper = "lang_rt_print_u64";
            break;
          case LIR_B_PRINT_BOOL:
            helper = "lang_rt_print_bool";
            break;
          case LIR_B_PRINT_NL:
            helper = "lang_rt_print_nl";
            break;
          case LIR_B_EPRINT_STR:
            helper = "lang_rt_eprint_str";
            break;
          case LIR_B_EPRINT_NL:
            helper = "lang_rt_eprint_nl";
            break;
          case LIR_B_ASSERT:
            helper = "lang_rt_assert";
            break;
          case LIR_B_STR_LEN:
            helper = "lang_rt_str_len";
            break;
          case LIR_B_STR_CONCAT:
            helper = "lang_rt_str_concat";
            break;
          default:
            break;
        }
        if (has_res) {
          fprintf(out, "  %s = ", resvar);
        } else {
          fputs("  ", out);
        }
        fprintf(out, "%s(", helper);
        if (in->b == 1u) {
          fputs(vtop, out);
        } else if (in->b == 2u) {
          char a0[64];
          char a1[64];
          uint32_t t0 = lang_ir_builtin_arg_type(in->a, 0);
          uint32_t t1 = lang_ir_builtin_arg_type(in->a, 1);
          c_var_name(a0, sizeof(a0), d - 1u, t0);
          c_var_name(a1, sizeof(a1), d, t1);
          fprintf(out, "%s, %s", a0, a1);
        }
        fputs(");\n", out);
        if (has_res) {
          emit_var_assign(out, resvar);
        }
        break;
      }
      case LIR_RET:
        if (in->type == LIR_T_VOID) {
          fputs("  return;\n", out);
        } else {
          fprintf(out, "  return %s;\n", vtop);
        }
        break;
      default:
        break;
    }
  }
  free(label_used);
  if (fn->ret_type != LIR_T_VOID) {
    char zb[128];
    c_zero_expr(m, fn->ret_type, zb, sizeof(zb));
    fprintf(out, "  return %s;\n", zb);
  }
  fputs("}\n\n", out);
  cinfo_free(&info);
  return 0;
}

int lang_emit_c(const LangIrModule *mod, FILE *out,
                LangIrIssueList *issues) {
  if (issues == NULL || mod == NULL || out == NULL) {
    return 1;
  }
  size_t before = issues->count;
  size_t main_idx = SIZE_MAX;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (!mod->funcs[i].is_extern &&
        mod->funcs[i].name != NULL &&
        strcmp(mod->funcs[i].name, "main") == 0) {
      main_idx = i;
      break;
    }
  }
  if (main_idx == SIZE_MAX) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "cannot emit C: missing main function");
    return 1;
  }
  emit_preamble(out);
  emit_typedefs(mod, out);
  emit_strings(mod, out);
  emit_globals(mod, out);
  emit_prototypes(mod, out);
  for (size_t i = 0; i < mod->n_funcs; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    if (emit_function(mod, fn, i, out) != 0) {
      (void)lang_ir_issue_add(issues, "E0000",
                              fn->name != NULL ? fn->name : "?",
                              SIZE_MAX,
                              "failed to emit C for function");
      return 1;
    }
  }
  fputs("int main(void) {\n", out);
  if (mod->has_init) {
    char init_name[160];
    c_fn_name(&mod->funcs[mod->init_func], mod->init_func, init_name,
              sizeof(init_name));
    fprintf(out, "  %s();\n", init_name);
  }
  const LangIrFunction *mf = &mod->funcs[main_idx];
  char main_name[160];
  c_fn_name(mf, main_idx, main_name, sizeof(main_name));
  if (mf->ret_type == LIR_T_VOID) {
    fprintf(out, "  %s();\n  return 0;\n}\n", main_name);
  } else {
    char rb[128];
    c_type(mod, mf->ret_type, rb, sizeof(rb));
    fprintf(out,
            "  %s lang_ret = %s();\n  return (int)lang_ret;\n}\n", rb,
            main_name);
  }
  return issues->count > before ? 1 : 0;
}
