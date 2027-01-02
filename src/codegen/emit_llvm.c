#include "emit_llvm.h"

#include "../backend/ext_abi.h"
#include "../ir/ssa.h"
#include "../ir/tailcall.h"
#include "../ir/verify.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------------------------------------------------------------- */
/* Naming and types                                                       */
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

static void type_text(const LangIrModule *m, uint32_t t, char *buf,
                      size_t cap) {
  if (cap == 0) {
    return;
  }
  if (m == NULL || t >= m->n_types) {
    snprintf(buf, cap, "void");
    return;
  }
  switch (m->types[t].kind) {
    case LIR_T_VOID:
      snprintf(buf, cap, "void");
      break;
    case LIR_T_BOOL:
      snprintf(buf, cap, "i1");
      break;
    case LIR_T_I32:
    case LIR_T_U32:
      snprintf(buf, cap, "i32");
      break;
    case LIR_T_I64:
    case LIR_T_U64:
    case LIR_T_FN:
      snprintf(buf, cap, "i64");
      break;
    case LIR_T_F64:
      snprintf(buf, cap, "double");
      break;
    case LIR_T_STR:
      snprintf(buf, cap, "%%lang.str");
      break;
    case LIR_T_ARRAY:
    case LIR_T_STRUCT:
    case LIR_T_ENUM:
      snprintf(buf, cap, "%%lang.t%u", (unsigned)t);
      break;
    default:
      snprintf(buf, cap, "void");
      break;
  }
}

static void compact_scalar_type_text(const LangIrModule *m, uint32_t canonical,
                                     uint8_t width, char *buf, size_t cap) {
  if (cap == 0u) {
    return;
  }
  if (width == 0u) {
    type_text(m, canonical, buf, cap);
    return;
  }
  snprintf(buf, cap, "i%u", (unsigned)width * 8u);
}

static void struct_field_type_text(const LangIrModule *m,
                                   const LangIrField *field, char *buf,
                                   size_t cap) {
  compact_scalar_type_text(m, field->type, field->compact_width, buf, cap);
}

static void array_elem_type_text(const LangIrModule *m, const LangIrType *t,
                                 char *buf, size_t cap) {
  compact_scalar_type_text(m, t->elem, t->compact_elem_width, buf, cap);
}

static void fn_symbol_name(const LangIrFunction *fn, size_t idx, char *buf,
                           size_t cap) {
  if (fn->is_extern) {
    snprintf(buf, cap, "%s", fn->name != NULL ? fn->name : "");
    return;
  }
  char san[65];
  sanitize_ident(fn->name, san, sizeof(san));
  snprintf(buf, cap, "lang_fn_%zu_%s", idx, san);
}

static void global_symbol_name(const LangIrGlobal *g, size_t idx, char *buf,
                               size_t cap) {
  char san[65];
  sanitize_ident(g->name, san, sizeof(san));
  snprintf(buf, cap, "lang_g_%zu_%s", idx, san);
}

static void slot_ref(char *buf, size_t cap, size_t depth, uint32_t type) {
  snprintf(buf, cap, "%%s%zu_%u", depth, (unsigned)type);
}

/* ---------------------------------------------------------------------- */
/* Stack analysis for code emission                                       */
/* ---------------------------------------------------------------------- */

typedef struct SlotPair {
  size_t depth;
  uint32_t type;
} SlotPair;

typedef struct FnInfo {
  size_t *depth_before; /* SIZE_MAX when unreachable */
  uint32_t *top1;
  uint32_t *top2;
  SlotPair *slots;
  size_t n_slots;
  size_t cap_slots;
} FnInfo;

typedef struct EState {
  int seen;
  uint32_t *stack;
  size_t depth;
  size_t cap;
} EState;

static void info_free(FnInfo *info) {
  free(info->depth_before);
  free(info->top1);
  free(info->top2);
  free(info->slots);
  memset(info, 0, sizeof(*info));
}

static int info_add_slot(FnInfo *info, size_t depth, uint32_t type) {
  for (size_t i = 0; i < info->n_slots; i++) {
    if (info->slots[i].depth == depth && info->slots[i].type == type) {
      return 0;
    }
  }
  if (info->n_slots == info->cap_slots) {
    size_t nc = info->cap_slots == 0 ? 16u : info->cap_slots * 2u;
    SlotPair *grown =
        (SlotPair *)realloc(info->slots, nc * sizeof(SlotPair));
    if (grown == NULL) {
      return -1;
    }
    info->slots = grown;
    info->cap_slots = nc;
  }
  info->slots[info->n_slots].depth = depth;
  info->slots[info->n_slots].type = type;
  info->n_slots++;
  return 0;
}

static void estate_free(EState *s) {
  free(s->stack);
  memset(s, 0, sizeof(*s));
}

static int estate_copy(EState *dst, const EState *src) {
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

static int estate_push(EState *s, uint32_t type) {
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

static void estate_pop(EState *s, size_t n) {
  if (n > s->depth) {
    s->depth = 0;
  } else {
    s->depth -= n;
  }
}

static int estate_merge(EState *states, size_t target, const EState *src,
                        int *changed) {
  EState *dst = &states[target];
  *changed = 0;
  if (!dst->seen) {
    if (estate_copy(dst, src) != 0) {
      return -1;
    }
    *changed = 1;
  }
  return 0;
}

static int enqueue_pos(size_t **queue, size_t *qlen, size_t *qcap,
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
                            FnInfo *info, LangIrIssueList *issues) {
  memset(info, 0, sizeof(*info));
  size_t n = fn->n_instrs;
  info->depth_before = (size_t *)malloc((n == 0 ? 1u : n) * sizeof(size_t));
  info->top1 = (uint32_t *)malloc((n == 0 ? 1u : n) * sizeof(uint32_t));
  info->top2 = (uint32_t *)malloc((n == 0 ? 1u : n) * sizeof(uint32_t));
  if (info->depth_before == NULL || info->top1 == NULL ||
      info->top2 == NULL) {
    info_free(info);
    (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                            "out of memory in LLVM emitter");
    return 1;
  }
  for (size_t i = 0; i < n; i++) {
    info->depth_before[i] = SIZE_MAX;
    info->top1[i] = LANG_IR_NO_INDEX;
    info->top2[i] = LANG_IR_NO_INDEX;
  }
  uint32_t *label_pos = NULL;
  if (fn->n_labels > 0) {
    label_pos = (uint32_t *)malloc(fn->n_labels * sizeof(uint32_t));
    if (label_pos == NULL) {
      info_free(info);
      (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                              "out of memory in LLVM emitter");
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
  EState *states = (EState *)calloc(n == 0 ? 1u : n, sizeof(EState));
  if (states == NULL) {
    free(label_pos);
    info_free(info);
    (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                            "out of memory in LLVM emitter");
    return 1;
  }
  size_t *queue = NULL;
  size_t qlen = 0;
  size_t qcap = 0;
  int rc = 0;
  if (n > 0) {
    states[0].seen = 1;
    if (enqueue_pos(&queue, &qlen, &qcap, 0) != 0) {
      rc = 1;
    }
  }
  while (qlen > 0 && rc == 0) {
    size_t pos = queue[0];
    if (qlen > 1) {
      memmove(&queue[0], &queue[1], (qlen - 1u) * sizeof(size_t));
    }
    qlen--;
    const EState *base = &states[pos];
    info->depth_before[pos] = base->depth;
    if (base->depth >= 1) {
      info->top1[pos] = base->stack[base->depth - 1u];
    }
    if (base->depth >= 2) {
      info->top2[pos] = base->stack[base->depth - 2u];
    }
    EState cur;
    if (estate_copy(&cur, base) != 0) {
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
        break;
      case LIR_JMP:
        fallthrough = 0;
        jump_label = (int)in->a;
        break;
      case LIR_RET:
        fallthrough = 0;
        if (in->type != LIR_T_VOID) {
          estate_pop(&cur, 1);
        }
        break;
      case LIR_PUSH_I32:
      case LIR_PUSH_I64:
      case LIR_PUSH_U32:
      case LIR_PUSH_U64:
      case LIR_PUSH_BOOL:
      case LIR_PUSH_F64:
      case LIR_PUSH_STR:
      case LIR_FN_ADDR:
      case LIR_LOAD_LOCAL:
      case LIR_LOAD_GLOBAL:
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STORE_LOCAL:
      case LIR_STORE_GLOBAL:
        estate_pop(&cur, 1);
        break;
      case LIR_ARRAY_NEW:
        estate_pop(&cur, in->a);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ARRAY_GET: {
        uint32_t elem = m->types[in->type].elem;
        estate_pop(&cur, 2);
        if (estate_push(&cur, elem) != 0 ||
            info_add_slot(info, cur.depth, elem) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_ARRAY_SET:
        estate_pop(&cur, 3);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STRUCT_NEW:
        estate_pop(&cur, in->a);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STRUCT_GET: {
        uint32_t ft = m->types[in->type].fields[in->a].type;
        estate_pop(&cur, 1);
        if (estate_push(&cur, ft) != 0 ||
            info_add_slot(info, cur.depth, ft) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_STRUCT_SET:
        estate_pop(&cur, 2);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_NEW:
        estate_pop(&cur, in->b);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_TAG:
        estate_pop(&cur, 1);
        if (estate_push(&cur, LIR_T_I32) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_I32) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_PAYLOAD: {
        uint32_t pt =
            m->types[in->type].variants[in->a].payload_types[in->b];
        estate_pop(&cur, 1);
        if (estate_push(&cur, pt) != 0 ||
            info_add_slot(info, cur.depth, pt) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_STR_LEN:
        estate_pop(&cur, 1);
        if (estate_push(&cur, LIR_T_U32) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_U32) != 0) {
          rc = 1;
        }
        break;
      case LIR_STR_GET:
        estate_pop(&cur, 2);
        if (estate_push(&cur, LIR_T_U32) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_U32) != 0) {
          rc = 1;
        }
        break;
      case LIR_BOX_NEW:
        estate_pop(&cur, 1);
        if (estate_push(&cur, LIR_T_I64) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_BOX_GET:
        estate_pop(&cur, 1);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_BOX_SET:
        estate_pop(&cur, 2);
        if (estate_push(&cur, LIR_T_I64) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_BOX_FREE:
        estate_pop(&cur, 1);
        break;
      case LIR_LADDR_LOCAL:
      case LIR_LADDR_GLOBAL:
        if (estate_push(&cur, LIR_T_I64) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_NEW:
        estate_pop(&cur, 2);
        if (estate_push(&cur, LIR_T_I64) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_LFIELD_ADDR:
      case LIR_VIEW_TARGET:
      case LIR_LARRAY_ADDR:
      case LIR_VIEW_INDEX_ADDR:
        estate_pop(&cur, in->op == LIR_LFIELD_ADDR ||
                               in->op == LIR_VIEW_TARGET
                           ? 1
                           : 2);
        if (estate_push(&cur, LIR_T_I64) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_PTR_LOAD:
      case LIR_VIEW_GET:
        estate_pop(&cur, 1);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_PTR_STORE:
      case LIR_VIEW_SET:
        estate_pop(&cur, 2);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_INDEX_GET:
        estate_pop(&cur, 2);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_INDEX_SET:
        estate_pop(&cur, 3);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_CAST:
      case LIR_NEG:
      case LIR_NOT:
      case LIR_BITNOT:
        estate_pop(&cur, 1);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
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
        estate_pop(&cur, 2);
        if (estate_push(&cur, in->type) != 0 ||
            info_add_slot(info, cur.depth, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE:
        estate_pop(&cur, 2);
        if (estate_push(&cur, LIR_T_BOOL) != 0 ||
            info_add_slot(info, cur.depth, LIR_T_BOOL) != 0) {
          rc = 1;
        }
        break;
      case LIR_DUP: {
        uint32_t top = 0;
        if (cur.depth > 0) {
          top = cur.stack[cur.depth - 1u];
        }
        if (estate_push(&cur, top) != 0 ||
            info_add_slot(info, cur.depth, top) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_POP:
        estate_pop(&cur, 1);
        break;
      case LIR_JZ:
      case LIR_JNZ:
        estate_pop(&cur, 1);
        conditional = 1;
        jump_label = (int)in->a;
        break;
      case LIR_CALL: {
        const LangIrFunction *callee = &m->funcs[in->a];
        estate_pop(&cur, callee->n_params);
        if (callee->ret_type != LIR_T_VOID) {
          if (estate_push(&cur, callee->ret_type) != 0 ||
              info_add_slot(info, cur.depth, callee->ret_type) != 0) {
            rc = 1;
          }
        }
        break;
      }
      case LIR_CALL_INDIRECT: {
        if (in->a < m->n_types && m->types[in->a].kind == LIR_T_FN) {
          const LangIrType *ft = &m->types[in->a];
          estate_pop(&cur, (size_t)in->b + 1u);
          if (ft->fn_ret != LIR_T_VOID) {
            if (estate_push(&cur, ft->fn_ret) != 0 ||
                info_add_slot(info, cur.depth, ft->fn_ret) != 0) {
              rc = 1;
            }
          }
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        estate_pop(&cur, in->b);
        uint32_t rt = lang_ir_builtin_ret_type(in->a);
        if (rt != LIR_T_VOID) {
          if (estate_push(&cur, rt) != 0 ||
              info_add_slot(info, cur.depth, rt) != 0) {
            rc = 1;
          }
        }
        break;
      }
      default:
        break;
    }
    if (rc != 0) {
      estate_free(&cur);
      break;
    }
    int changed = 0;
    if (conditional && jump_label >= 0 && label_pos != NULL &&
        (uint32_t)jump_label < fn->n_labels &&
        label_pos[jump_label] != LANG_IR_NO_INDEX) {
      size_t target = label_pos[jump_label];
      if (estate_merge(states, target, &cur, &changed) != 0 ||
          (changed && enqueue_pos(&queue, &qlen, &qcap, target) != 0)) {
        rc = 1;
      }
    }
    if (fallthrough && pos + 1u < n && rc == 0) {
      changed = 0;
      if (estate_merge(states, pos + 1u, &cur, &changed) != 0 ||
          (changed && enqueue_pos(&queue, &qlen, &qcap, pos + 1u) != 0)) {
        rc = 1;
      }
    }
    if (!fallthrough && !conditional && jump_label >= 0 &&
        label_pos != NULL && (uint32_t)jump_label < fn->n_labels &&
        label_pos[jump_label] != LANG_IR_NO_INDEX && rc == 0) {
      size_t target = label_pos[jump_label];
      changed = 0;
      if (estate_merge(states, target, &cur, &changed) != 0 ||
          (changed && enqueue_pos(&queue, &qlen, &qcap, target) != 0)) {
        rc = 1;
      }
    }
    estate_free(&cur);
  }
  for (size_t i = 0; i < n; i++) {
    estate_free(&states[i]);
  }
  free(states);
  free(label_pos);
  free(queue);
  if (rc != 0) {
    info_free(info);
    (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                            "out of memory in LLVM emitter");
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Runtime helper preamble                                                */
/* ---------------------------------------------------------------------- */

static void emit_cstr_literal(FILE *out, const unsigned char *data,
                              size_t len) {
  fputs("c\"", out);
  for (size_t i = 0; i < len; i++) {
    unsigned char c = data[i];
    if (c >= 0x20u && c <= 0x7eu && c != '"' && c != '\\') {
      fputc((int)c, out);
    } else {
      fprintf(out, "\\%02X", (unsigned)c);
    }
  }
  fputs("\\00\"", out);
}

static void emit_named_global_cstr(FILE *out, const char *name,
                                   const unsigned char *data, size_t len) {
  fprintf(out,
          "@%s = private unnamed_addr constant [%zu x i8] ",
          name, len + 1u);
  emit_cstr_literal(out, data, len);
  fputs(", align 1\n", out);
}

static void emit_runtime(FILE *out) {
  /* The Lang runtime is the shared ABI v6 implementation in
   * src/runtime/librt_x64.S (declared in src/runtime/librt.h and
   * src/runtime/librt_llvm.ll).  Emit declarations only: defining any
   * lang_rt_* symbol here would duplicate the shared runtime's strong
   * definitions and contradict its ABI semantics when linking.
   *
   * LLVM-only helpers are private and live under the __lang_llvm_* prefix so
   * they can never collide with shared-runtime symbols. */
  fputs(
      "; Shared runtime ABI v6 (src/runtime/librt_x64.S): declarations only.\n"
      "declare void @lang_rt_trap(ptr, ptr) noreturn\n"
      "declare void @lang_rt_fatal(ptr) noreturn\n"
      "declare void @lang_rt_assert(i1 zeroext)\n"
      "declare void @lang_rt_bounds(i64, i64)\n"
      "declare ptr @lang_rt_alloc(i64)\n"
      "declare void @lang_rt_free(ptr)\n"
      "\n"
      "declare i32 @lang_rt_add_i32(i32, i32)\n"
      "declare i32 @lang_rt_sub_i32(i32, i32)\n"
      "declare i32 @lang_rt_mul_i32(i32, i32)\n"
      "declare i32 @lang_rt_neg_i32(i32)\n"
      "declare i64 @lang_rt_add_i64(i64, i64)\n"
      "declare i64 @lang_rt_sub_i64(i64, i64)\n"
      "declare i64 @lang_rt_mul_i64(i64, i64)\n"
      "declare i64 @lang_rt_neg_i64(i64)\n"
      "declare i32 @lang_rt_div_i32(i32, i32)\n"
      "declare i32 @lang_rt_mod_i32(i32, i32)\n"
      "declare i64 @lang_rt_div_i64(i64, i64)\n"
      "declare i64 @lang_rt_mod_i64(i64, i64)\n"
      "declare i32 @lang_rt_div_u32(i32, i32)\n"
      "declare i32 @lang_rt_mod_u32(i32, i32)\n"
      "declare i64 @lang_rt_div_u64(i64, i64)\n"
      "declare i64 @lang_rt_mod_u64(i64, i64)\n"
      "\n"
      "declare i64 @lang_rt_str_len(%lang.str)\n"
      "declare %lang.str @lang_rt_str_concat(%lang.str, %lang.str)\n"
      "declare i64 @lang_rt_str_eq(%lang.str, %lang.str)\n"
      "declare i64 @lang_rt_str_cmp(%lang.str, %lang.str)\n"
      "\n"
      "declare void @lang_rt_print_str(%lang.str)\n"
      "declare void @lang_rt_print_i32(i32)\n"
      "declare void @lang_rt_print_i64(i64)\n"
      "declare void @lang_rt_print_u32(i32)\n"
      "declare void @lang_rt_print_u64(i64)\n"
      "declare void @lang_rt_print_bool(i1 zeroext)\n"
      "declare void @lang_rt_print_nl()\n"
      "declare void @lang_rt_eprint_str(%lang.str)\n"
      "declare void @lang_rt_eprint_nl()\n"
      "declare void @lang_rt_frame_push(ptr)\n"
      "declare void @lang_rt_frame_pop()\n"
      "declare i64 @lang_rt_os_args_count()\n"
      "declare ptr @lang_rt_os_arg(i64)\n"
      "declare ptr @lang_rt_os_env(ptr)\n"
      "declare i64 @lang_rt_os_env_exists(ptr)\n"
      "declare void @lang_rt_os_exit(i32) noreturn\n"
      "declare ptr @lang_rt_os_cwd()\n"
      "declare i64 @lang_rt_os_chdir(ptr)\n"
      "declare i64 @lang_rt_os_file_exists(ptr)\n"
      "declare ptr @lang_rt_os_file_read(ptr)\n"
      "declare i64 @lang_rt_os_file_write(ptr, ptr)\n"
      "declare i64 @lang_rt_os_file_remove(ptr)\n"
      "declare i64 @lang_rt_os_file_append(ptr, ptr)\n"
      "declare i64 @lang_rt_os_file_size(ptr)\n"
      "declare i64 @lang_rt_os_file_copy(ptr, ptr)\n"
      "declare i64 @lang_rt_os_mkdir(ptr)\n"
      "declare i64 @lang_rt_os_rmdir(ptr)\n"
      "declare i64 @lang_rt_os_rename(ptr, ptr)\n"
      "declare i64 @lang_rt_os_dir_exists(ptr)\n"
      "declare i64 @lang_rt_os_spawn(ptr, ptr)\n"
      "declare i64 @lang_rt_os_wait(i32)\n"
      "declare i64 @lang_rt_os_wall_time_secs()\n"
      "declare i64 @lang_rt_os_wall_time_ns()\n"
      "declare i64 @lang_rt_os_fd_open(ptr, i32)\n"
      "declare ptr @lang_rt_os_fd_read(i32, i32)\n"
      "declare i64 @lang_rt_os_fd_write(i32, ptr)\n"
      "declare i64 @lang_rt_os_fd_seek_set(i32, i64)\n"
      "declare i64 @lang_rt_os_fd_seek_cur(i32, i64)\n"
      "declare i64 @lang_rt_os_fd_seek_end(i32, i64)\n"
      "declare i64 @lang_rt_os_fd_close(i32)\n"
      "declare ptr @lang_rt_os_fd_stat(i32)\n"
      "declare ptr @lang_rt_os_stat(ptr)\n"
      "declare ptr @lang_rt_os_lstat(ptr)\n"
      "declare i64 @lang_rt_os_fd_truncate(i32, i64)\n"
      "declare i64 @lang_rt_os_truncate(ptr, i64)\n"
      "declare i64 @lang_rt_os_chmod(ptr, i32)\n"
      "declare i64 @lang_rt_os_fchmod(i32, i32)\n"
      "declare i64 @lang_rt_os_symlink(ptr, ptr)\n"
      "declare ptr @lang_rt_os_readlink(ptr)\n"
      "declare i64 @lang_rt_os_pipe()\n"
      "declare ptr @lang_rt_os_list_dir(ptr)\n"
      "declare ptr @lang_rt_os_env_raw()\n"
      "declare i64 @lang_rt_os_spawn_ex(ptr, ptr)\n"
      "declare i64 @lang_rt_os_net_socket(i32)\n"
      "declare i64 @lang_rt_os_net_bind(i32, i64)\n"
      "declare i64 @lang_rt_os_net_listen(i32, i32)\n"
      "declare i64 @lang_rt_os_net_accept(i32, i32)\n"
      "declare i64 @lang_rt_os_net_connect(i32, i64)\n"
      "declare i64 @lang_rt_os_net_send(i32, ptr)\n"
      "declare ptr @lang_rt_os_net_recv(i32, ptr)\n"
      "declare i64 @lang_rt_os_net_sendto(i32, ptr)\n"
      "declare ptr @lang_rt_os_net_recvfrom(i32, ptr)\n"
      "declare i64 @lang_rt_os_net_close(i32)\n"
      "declare i64 @lang_rt_os_net_local_port(i32)\n"
      "declare i64 @lang_rt_os_net_socket6(i32)\n"
      "declare i64 @lang_rt_os_net_bind6(i32, ptr)\n"
      "declare i64 @lang_rt_os_net_connect6(i32, ptr)\n"
      "declare i64 @lang_rt_os_net_sendto6(i32, ptr)\n"
      "declare ptr @lang_rt_os_net_recvfrom6(i32, ptr)\n"
      "declare i64 @lang_rt_os_net_unix_socket(i32)\n"
      "declare i64 @lang_rt_os_net_unix_bind(i32, ptr)\n"
      "declare i64 @lang_rt_os_net_unix_connect(i32, ptr)\n"
      "\n",
      out);

  fputs(
      "; Null-pointer check helper: traps R0005 on null dereference.\n"
      "@.null_code = private unnamed_addr constant [6 x i8] "
      "c\"R0005\\00\"\n"
      "@.null_msg = private unnamed_addr constant [25 x i8] "
      "c\"null pointer dereference\\00\"\n"
      "define private void @__lang_llvm_null_check(i64 %p) {\n"
      "entry:\n"
      "  %isnull = icmp eq i64 %p, 0\n"
      "  br i1 %isnull, label %fail, label %ok\n"
      "fail:\n"
      "  call void @lang_rt_trap(ptr @.null_code, ptr @.null_msg)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret void\n"
      "}\n"
      "\n",
      out);
  {
    static const char k_dv_msg[] = "dangling view reference";
    static const char k_ro_msg[] = "mutation through read-only view";
    fprintf(out,
            "; View validation helpers: trap R0007 on dangling/mismatched view\n"
            "; and R0008 on writes through a read-only view.\n"
            "@.dangling_view_code = private unnamed_addr constant [6 x i8] "
            "c\"R0007\\00\"\n"
            "@.dangling_view_msg = private unnamed_addr constant [%zu x i8] "
            "c\"%s\\00\"\n"
            "@.readonly_view_code = private unnamed_addr constant [6 x i8] "
            "c\"R0008\\00\"\n"
            "@.readonly_view_msg = private unnamed_addr constant [%zu x i8] "
            "c\"%s\\00\"\n"
            "declare ptr @llvm.stacksave()\n",
            sizeof(k_dv_msg), k_dv_msg, sizeof(k_ro_msg), k_ro_msg);
    fputs(
            "define private void @__lang_llvm_view_check(i64 %h, i64 %nm, "
            "i64 %sp) {\n"
            "entry:\n"
            "  %h0 = icmp eq i64 %h, 0\n"
            "  br i1 %h0, label %dangle, label %hdr\n"
            "hdr:\n"
            "  %hp = inttoptr i64 %h to ptr\n"
            "  %target = load i64, ptr %hp, align 8\n"
            "  %t0 = icmp eq i64 %target, 0\n"
            "  br i1 %t0, label %dangle, label %flags_bb\n"
            "flags_bb:\n"
            "  %fp = getelementptr i64, ptr %hp, i64 2\n"
            "  %vflags = load i64, ptr %fp, align 8\n"
            "  %mut = and i64 %vflags, 1\n"
            "  %want = icmp ne i64 %nm, 0\n"
            "  %rombad = icmp eq i64 %mut, 0\n"
            "  %rob = and i1 %rombad, %want\n"
            "  br i1 %rob, label %ro, label %kind\n"
            "kind:\n"
            "  %k = lshr i64 %vflags, 1\n"
            "  %k2 = and i64 %k, 3\n"
            "  %isloc = icmp eq i64 %k2, 1\n"
            "  br i1 %isloc, label %local, label %kbox\n"
            "kbox:\n"
            "  %isbox = icmp eq i64 %k2, 2\n"
            "  br i1 %isbox, label %box, label %ok\n",
            out);
    fputs(
            "local:\n"
            "  %lop = getelementptr i64, ptr %hp, i64 3\n"
            "  %lowner = load i64, ptr %lop, align 8\n"
            "  %lo0 = icmp eq i64 %lowner, 0\n"
            "  br i1 %lo0, label %dangle, label %local2\n"
            "local2:\n"
            "  %ltokp = inttoptr i64 %lowner to ptr\n"
            "  %ltoken = load i64, ptr %ltokp, align 8\n"
            "  %ltok0 = icmp eq i64 %ltoken, 0\n"
            "  br i1 %ltok0, label %dangle, label %local3\n"
            "local3:\n"
            "  %lt = icmp ult i64 %lowner, %sp\n"
            "  br i1 %lt, label %dangle, label %ok\n"
            "box:\n"
            "  %op = getelementptr i64, ptr %hp, i64 3\n"
            "  %owner = load i64, ptr %op, align 8\n"
            "  %o0 = icmp eq i64 %owner, 0\n"
            "  br i1 %o0, label %dangle, label %box2\n"
            "box2:\n"
            "  %ownerp = inttoptr i64 %owner to ptr\n"
            "  %magic = load i64, ptr %ownerp, align 8\n"
            "  %mok = icmp eq i64 %magic, 5498704127461382193\n"
            "  br i1 %mok, label %ok, label %dangle\n"
            "dangle:\n"
            "  call void @lang_rt_trap(ptr @.dangling_view_code, ptr "
            "@.dangling_view_msg)\n"
            "  unreachable\n"
            "ro:\n"
            "  call void @lang_rt_trap(ptr @.readonly_view_code, ptr "
            "@.readonly_view_msg)\n"
            "  unreachable\n"
            "ok:\n"
            "  ret void\n"
            "}\n",
            out);
    fputs(
            "define private i64 @__lang_llvm_view_new(i64 %target, i64 %owner, "
            "i64 %len, i64 %mut, i64 %kind) {\n"
            "entry:\n"
            "  %raw = call ptr @lang_rt_alloc(i64 32)\n"
            "  store i64 %target, ptr %raw, align 8\n"
            "  %lp = getelementptr i64, ptr %raw, i64 1\n"
            "  store i64 %len, ptr %lp, align 8\n"
            "  %isinh = icmp eq i64 %kind, 3\n"
            "  br i1 %isinh, label %inh, label %plain\n"
            "inh:\n"
            "  %o0 = icmp eq i64 %owner, 0\n"
            "  br i1 %o0, label %dangle, label %inh2\n"
            "inh2:\n"
            "  %op = inttoptr i64 %owner to ptr\n"
            "  %ofp = getelementptr i64, ptr %op, i64 2\n"
            "  %oflags = load i64, ptr %ofp, align 8\n"
            "  %masked = and i64 %oflags, -2\n"
            "  %mutb = icmp ne i64 %mut, 0\n"
            "  %with = or i64 %masked, 1\n"
            "  %newflags = select i1 %mutb, i64 %with, i64 %masked\n"
            "  %oo = getelementptr i64, ptr %op, i64 3\n"
            "  %oow = load i64, ptr %oo, align 8\n"
            "  br label %store\n",
            out);
    fputs(
            "plain:\n"
            "  %ks = shl i64 %kind, 1\n"
            "  %modd = icmp ne i64 %mut, 0\n"
            "  %mval = zext i1 %modd to i64\n"
            "  %pflags = or i64 %ks, %mval\n"
            "  %isbox = icmp eq i64 %kind, 2\n"
            "  %bo0 = icmp eq i64 %owner, 0\n"
            "  %badbox = and i1 %isbox, %bo0\n"
            "  br i1 %badbox, label %dangle, label %plain2\n"
            "plain2:\n"
            "  %base = add i64 %owner, -16\n"
            "  %isbox2 = icmp eq i64 %kind, 2\n"
            "  %islocal = icmp eq i64 %kind, 1\n"
            "  %tl = select i1 %islocal, i64 %owner, i64 0\n"
            "  %bo = select i1 %isbox2, i64 %base, i64 0\n"
            "  %boxowner = or i64 %bo, %tl\n"
            "  br label %store\n"
            "store:\n"
            "  %nf = phi i64 [ %newflags, %inh2 ], [ %pflags, %plain2 ]\n"
            "  %nowner = phi i64 [ %oow, %inh2 ], [ %boxowner, %plain2 ]\n"
            "  %p2 = getelementptr i64, ptr %raw, i64 2\n"
            "  store i64 %nf, ptr %p2, align 8\n"
            "  %p3 = getelementptr i64, ptr %raw, i64 3\n"
            "  store i64 %nowner, ptr %p3, align 8\n"
            "  %h = ptrtoint ptr %raw to i64\n"
            "  ret i64 %h\n"
            "dangle:\n"
            "  call void @lang_rt_trap(ptr @.dangling_view_code, ptr "
            "@.dangling_view_msg)\n"
            "  unreachable\n"
            "}\n",
            out);
    fputs(
            "define private void @__lang_llvm_box_free(i64 %h) {\n"
            "entry:\n"
            "  %z = icmp eq i64 %h, 0\n"
            "  br i1 %z, label %fail, label %ok\n"
            "ok:\n"
            "  %p = inttoptr i64 %h to ptr\n"
            "  %base = getelementptr i8, ptr %p, i64 -16\n"
            "  store i64 0, ptr %base, align 8\n"
            "  call void @lang_rt_free(ptr %base)\n"
            "  ret void\n"
            "fail:\n"
            "  call void @lang_rt_trap(ptr @.dangling_view_code, ptr "
            "@.dangling_view_msg)\n"
            "  unreachable\n"
            "}\n\n",
            out);
  }
  /* Private LLVM-only contract helper (string comparison calls the shared
   * runtime lang_rt_str_eq/cmp ABI). */
  fputs(
      "; Contract check helper (internal): traps R0004 on false.\n"
      "@.contract_code = private unnamed_addr constant [6 x i8] "
      "c\"R0004\\00\"\n"
      "@.contract_msg = private unnamed_addr constant [19 x i8] "
      "c\"contract violation\\00\"\n"
      "define private void @__lang_llvm_contract_check(i1 zeroext %v) {\n"
      "entry:\n"
      "  br i1 %v, label %ok, label %fail\n"
      "fail:\n"
      "  call void @lang_rt_trap(ptr @.contract_code, ptr @.contract_msg)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret void\n"
      "}\n"
      "\n",
      out);
  fputs(
      "; Checked cast helpers (private): trap R0002 on out-of-range casts.\n"
      "@.cast_code = private unnamed_addr constant [6 x i8] c\"R0002\\00\"\n"
      "@.cast_msg = private unnamed_addr constant [18 x i8] "
      "c\"cast out of range\\00\"\n"
      "define private void @__lang_llvm_cast_check_signed(i64 %v, i64 %lo, "
      "i64 %hi) {\n"
      "entry:\n"
      "  %lt = icmp slt i64 %v, %lo\n"
      "  br i1 %lt, label %fail, label %chkhi\n"
      "chkhi:\n"
      "  %gt = icmp sgt i64 %v, %hi\n"
      "  br i1 %gt, label %fail, label %ok\n"
      "fail:\n"
      "  call void @lang_rt_trap(ptr @.cast_code, ptr @.cast_msg)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret void\n"
      "}\n"
      "define private void @__lang_llvm_cast_check_unsigned(i64 %v, i64 %hi) {\n"
      "entry:\n"
      "  %gt = icmp ugt i64 %v, %hi\n"
      "  br i1 %gt, label %fail, label %ok\n"
      "fail:\n"
      "  call void @lang_rt_trap(ptr @.cast_code, ptr @.cast_msg)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret void\n"
      "}\n"
      "define private i64 @__lang_llvm_f64_to_i64(double %v) {\n"
      "entry:\n"
      "  %nan = fcmp uno double %v, %v\n"
      "  br i1 %nan, label %fail, label %range\n"
      "range:\n"
      "  %lo = fcmp oge double %v, 0xC3E0000000000000\n"
      "  br i1 %lo, label %hichk, label %fail\n"
      "hichk:\n"
      "  %hi = fcmp olt double %v, 0x43F0000000000000\n"
      "  br i1 %hi, label %conv, label %fail\n"
      "conv:\n"
      "  %big = fcmp oge double %v, 0x43E0000000000000\n"
      "  br i1 %big, label %bigpath, label %normal\n"
      "bigpath:\n"
      "  ret i64 -9223372036854775808\n"
      "normal:\n"
      "  %r = fptosi double %v to i64\n"
      "  ret i64 %r\n"
      "fail:\n"
      "  call void @lang_rt_trap(ptr @.cast_code, ptr @.cast_msg)\n"
      "  unreachable\n"
      "}\n"
      "define private i64 @__lang_llvm_f64_to_u64(double %v) {\n"
      "entry:\n"
      "  %nan = fcmp uno double %v, %v\n"
      "  br i1 %nan, label %fail, label %range\n"
      "range:\n"
      "  %lo = fcmp oge double %v, 0xC3E0000000000000\n"
      "  br i1 %lo, label %hichk, label %fail\n"
      "hichk:\n"
      "  %hi = fcmp olt double %v, 0x43F0000000000000\n"
      "  br i1 %hi, label %conv, label %fail\n"
      "conv:\n"
      "  %le0 = fcmp ole double %v, 0.0\n"
      "  br i1 %le0, label %zero, label %pos\n"
      "zero:\n"
      "  ret i64 0\n"
      "pos:\n"
      "  %big = fcmp oge double %v, 0x43E0000000000000\n"
      "  br i1 %big, label %bigpath, label %normal\n"
      "normal:\n"
      "  %r = fptoui double %v to i64\n"
      "  ret i64 %r\n"
      "bigpath:\n"
      "  %sub = fsub double %v, 0x43E0000000000000\n"
      "  %rb = fptosi double %sub to i64\n"
      "  %u = add i64 %rb, -9223372036854775808\n"
      "  ret i64 %u\n"
      "fail:\n"
      "  call void @lang_rt_trap(ptr @.cast_code, ptr @.cast_msg)\n"
      "  unreachable\n"
      "}\n"
      "\n",
      out);
}

/* ---------------------------------------------------------------------- */
/* Module sections                                                        */
/* ---------------------------------------------------------------------- */

static void emit_type_defs(const LangIrModule *m, FILE *out) {
  fputs("%lang.str = type { ptr, i64 }\n", out);
  for (size_t i = LANG_IR_PRIM_COUNT; i < m->n_types; i++) {
    const LangIrType *t = &m->types[i];
    if (t->kind == LIR_T_ARRAY) {
      char eb[128];
      array_elem_type_text(m, t, eb, sizeof(eb));
      long long len = (long long)t->len;
      if (len < 0) {
        len = 0;
      }
      fprintf(out, "%%lang.t%zu = type { [%lld x %s] }\n", i, len, eb);
    } else if (t->kind == LIR_T_STRUCT) {
      fprintf(out, "%%lang.t%zu = type { ", i);
      if (t->n_fields == 0) {
        fputs("i8", out);
      }
      for (uint32_t f = 0; f < t->n_fields; f++) {
        char fb[128];
        struct_field_type_text(m, &t->fields[f], fb, sizeof(fb));
        if (f > 0) {
          fputs(", ", out);
        }
        fputs(fb, out);
      }
      fputs(" }\n", out);
    } else if (t->kind == LIR_T_ENUM && t->enum_packing != 0u) {
      fprintf(out, "%%lang.t%zu = type i64\n", i);
      continue;
    } else if (t->kind == LIR_T_ENUM) {
      fprintf(out, "%%lang.t%zu = type { i32", i);
      if (t->n_variants == 0) {
        fputs(", i8", out);
      }
      for (uint32_t v = 0; v < t->n_variants; v++) {
        const LangIrVariant *var = &t->variants[v];
        if (var->n_payload == 0) {
          fputs(", { i8 }", out);
          continue;
        }
        fputs(", { ", out);
        for (uint32_t p = 0; p < var->n_payload; p++) {
          char pb[128];
          type_text(m, var->payload_types[p], pb, sizeof(pb));
          if (p > 0) {
            fputs(", ", out);
          }
          fputs(pb, out);
        }
        fputs(" }", out);
      }
      fputs(" }\n", out);
    }
  }
  if (m->n_types > LANG_IR_PRIM_COUNT) {
    fputc('\n', out);
  }
}

static void emit_string_data(const LangIrModule *m, FILE *out) {
  for (size_t i = 0; i < m->n_strings; i++) {
    const LangIrString *s = &m->strings[i];
    char name[64];
    snprintf(name, sizeof(name), "lang.str.%zu", i);
    const unsigned char *data = s->data;
    size_t len = s->len;
    if (data == NULL) {
      static const unsigned char empty = 0;
      data = &empty;
      len = 0;
    }
    emit_named_global_cstr(out, name, data, len);
  }
  if (m->n_strings > 0) {
    fputc('\n', out);
  }
}

static void emit_globals(const LangIrModule *m, FILE *out) {
  for (size_t i = 0; i < m->n_globals; i++) {
    char tb[128];
    char gname[160];
    type_text(m, m->globals[i].type, tb, sizeof(tb));
    global_symbol_name(&m->globals[i], i, gname, sizeof(gname));
    fprintf(out, "@%s = internal global %s zeroinitializer\n", gname, tb);
  }
  if (m->n_globals > 0) {
    fputc('\n', out);
  }
}

/* C ABI lowering for extern "C" aggregates (arrays, structs, and str) on
 * SysV AMD64 and AAPCS64, backed by src/backend/ext_abi.h. */
typedef enum LlvmExtKind {
  LLVM_EXT_DIRECT = 0,
  LLVM_EXT_SRET = 1,
  LLVM_EXT_BYVAL = 2,
  LLVM_EXT_INDIRECT = 3,
  LLVM_EXT_EB1 = 4,
  LLVM_EXT_EB2 = 5,
  LLVM_EXT_ARM_I1 = 6,
  LLVM_EXT_ARM_I2 = 7,
  LLVM_EXT_ARM_HFA = 8
} LlvmExtKind;

static void llvm_ext_eb_type(const ExtAbiInfo *info, uint8_t e, char *buf,
                             size_t cap);
static LlvmExtKind llvm_ext_ret_plan(const LangIrModule *m, uint32_t t,
                                     ExtAbiInfo *info);
static LlvmExtKind llvm_ext_param_plan(const LangIrModule *m, uint32_t t,
                                       size_t *gi, size_t *xi,
                                       ExtAbiInfo *info);
static void llvm_ext_ret_type_str(const LangIrModule *m, uint32_t t,
                                  LlvmExtKind rk, const ExtAbiInfo *info,
                                  char *buf, size_t cap);

static void emit_extern_decls(const LangIrModule *m, FILE *out) {
  int any = 0;
  for (size_t i = 0; i < m->n_funcs; i++) {
    const LangIrFunction *fn = &m->funcs[i];
    if (!fn->is_extern) {
      continue;
    }
    char rb[128];
    char sym[160];
    ExtAbiInfo rinfo;
    LlvmExtKind rk = llvm_ext_ret_plan(m, fn->ret_type, &rinfo);
    llvm_ext_ret_type_str(m, fn->ret_type, rk, &rinfo, rb, sizeof(rb));
    lang_ext_abi_info_free(&rinfo);
    fn_symbol_name(fn, i, sym, sizeof(sym));
    fprintf(out, "declare %s @%s(", rb, sym);
    int first = 1;
    size_t gi = 0u, xi = 0u;
    if (rk == LLVM_EXT_SRET) {
      char rty[128];
      type_text(m, fn->ret_type, rty, sizeof(rty));
      fprintf(out, "ptr sret(%s) align %u", rty,
              (unsigned)(rinfo.align > 0u ? rinfo.align : 1u));
      first = 0;
      gi = 1u;
    }
    for (size_t p = 0; p < fn->n_params; p++) {
      uint32_t pt = fn->param_types[p];
      ExtAbiInfo pinfo;
      LlvmExtKind pk = llvm_ext_param_plan(m, pt, &gi, &xi, &pinfo);
      if (!first) {
        fputs(", ", out);
      }
      first = 0;
      char pty[128], t0[32], t1[32];
      switch (pk) {
        case LLVM_EXT_BYVAL:
          type_text(m, pt, pty, sizeof(pty));
          fprintf(out, "ptr byval(%s) align 8", pty);
          break;
        case LLVM_EXT_INDIRECT:
          fputs("ptr", out);
          break;
        case LLVM_EXT_EB1:
          llvm_ext_eb_type(&pinfo, 0u, t0, sizeof(t0));
          fputs(t0, out);
          break;
        case LLVM_EXT_EB2:
          llvm_ext_eb_type(&pinfo, 0u, t0, sizeof(t0));
          llvm_ext_eb_type(&pinfo, 1u, t1, sizeof(t1));
          fprintf(out, "%s, %s", t0, t1);
          break;
        case LLVM_EXT_ARM_I1:
          fprintf(out, "i%u", (unsigned)(pinfo.size * 8u));
          break;
        case LLVM_EXT_ARM_I2:
          fputs("[2 x i64]", out);
          break;
        case LLVM_EXT_ARM_HFA:
          fprintf(out, "[%u x double]", (unsigned)pinfo.hfa_count);
          break;
        default:
          type_text(m, pt, pty, sizeof(pty));
          fputs(pty, out);
          break;
      }
      lang_ext_abi_info_free(&pinfo);
    }
    fputs(")\n", out);
    any = 1;
  }
  if (any) {
    fputc('\n', out);
  }
}

/* ---------------------------------------------------------------------- */
/* Function emission                                                      */
/* ---------------------------------------------------------------------- */

static int op_pops(const LangIrModule *m, const LangIrInstr *in) {
  switch (in->op) {
    case LIR_STORE_LOCAL:
    case LIR_STORE_GLOBAL:
    case LIR_NEG:
    case LIR_NOT:
    case LIR_BITNOT:
    case LIR_POP:
    case LIR_STR_LEN:
    case LIR_CAST:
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
    case LIR_BOX_NEW:
    case LIR_BOX_GET:
    case LIR_BOX_FREE:
    case LIR_LFIELD_ADDR:
    case LIR_PTR_LOAD:
    case LIR_VIEW_GET:
    case LIR_VIEW_TARGET:
      return 1;
    case LIR_VIEW_NEW:
      return 2;
    case LIR_BOX_SET:
    case LIR_LARRAY_ADDR:
    case LIR_PTR_STORE:
    case LIR_VIEW_SET:
    case LIR_VIEW_INDEX_ADDR:
    case LIR_VIEW_INDEX_GET:
      return 2;
    case LIR_VIEW_INDEX_SET:
      return 3;
    case LIR_ENUM_NEW:
      return (int)in->b;
    case LIR_CALL:
      return (int)m->funcs[in->a].n_params;
    case LIR_CALL_INDIRECT:
      return (int)in->b + 1;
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
    case LIR_FN_ADDR:
    case LIR_LOAD_LOCAL:
    case LIR_LOAD_GLOBAL:
    case LIR_ARRAY_NEW:
    case LIR_ARRAY_GET:
    case LIR_ARRAY_SET:
    case LIR_STRUCT_NEW:
    case LIR_STRUCT_GET:
    case LIR_STRUCT_SET:
    case LIR_BOX_NEW:
    case LIR_BOX_GET:
    case LIR_BOX_SET:
    case LIR_LADDR_LOCAL:
    case LIR_LADDR_GLOBAL:
    case LIR_LFIELD_ADDR:
    case LIR_LARRAY_ADDR:
    case LIR_PTR_LOAD:
    case LIR_PTR_STORE:
    case LIR_VIEW_NEW:
    case LIR_VIEW_GET:
    case LIR_VIEW_SET:
    case LIR_VIEW_TARGET:
    case LIR_VIEW_INDEX_ADDR:
    case LIR_VIEW_INDEX_GET:
    case LIR_VIEW_INDEX_SET:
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
    case LIR_CALL_INDIRECT:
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
    case LIR_BOX_NEW:
    case LIR_BOX_SET:
    case LIR_LADDR_LOCAL:
    case LIR_LADDR_GLOBAL:
    case LIR_LFIELD_ADDR:
    case LIR_LARRAY_ADDR:
    case LIR_VIEW_NEW:
    case LIR_VIEW_TARGET:
    case LIR_VIEW_INDEX_ADDR:
      return LIR_T_I64;
    case LIR_CALL_BUILTIN:
      return lang_ir_builtin_ret_type(in->a);
    default:
      return in->type;
  }
}

typedef struct EmitFn {
  const LangIrModule *m;
  const LangIrFunction *fn;
  size_t fi;
  FILE *out;
  LangIrIssueList *issues;
  int next_tmp;
  int failed;
} EmitFn;

/* LLVM `musttail` requires the caller and callee to have identical lowered
 * signatures (parameter types/count and return type) with no variadic or
 * hidden aggregate return/argument convention. */
static int llvm_musttail_signature_ok(const LangIrModule *m,
                                      const LangIrFunction *fn,
                                      const LangIrFunction *callee) {
  if (m == NULL || fn == NULL || callee == NULL || callee->is_extern) {
    return 0;
  }
  if (fn->ret_type != callee->ret_type ||
      fn->n_params != callee->n_params) {
    return 0;
  }
  for (size_t k = 0u; k < callee->n_params; k++) {
    if (fn->param_types[k] != callee->param_types[k]) {
      return 0;
    }
  }
  return 1;
}

static void new_temp(EmitFn *E, char *buf, size_t cap) {
  snprintf(buf, cap, "%%t%d", E->next_tmp);
  E->next_tmp++;
}

static void emit_load_slot(EmitFn *E, size_t depth, uint32_t type,
                           char *valbuf, size_t cap) {
  char ty[128];
  char slot[64];
  type_text(E->m, type, ty, sizeof(ty));
  slot_ref(slot, sizeof(slot), depth, type);
  new_temp(E, valbuf, cap);
  fprintf(E->out, "  %s = load %s, ptr %s\n", valbuf, ty, slot);
}

static void emit_store_slot(EmitFn *E, size_t depth, uint32_t type,
                            const char *val) {
  char ty[128];
  char slot[64];
  type_text(E->m, type, ty, sizeof(ty));
  slot_ref(slot, sizeof(slot), depth, type);
  fprintf(E->out, "  store %s %s, ptr %s\n", ty, val, slot);
}

static void llvm_coerce_to_storage(EmitFn *E, uint32_t canonical,
                                   uint8_t width, const char *in, char *out,
                                   size_t cap) {
  if (width == 0u) {
    snprintf(out, cap, "%s", in);
    return;
  }
  char cty[128];
  type_text(E->m, canonical, cty, sizeof(cty));
  new_temp(E, out, cap);
  fprintf(E->out, "  %s = trunc %s %s to i%u\n", out, cty, in,
          (unsigned)width * 8u);
}

static void llvm_coerce_from_storage(EmitFn *E, uint32_t canonical,
                                     uint8_t width, const char *in,
                                     char *out, size_t cap) {
  if (width == 0u) {
    snprintf(out, cap, "%s", in);
    return;
  }
  char cty[128];
  type_text(E->m, canonical, cty, sizeof(cty));
  const LangIrType *ct = &E->m->types[canonical];
  const char *op = ct->kind == LIR_T_I32 ? "sext" : "zext";
  new_temp(E, out, cap);
  fprintf(E->out, "  %s = %s i%u %s to %s\n", out, op,
          (unsigned)width * 8u, in, cty);
}

static int g_llvm_target_aarch64;

static void llvm_ext_eb_type(const ExtAbiInfo *info, uint8_t e, char *buf,
                             size_t cap) {
  if (info->eb[e] == (uint8_t)EXT_EB_SSE) {
    snprintf(buf, cap, "double");
    return;
  }
  uint64_t rem = info->size > 8u * (uint64_t)e ? info->size - 8u * (uint64_t)e
                                               : 1u;
  uint64_t bytes = rem >= 8u ? 8u : rem;
  snprintf(buf, cap, "i%u", (unsigned)(bytes * 8u));
}

static LlvmExtKind llvm_ext_ret_plan(const LangIrModule *m, uint32_t t,
                                     ExtAbiInfo *info) {
  if (!lang_ext_abi_classify(m, t, info)) {
    return LLVM_EXT_DIRECT;
  }
  if (!g_llvm_target_aarch64) {
    if (info->x64_kind == EXT_X64_MEM) {
      return LLVM_EXT_SRET;
    }
    return info->eb_count == 1u ? LLVM_EXT_EB1 : LLVM_EXT_EB2;
  }
  if (info->arm_kind == EXT_ARM_INDIRECT) {
    return LLVM_EXT_SRET;
  }
  if (info->arm_kind == EXT_ARM_HFA) {
    return LLVM_EXT_ARM_HFA;
  }
  return info->arm_gprs == 1u ? LLVM_EXT_ARM_I1 : LLVM_EXT_ARM_I2;
}

static LlvmExtKind llvm_ext_param_plan(const LangIrModule *m, uint32_t t,
                                       size_t *gi, size_t *xi,
                                       ExtAbiInfo *info) {
  if (!lang_ext_abi_classify(m, t, info)) {
    if (!g_llvm_target_aarch64) {
      if (t == LIR_T_F64) {
        if (*xi < 8u) (*xi)++;
      } else {
        if (*gi < 6u) (*gi)++;
      }
    }
    return LLVM_EXT_DIRECT;
  }
  if (!g_llvm_target_aarch64) {
    if (info->x64_kind == EXT_X64_MEM) {
      return LLVM_EXT_BYVAL;
    }
    size_t need_gpr = 0u, need_xmm = 0u;
    for (uint8_t e = 0u; e < info->eb_count; e++) {
      if (info->eb[e] == (uint8_t)EXT_EB_SSE) {
        need_xmm++;
      } else {
        need_gpr++;
      }
    }
    if (*gi + need_gpr <= 6u && *xi + need_xmm <= 8u) {
      *gi += need_gpr;
      *xi += need_xmm;
      return info->eb_count == 1u ? LLVM_EXT_EB1 : LLVM_EXT_EB2;
    }
    return LLVM_EXT_BYVAL;
  }
  if (info->arm_kind == EXT_ARM_INDIRECT) {
    return LLVM_EXT_INDIRECT;
  }
  if (info->arm_kind == EXT_ARM_HFA) {
    return LLVM_EXT_ARM_HFA;
  }
  return info->arm_gprs == 1u ? LLVM_EXT_ARM_I1 : LLVM_EXT_ARM_I2;
}

static void llvm_ext_ret_type_str(const LangIrModule *m, uint32_t t,
                                  LlvmExtKind rk, const ExtAbiInfo *info,
                                  char *buf, size_t cap) {
  char t0[32], t1[32];
  switch (rk) {
    case LLVM_EXT_SRET:
      snprintf(buf, cap, "void");
      break;
    case LLVM_EXT_EB1:
      llvm_ext_eb_type(info, 0u, buf, cap);
      break;
    case LLVM_EXT_EB2:
      llvm_ext_eb_type(info, 0u, t0, sizeof(t0));
      llvm_ext_eb_type(info, 1u, t1, sizeof(t1));
      snprintf(buf, cap, "{ %s, %s }", t0, t1);
      break;
    case LLVM_EXT_ARM_I1:
      snprintf(buf, cap, "i%u", (unsigned)(info->size * 8u));
      break;
    case LLVM_EXT_ARM_I2:
      snprintf(buf, cap, "[2 x i64]");
      break;
    case LLVM_EXT_ARM_HFA:
      snprintf(buf, cap, "[%u x double]", (unsigned)info->hfa_count);
      break;
    default:
      type_text(m, t, buf, cap);
      break;
  }
}

static void llvm_ext_emit_arg(const LangIrModule *m, EmitFn *E, uint32_t t,
                              LlvmExtKind pk, const ExtAbiInfo *info,
                              const char *val, char *out, size_t outcap) {
  char aggty[128];
  type_text(m, t, aggty, sizeof(aggty));
  if (pk == LLVM_EXT_DIRECT) {
    snprintf(out, outcap, "%s %s", aggty, val);
    return;
  }
  if (pk == LLVM_EXT_BYVAL || pk == LLVM_EXT_INDIRECT) {
    char p[32];
    new_temp(E, p, sizeof(p));
    fprintf(E->out, "  %s = alloca %s, align 8\n", p, aggty);
    fprintf(E->out, "  store %s %s, ptr %s, align 8\n", aggty, val, p);
    if (pk == LLVM_EXT_BYVAL) {
      snprintf(out, outcap, "ptr byval(%s) align 8 %s", aggty, p);
    } else {
      snprintf(out, outcap, "ptr %s", p);
    }
    return;
  }
  if (pk == LLVM_EXT_ARM_HFA) {
    char p[32], r[32];
    new_temp(E, p, sizeof(p));
    new_temp(E, r, sizeof(r));
    fprintf(E->out, "  %s = alloca [%u x double], align 8\n", p,
            (unsigned)info->hfa_count);
    fprintf(E->out, "  store %s %s, ptr %s, align 8\n", aggty, val, p);
    fprintf(E->out, "  %s = load [%u x double], ptr %s, align 8\n", r,
            (unsigned)info->hfa_count, p);
    snprintf(out, outcap, "[%u x double] %s", (unsigned)info->hfa_count, r);
    return;
  }
  char p[32];
  new_temp(E, p, sizeof(p));
  fprintf(E->out, "  %s = alloca [2 x i64], align 8\n", p);
  fprintf(E->out, "  store [2 x i64] zeroinitializer, ptr %s, align 8\n", p);
  fprintf(E->out, "  store %s %s, ptr %s, align 1\n", aggty, val, p);
  if (pk == LLVM_EXT_EB1 || pk == LLVM_EXT_ARM_I1) {
    char t0[32], r[32];
    if (pk == LLVM_EXT_EB1) {
      llvm_ext_eb_type(info, 0u, t0, sizeof(t0));
    } else {
      snprintf(t0, sizeof(t0), "i%u", (unsigned)(info->size * 8u));
    }
    new_temp(E, r, sizeof(r));
    fprintf(E->out, "  %s = load %s, ptr %s, align 1\n", r, t0, p);
    snprintf(out, outcap, "%s %s", t0, r);
    return;
  }
  if (pk == LLVM_EXT_EB2) {
    char t0[32], t1[32], g1[32], r0[32], r1[32];
    llvm_ext_eb_type(info, 0u, t0, sizeof(t0));
    llvm_ext_eb_type(info, 1u, t1, sizeof(t1));
    new_temp(E, r0, sizeof(r0));
    fprintf(E->out, "  %s = load %s, ptr %s, align 1\n", r0, t0, p);
    new_temp(E, g1, sizeof(g1));
    fprintf(E->out, "  %s = getelementptr i8, ptr %s, i64 8\n", g1, p);
    new_temp(E, r1, sizeof(r1));
    fprintf(E->out, "  %s = load %s, ptr %s, align 1\n", r1, t1, g1);
    snprintf(out, outcap, "%s %s, %s %s", t0, r0, t1, r1);
    return;
  }
  /* LLVM_EXT_ARM_I2 */
  char r[32];
  new_temp(E, r, sizeof(r));
  fprintf(E->out, "  %s = load [2 x i64], ptr %s, align 8\n", r, p);
  snprintf(out, outcap, "[2 x i64] %s", r);
}

static void llvm_ext_emit_ret_convert(const LangIrModule *m, EmitFn *E,
                                      uint32_t t, LlvmExtKind rk,
                                      const ExtAbiInfo *info, const char *rval,
                                      char *out, size_t outcap) {
  char aggty[128];
  type_text(m, t, aggty, sizeof(aggty));
  if (rk == LLVM_EXT_ARM_HFA) {
    char p[32];
    new_temp(E, p, sizeof(p));
    fprintf(E->out, "  %s = alloca [%u x double], align 8\n", p,
            (unsigned)info->hfa_count);
    fprintf(E->out, "  store [%u x double] %s, ptr %s, align 8\n",
            (unsigned)info->hfa_count, rval, p);
    new_temp(E, out, outcap);
    fprintf(E->out, "  %s = load %s, ptr %s, align 8\n", out, aggty, p);
    return;
  }
  char p[32];
  new_temp(E, p, sizeof(p));
  fprintf(E->out, "  %s = alloca [2 x i64], align 8\n", p);
  fprintf(E->out, "  store [2 x i64] zeroinitializer, ptr %s, align 8\n", p);
  if (rk == LLVM_EXT_EB1 || rk == LLVM_EXT_ARM_I1) {
    char t0[32];
    if (rk == LLVM_EXT_EB1) {
      llvm_ext_eb_type(info, 0u, t0, sizeof(t0));
    } else {
      snprintf(t0, sizeof(t0), "i%u", (unsigned)(info->size * 8u));
    }
    fprintf(E->out, "  store %s %s, ptr %s, align 1\n", t0, rval, p);
  } else if (rk == LLVM_EXT_EB2) {
    char t0[32], t1[32], e0[32], e1[32], g1[32];
    llvm_ext_eb_type(info, 0u, t0, sizeof(t0));
    llvm_ext_eb_type(info, 1u, t1, sizeof(t1));
    new_temp(E, e0, sizeof(e0));
    fprintf(E->out, "  %s = extractvalue { %s, %s } %s, 0\n", e0, t0, t1,
            rval);
    fprintf(E->out, "  store %s %s, ptr %s, align 1\n", t0, e0, p);
    new_temp(E, e1, sizeof(e1));
    fprintf(E->out, "  %s = extractvalue { %s, %s } %s, 1\n", e1, t0, t1,
            rval);
    new_temp(E, g1, sizeof(g1));
    fprintf(E->out, "  %s = getelementptr i8, ptr %s, i64 8\n", g1, p);
    fprintf(E->out, "  store %s %s, ptr %s, align 1\n", t1, e1, g1);
  } else if (rk == LLVM_EXT_ARM_I2) {
    fprintf(E->out, "  store [2 x i64] %s, ptr %s, align 8\n", rval, p);
  }
  new_temp(E, out, outcap);
  fprintf(E->out, "  %s = load %s, ptr %s, align 1\n", out, aggty, p);
}


static void emit_index_i64(EmitFn *E, size_t depth, uint32_t type,
                           char *out, size_t cap) {
  char x[32];
  emit_load_slot(E, depth, type, x, sizeof(x));
  LangIrTypeKind k = LIR_T_VOID;
  if (type < E->m->n_types) {
    k = E->m->types[type].kind;
  }
  if (k == LIR_T_I32) {
    new_temp(E, out, cap);
    fprintf(E->out, "  %s = sext i32 %s to i64\n", out, x);
  } else if (k == LIR_T_U32) {
    new_temp(E, out, cap);
    fprintf(E->out, "  %s = zext i32 %s to i64\n", out, x);
  } else {
    snprintf(out, cap, "%s", x);
  }
}

static int target_kind_is_signed(LangTypeKind k, uint32_t dst_type) {
  switch (k) {
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_USIZE:
      return 0;
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
      return 1;
    default:
      return dst_type == LIR_T_I32 || dst_type == LIR_T_I64;
  }
}

/* Helper that stores into an explicit slot name (used by CAST). */
static void emit_cast_at(EmitFn *E, size_t d, size_t rdepth,
                         uint32_t src_type, const LangIrInstr *in,
                         const char *resslot) {
  const LangIrModule *m = E->m;
  uint32_t dst_type = in->type;
  LangTypeKind dst_kind = lang_ir_cast_kind(m, dst_type, in->a);
  LangTypeKind src_kind = lang_ir_cast_kind(m, src_type, in->b);
  int unchecked = (in->b & LANG_IR_CAST_UNCHECKED) != 0u;
  char x[32];
  emit_load_slot(E, d, src_type, x, sizeof(x));
  LangIrTypeKind sk = LIR_T_VOID;
  if (src_type < m->n_types) {
    sk = m->types[src_type].kind;
  }
  int src_i64 = (sk == LIR_T_I64 || sk == LIR_T_U64);
  int src_signed = (sk == LIR_T_I32 || sk == LIR_T_I64);
  const char *src_ty = src_i64 ? "i64" : "i32";

  /* Aggregate values (strings, arrays, structs, enums) are by-value LLVM
   * types while the runtime channel/task ABI moves them through an i64
   * pointer slot.  Materialize the aggregate in heap memory on the way out
   * (so its lifetime outlives the sender's stack) and load it back through
   * the pointer on the way in. */
  {
    LangIrTypeKind dk = LIR_T_VOID;
    if (dst_type < m->n_types) {
      dk = m->types[dst_type].kind;
    }
    int src_agg = sk == LIR_T_STR || sk == LIR_T_ARRAY ||
                  sk == LIR_T_STRUCT || sk == LIR_T_ENUM;
    int dst_agg = dk == LIR_T_STR || dk == LIR_T_ARRAY ||
                  dk == LIR_T_STRUCT || dk == LIR_T_ENUM;
    int dst_i64 = dst_type == LIR_T_I64 || dst_type == LIR_T_U64;
    if (src_agg && dst_i64) {
      char sty[128];
      type_text(m, src_type, sty, sizeof(sty));
      char gp[32], szp[32], sz0[32], sz1[32], mem[32], res[32];
      new_temp(E, gp, sizeof(gp));
      fprintf(E->out, "  %s = getelementptr %s, ptr null, i64 1\n", gp,
              sty);
      new_temp(E, szp, sizeof(szp));
      fprintf(E->out, "  %s = ptrtoint ptr %s to i64\n", szp, gp);
      new_temp(E, sz0, sizeof(sz0));
      fprintf(E->out, "  %s = add i64 %s, 8\n", sz0, szp);
      new_temp(E, sz1, sizeof(sz1));
      fprintf(E->out, "  %s = call ptr @lang_rt_alloc(i64 %s)\n", sz1,
              sz0);
      snprintf(mem, sizeof(mem), "%s", sz1);
      fprintf(E->out, "  store %s %s, ptr %s\n", sty, x, mem);
      new_temp(E, res, sizeof(res));
      fprintf(E->out, "  %s = ptrtoint ptr %s to i64\n", res, mem);
      char dd[128];
      type_text(m, dst_type, dd, sizeof(dd));
      fprintf(E->out, "  store %s %s, ptr %s\n", dd, res, resslot);
      return;
    }
    if (src_i64 && dst_agg) {
      char dty[128];
      type_text(m, dst_type, dty, sizeof(dty));
      char pp[32], res[32];
      new_temp(E, pp, sizeof(pp));
      fprintf(E->out, "  %s = inttoptr i64 %s to ptr\n", pp, x);
      new_temp(E, res, sizeof(res));
      fprintf(E->out, "  %s = load %s, ptr %s\n", res, dty, pp);
      fprintf(E->out, "  store %s %s, ptr %s\n", dty, res, resslot);
      return;
    }
  }

  /* Checked integer narrowing/signedness casts (R0002 on range violation).
   * Casts inside unchecked blocks keep the legacy truncating conversion. */
  if (!unchecked && lang_type_kind_is_integer(src_kind) &&
      lang_type_kind_is_integer(dst_kind) &&
      !lang_integer_cast_lossless(src_kind, dst_kind)) {
    char sv[32];
    const char *sv64 = x;
    if (!src_i64) {
      new_temp(E, sv, sizeof(sv));
      if (lang_type_kind_is_signed_integer(src_kind)) {
        fprintf(E->out, "  %s = sext i32 %s to i64\n", sv, x);
      } else {
        fprintf(E->out, "  %s = zext i32 %s to i64\n", sv, x);
      }
      sv64 = sv;
    }
    int64_t min_s = 0;
    uint64_t max_u = 0;
    int dst_signed = 0;
    lang_type_kind_int_bounds(dst_kind, &min_s, &max_u, &dst_signed);
    if (lang_type_kind_is_signed_integer(src_kind)) {
      if (dst_signed) {
        int64_t max_s = (int64_t)max_u;
        fprintf(E->out,
                "  call void @__lang_llvm_cast_check_signed(i64 %s, i64 "
                "%lld, i64 %lld)\n",
                sv64, (long long)min_s, (long long)max_s);
      } else {
        int64_t hi = max_u == UINT64_MAX ? INT64_MAX : (int64_t)max_u;
        fprintf(E->out,
                "  call void @__lang_llvm_cast_check_signed(i64 %s, i64 0, "
                "i64 %lld)\n",
                sv64, (long long)hi);
      }
    } else if (max_u != UINT64_MAX) {
      fprintf(E->out,
              "  call void @__lang_llvm_cast_check_unsigned(i64 %s, i64 "
              "%lld)\n",
              sv64, (long long)max_u);
    }
  }

  int narrow_bits = 0;
  int narrow_signed = 0;
  if (dst_kind == LANG_TYPE_U8) {
    narrow_bits = 8;
  } else if (dst_kind == LANG_TYPE_U16) {
    narrow_bits = 16;
  } else if (dst_kind == LANG_TYPE_I8) {
    narrow_bits = 8;
    narrow_signed = 1;
  } else if (dst_kind == LANG_TYPE_I16) {
    narrow_bits = 16;
    narrow_signed = 1;
  }
  char res[32];
  if (narrow_bits != 0) {
    char ival[32];
    const char *ity = "i32";
    if (sk == LIR_T_F64) {
      new_temp(E, ival, sizeof(ival));
      fprintf(E->out, "  %s = call i64 @%s(double %s)\n", ival,
              narrow_signed ? "__lang_llvm_f64_to_i64"
                            : "__lang_llvm_f64_to_u64",
              x);
      ity = "i64";
    } else if (sk == LIR_T_BOOL) {
      new_temp(E, ival, sizeof(ival));
      fprintf(E->out, "  %s = zext i1 %s to i32\n", ival, x);
    } else {
      snprintf(ival, sizeof(ival), "%s", x);
      ity = src_ty;
    }
    char tr[32];
    new_temp(E, tr, sizeof(tr));
    fprintf(E->out, "  %s = trunc %s %s to i%d\n", tr, ity, ival,
            narrow_bits);
    new_temp(E, res, sizeof(res));
    if (narrow_signed) {
      fprintf(E->out, "  %s = sext i%d %s to i32\n", res, narrow_bits, tr);
    } else {
      fprintf(E->out, "  %s = zext i%d %s to i32\n", res, narrow_bits, tr);
    }
  } else {
    char dst_ty[128];
    type_text(m, dst_type, dst_ty, sizeof(dst_ty));
    if (dst_type == LIR_T_BOOL) {
      if (sk == LIR_T_BOOL) {
        snprintf(res, sizeof(res), "%s", x);
      } else if (sk == LIR_T_F64) {
        new_temp(E, res, sizeof(res));
        fprintf(E->out, "  %s = fcmp une double %s, 0.0\n", res, x);
      } else {
        new_temp(E, res, sizeof(res));
        fprintf(E->out, "  %s = icmp ne %s %s, 0\n", res, src_ty, x);
      }
    } else if (dst_type == LIR_T_F64) {
      if (sk == LIR_T_F64) {
        snprintf(res, sizeof(res), "%s", x);
      } else if (sk == LIR_T_BOOL) {
        char z[32];
        new_temp(E, z, sizeof(z));
        fprintf(E->out, "  %s = zext i1 %s to i32\n", z, x);
        new_temp(E, res, sizeof(res));
        fprintf(E->out, "  %s = uitofp i32 %s to double\n", res, z);
      } else {
        new_temp(E, res, sizeof(res));
        if (src_signed) {
          fprintf(E->out, "  %s = sitofp %s %s to double\n", res, src_ty,
                  x);
        } else {
          fprintf(E->out, "  %s = uitofp %s %s to double\n", res, src_ty,
                  x);
        }
      }
    } else if (dst_type == LIR_T_I32 || dst_type == LIR_T_U32 ||
               dst_type == LIR_T_I64 || dst_type == LIR_T_U64) {
      int dst_i64 = (dst_type == LIR_T_I64 || dst_type == LIR_T_U64);
      if (sk == LIR_T_F64) {
        char call[32];
        new_temp(E, call, sizeof(call));
        int dst_signed = target_kind_is_signed(dst_kind, dst_type);
        fprintf(E->out, "  %s = call i64 @%s(double %s)\n", call,
                dst_signed ? "__lang_llvm_f64_to_i64"
                           : "__lang_llvm_f64_to_u64",
                x);
        if (dst_i64) {
          snprintf(res, sizeof(res), "%s", call);
        } else {
          new_temp(E, res, sizeof(res));
          fprintf(E->out, "  %s = trunc i64 %s to i32\n", res, call);
        }
      } else if (sk == LIR_T_BOOL) {
        new_temp(E, res, sizeof(res));
        fprintf(E->out, "  %s = zext i1 %s to %s\n", res, x, dst_ty);
      } else if (!src_i64 && !dst_i64) {
        snprintf(res, sizeof(res), "%s", x);
      } else if (!src_i64 && dst_i64) {
        new_temp(E, res, sizeof(res));
        if (src_signed) {
          fprintf(E->out, "  %s = sext i32 %s to i64\n", res, x);
        } else {
          fprintf(E->out, "  %s = zext i32 %s to i64\n", res, x);
        }
      } else if (src_i64 && !dst_i64) {
        new_temp(E, res, sizeof(res));
        fprintf(E->out, "  %s = trunc i64 %s to i32\n", res, x);
      } else {
        snprintf(res, sizeof(res), "%s", x);
      }
    } else {
      snprintf(res, sizeof(res), "%s", x);
    }
  }
  char dst_ty2[128];
  type_text(m, dst_type, dst_ty2, sizeof(dst_ty2));
  fprintf(E->out, "  store %s %s, ptr %s\n", dst_ty2, res, resslot);
  (void)rdepth;
}

/* ---------------------------------------------------------------------- */
/* DWARF debug metadata                                                   */
/* ---------------------------------------------------------------------- */
/*
 * Every emitted module carries a deterministic DWARF description:
 * a DICompileUnit, a DIFile (full directory + leaf source file), one
 * DISubprogram per emitted function, DIBasicType/DIDerivedType/
 * DICompositeType entries for the types of parameters and locals, one
 * DILocalVariable per parameter/local with a matching `llvm.dbg.declare`
 * intrinsic (plus `llvm.dbg.value` for SSA values assigned to scalars whose
 * address is never taken), and one DILocation per distinct (scope, line,
 * column) triple.
 * Instructions are annotated with `!dbg` attachments so that `clang`
 * materialises real `.debug_line` and `.debug_info` sections; this is what
 * AutoFDO sample profiles, post-link symbolizers and debuggers need.
 *
 * Metadata ids are assigned in a fixed order derived from the module shape
 * (never from pointer values, timestamps, or the process environment), so
 * emitted IR and the objects/assembly compiled from it stay byte-for-byte
 * reproducible for the same inputs.
 */

#define LANG_LLVM_DBG_ID_CU 0u
#define LANG_LLVM_DBG_ID_FILE 1u
#define LANG_LLVM_DBG_ID_FLAG_DWARF 2u
#define LANG_LLVM_DBG_ID_FLAG_DEBUGINFO 3u
#define LANG_LLVM_DBG_ID_FIRST 4u

static uint32_t fn_decl_line_of(const LangIrFunction *fn);

typedef struct DbgLoc {
  uint32_t line;
  uint32_t col;
  uint32_t scope;
  uint32_t id;
} DbgLoc;

typedef struct DbgInfo {
  int enabled;
  uint32_t next_id;
  uint32_t loc_base;
  size_t n_locs;
  size_t cap_locs;
  size_t last_index;
  DbgLoc *locs;
  /* Pre-formatted metadata node lines, printed after the fixed header and
   * before the DILocation nodes. */
  char *meta;
  size_t meta_len;
  size_t meta_cap;
  /* Per module type index -> metadata id (0 when not allocated yet). */
  uint32_t *type_root;
  size_t n_type_root;
  /* Per module type index memoised storage layout in bytes (align 0 = not
   * computed yet). Matches the LLVM struct types from emit_type_defs. */
  uint64_t *type_size;
  uint64_t *type_align;
  /* Per module function index (0 for extern functions). */
  uint32_t *fn_subprog;
  uint32_t *fn_typelist;
  size_t *fn_var_base;
  size_t *fn_var_count;
  /* Flattened per-function local variable metadata ids (0 = skipped). */
  uint32_t *var_ids;
  size_t n_vars;
  size_t cap_vars;
} DbgInfo;

/* Growable string builder used for metadata lines and literal lists. */
static int sb_addf(char **buf, size_t *len, size_t *cap, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int need = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (need < 0) {
    va_end(ap2);
    return -1;
  }
  size_t want = *len + (size_t)need + 1u;
  if (want > *cap) {
    size_t ncap = *cap == 0u ? 64u : *cap;
    while (ncap < want) {
      ncap *= 2u;
    }
    char *grown = (char *)realloc(*buf, ncap);
    if (grown == NULL) {
      va_end(ap2);
      return -1;
    }
    *buf = grown;
    *cap = ncap;
  }
  vsnprintf(*buf + *len, (size_t)need + 1u, fmt, ap2);
  va_end(ap2);
  *len += (size_t)need;
  return 0;
}

static int sb_put_md_string(char **buf, size_t *len, size_t *cap,
                            const char *text) {
  if (sb_addf(buf, len, cap, "\"") != 0) {
    return -1;
  }
  for (const char *p = text != NULL ? text : ""; *p != '\0'; p++) {
    unsigned char c = (unsigned char)*p;
    if (c == '"' || c == '\\') {
      if (sb_addf(buf, len, cap, "\\%c", (char)c) != 0) {
        return -1;
      }
    } else if (c < 0x20u || c >= 0x7fu) {
      if (sb_addf(buf, len, cap, "\\%02X", (unsigned int)c) != 0) {
        return -1;
      }
    } else if (sb_addf(buf, len, cap, "%c", (char)c) != 0) {
      return -1;
    }
  }
  return sb_addf(buf, len, cap, "\"");
}

static uint32_t dbg_next_id(DbgInfo *dbg) {
  if (dbg == NULL || !dbg->enabled) {
    return 0u;
  }
  return dbg->next_id++;
}

static int dbg_putf(DbgInfo *dbg, const char *fmt, ...) {
  if (dbg == NULL || !dbg->enabled) {
    return 0;
  }
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int need = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (need < 0) {
    va_end(ap2);
    return -1;
  }
  size_t want = dbg->meta_len + (size_t)need + 1u;
  if (want > dbg->meta_cap) {
    size_t ncap = dbg->meta_cap == 0u ? 512u : dbg->meta_cap;
    while (ncap < want) {
      ncap *= 2u;
    }
    char *grown = (char *)realloc(dbg->meta, ncap);
    if (grown == NULL) {
      va_end(ap2);
      return -1;
    }
    dbg->meta = grown;
    dbg->meta_cap = ncap;
  }
  vsnprintf(dbg->meta + dbg->meta_len, (size_t)need + 1u, fmt, ap2);
  va_end(ap2);
  dbg->meta_len += (size_t)need;
  return 0;
}

static const char *llvm_frame_leaf(const LangIrModule *m, char *buf,
                                   size_t cap) {
  const char *fallback = "input.lore";
  if (m == NULL || m->source_path == NULL || m->source_path[0] == '\0' ||
      cap == 0u) {
    return fallback;
  }
  const char *leaf = m->source_path;
  for (const char *q = m->source_path; *q != '\0'; q++) {
    if (*q == '/' || *q == '\\') {
      leaf = q + 1;
    }
  }
  if (*leaf == '\0' || strlen(leaf) >= cap) {
    return fallback;
  }
  (void)snprintf(buf, cap, "%s", leaf);
  return buf;
}

/* Directory component of the source path for DIFile.directory.
 *
 * Determinism policy: relative source paths keep their full normalised
 * relative directory (e.g. `src/app/main.lore` -> `src/app`), so directory
 * structure is preserved in DWARF without embedding host paths. Absolute
 * source paths are first relativised against the current working directory
 * when the source lives under it; absolute paths outside the working
 * directory collapse to `""` (leaf-only) so outputs never depend on the
 * host/checkout directory (byte-identical builds across directories). */
#define LANG_LLVM_PATH_MAX_COMPONENTS 256

static int llvm_path_split(const char *path, int absolute_hint,
                           char *store, size_t store_cap,
                           char *comps[LANG_LLVM_PATH_MAX_COMPONENTS]) {
  int n = 0;
  size_t used = 0;
  const char *p = path != NULL ? path : "";
  while (*p != '\0') {
    while (*p == '/' || *p == '\\') {
      p++;
    }
    const char *start = p;
    while (*p != '\0' && *p != '/' && *p != '\\') {
      p++;
    }
    size_t len = (size_t)(p - start);
    if (len == 0u || (len == 1u && start[0] == '.')) {
      continue;
    }
    if (len == 2u && start[0] == '.' && start[1] == '.') {
      if (n > 0 && strcmp(comps[n - 1], "..") != 0) {
        n--;
      } else if (!absolute_hint &&
                 n < LANG_LLVM_PATH_MAX_COMPONENTS) {
        if (used + 3u > store_cap) {
          break;
        }
        memcpy(store + used, "..", 2u);
        store[used + 2u] = '\0';
        comps[n++] = store + used;
        used += 3u;
      }
      continue;
    }
    if (n >= LANG_LLVM_PATH_MAX_COMPONENTS || used + len + 1u > store_cap) {
      break;
    }
    memcpy(store + used, start, len);
    store[used + len] = '\0';
    comps[n++] = store + used;
    used += len + 1u;
  }
  return n;
}

static const char *llvm_frame_dir(const LangIrModule *m, char *buf,
                                  size_t cap) {
  if (buf == NULL || cap == 0u) {
    return "";
  }
  buf[0] = '\0';
  if (m == NULL || m->source_path == NULL || m->source_path[0] == '\0') {
    return buf;
  }
  const char *path = m->source_path;
  int absolute = path[0] == '/' || path[0] == '\\';
  char store[2048];
  char *comps[LANG_LLVM_PATH_MAX_COMPONENTS];
  int n = llvm_path_split(path, absolute, store, sizeof(store), comps);
  if (n <= 1) {
    return buf;
  }
  int dir_n = n - 1; /* drop the leaf file name */
  if (!absolute) {
    size_t used = 0;
    for (int i = 0; i < dir_n; i++) {
      size_t len = strlen(comps[i]);
      if (used + len + 2u > cap) {
        return "";
      }
      if (i > 0) {
        buf[used++] = '/';
      }
      memcpy(buf + used, comps[i], len);
      used += len;
    }
    buf[used] = '\0';
    return buf;
  }
  /* Absolute path: relativise against the working directory when the source
   * directory is inside it; otherwise emit leaf-only (directory ""). */
  char cwd[1024];
  if (getcwd(cwd, sizeof(cwd)) == NULL) {
    return buf;
  }
  char cwd_store[2048];
  char *cwd_comps[LANG_LLVM_PATH_MAX_COMPONENTS];
  int cwd_n = llvm_path_split(cwd, 1, cwd_store, sizeof(cwd_store),
                              cwd_comps);
  if (cwd_n <= 0 || dir_n < cwd_n) {
    return buf;
  }
  for (int i = 0; i < cwd_n; i++) {
    if (strcmp(comps[i], cwd_comps[i]) != 0) {
      return buf;
    }
  }
  size_t used = 0;
  for (int i = cwd_n; i < dir_n; i++) {
    size_t len = strlen(comps[i]);
    if (used + len + 2u > cap) {
      return "";
    }
    if (i > cwd_n) {
      buf[used++] = '/';
    }
    memcpy(buf + used, comps[i], len);
    used += len;
  }
  buf[used] = '\0';
  return buf;
}

static uint32_t dbg_alloc_basic(DbgInfo *dbg, const char *name, unsigned size,
                                const char *encoding) {
  uint32_t id = dbg_next_id(dbg);
  if (id == 0u) {
    return 0u;
  }
  char *line = NULL;
  size_t llen = 0, lcap = 0;
  int rc = sb_addf(&line, &llen, &lcap, "!%u = !DIBasicType(name: ", id);
  if (rc == 0) {
    rc = sb_put_md_string(&line, &llen, &lcap, name);
  }
  if (rc == 0) {
    rc = sb_addf(&line, &llen, &lcap, ", size: %u, encoding: %s)\n", size,
                 encoding);
  }
  if (rc == 0) {
    rc = dbg_putf(dbg, "%s", line);
  }
  free(line);
  if (rc != 0) {
    return 0u;
  }
  return id;
}

static uint32_t dbg_narrow_basic(DbgInfo *dbg, const LangIrModule *m,
                                 uint32_t canonical, uint8_t width) {
  char name[16];
  const char *enc = "DW_ATE_unsigned";
  const LangIrType *ct = &m->types[canonical];
  if (ct->kind == LIR_T_I32) {
    (void)snprintf(name, sizeof(name), "i%u", (unsigned)width * 8u);
    enc = "DW_ATE_signed";
  } else if (ct->kind == LIR_T_U32) {
    (void)snprintf(name, sizeof(name), "u%u", (unsigned)width * 8u);
  } else {
    (void)snprintf(name, sizeof(name), "bit%u", (unsigned)width * 8u);
  }
  return dbg_alloc_basic(dbg, name, (unsigned)width * 8u, enc);
}

static uint32_t dbg_type_id(DbgInfo *dbg, const LangIrModule *m, uint32_t t);

static uint64_t dbg_align_up(uint64_t value, uint64_t align) {
  return align <= 1u ? value : (value + align - 1u) / align * align;
}

static void dbg_type_layout(DbgInfo *dbg, const LangIrModule *m, uint32_t t,
                            uint64_t *out_size, uint64_t *out_align);

/* Append one naturally aligned member to a struct layout; returns its byte
 * offset. */
static uint64_t dbg_layout_add(uint64_t *size, uint64_t *align,
                               uint64_t member_size, uint64_t member_align) {
  uint64_t offset = dbg_align_up(*size, member_align);
  *size = offset + member_size;
  if (member_align > *align) {
    *align = member_align;
  }
  return offset;
}

/* Storage layout of the per-variant payload struct (`{ i8 }` when empty). */
static void dbg_variant_layout(DbgInfo *dbg, const LangIrModule *m,
                               const LangIrVariant *var, uint64_t *out_size,
                               uint64_t *out_align) {
  uint64_t size = 0u;
  uint64_t align = 1u;
  for (uint32_t p = 0; p < var->n_payload; p++) {
    uint64_t ps = 0u;
    uint64_t pa = 1u;
    dbg_type_layout(dbg, m, var->payload_types[p], &ps, &pa);
    (void)dbg_layout_add(&size, &align, ps, pa);
  }
  if (var->n_payload == 0u) {
    size = 1u;
  }
  *out_size = dbg_align_up(size, align);
  *out_align = align;
}

/* Natural size/alignment in bytes of the LLVM type emitted for `t` under the
 * x86-64/AArch64 Linux data layouts (i1 stored as one byte, pointers, i64 and
 * double 8-byte aligned). */
static void dbg_type_layout(DbgInfo *dbg, const LangIrModule *m, uint32_t t,
                            uint64_t *out_size, uint64_t *out_align) {
  *out_size = 0u;
  *out_align = 1u;
  if (t >= m->n_types || t >= dbg->n_type_root) {
    return;
  }
  if (dbg->type_align[t] != 0u) {
    *out_size = dbg->type_size[t];
    *out_align = dbg->type_align[t];
    return;
  }
  const LangIrType *ty = &m->types[t];
  uint64_t size = 0u;
  uint64_t align = 1u;
  switch (ty->kind) {
    case LIR_T_BOOL:
      size = 1u;
      break;
    case LIR_T_I32:
    case LIR_T_U32:
      size = 4u;
      align = 4u;
      break;
    case LIR_T_I64:
    case LIR_T_U64:
    case LIR_T_F64:
    case LIR_T_FN:
      size = 8u;
      align = 8u;
      break;
    case LIR_T_STR:
      size = 16u;
      align = 8u;
      break;
    case LIR_T_ARRAY: {
      uint64_t es = 0u;
      if (ty->compact_elem_width != 0u) {
        es = (uint64_t)ty->compact_elem_width;
        align = es;
      } else {
        dbg_type_layout(dbg, m, ty->elem, &es, &align);
      }
      size = ty->len > 0 ? es * (uint64_t)ty->len : 0u;
      break;
    }
    case LIR_T_STRUCT:
      for (uint32_t f = 0; f < ty->n_fields; f++) {
        uint64_t fs = 0u;
        uint64_t fa = 1u;
        if (ty->fields[f].compact_width != 0u) {
          fs = (uint64_t)ty->fields[f].compact_width;
          fa = fs;
        } else {
          dbg_type_layout(dbg, m, ty->fields[f].type, &fs, &fa);
        }
        (void)dbg_layout_add(&size, &align, fs, fa);
      }
      if (ty->n_fields == 0u) {
        size = 1u;
      }
      size = dbg_align_up(size, align);
      break;
    case LIR_T_ENUM:
      if (ty->enum_packing != 0u) {
        size = 8u;
        align = 8u;
        break;
      }
      size = 4u;
      align = 4u;
      for (uint32_t v = 0; v < ty->n_variants; v++) {
        uint64_t vs = 0u;
        uint64_t va = 1u;
        dbg_variant_layout(dbg, m, &ty->variants[v], &vs, &va);
        (void)dbg_layout_add(&size, &align, vs, va);
      }
      if (ty->n_variants == 0u) {
        size += 1u;
      }
      size = dbg_align_up(size, align);
      break;
    default:
      break;
  }
  dbg->type_size[t] = size;
  dbg->type_align[t] = align;
  *out_size = size;
  *out_align = align;
}

/* Write one DW_TAG_member node. `scope` may be 0 (omitted); `extra` is a
 * literal attribute suffix such as `, extraData: i32 1` or "". */
static int dbg_put_member(DbgInfo *dbg, uint32_t id, const char *name,
                          uint32_t scope, uint32_t base, uint64_t size_bits,
                          uint64_t offset_bits, const char *extra) {
  char *line = NULL;
  size_t len = 0;
  size_t cap = 0;
  int rc = sb_addf(&line, &len, &cap,
                   "!%u = !DIDerivedType(tag: DW_TAG_member, name: ", id);
  if (rc == 0) {
    rc = sb_put_md_string(&line, &len, &cap, name);
  }
  if (rc == 0 && scope != 0u) {
    rc = sb_addf(&line, &len, &cap, ", scope: !%u", scope);
  }
  if (rc == 0) {
    rc = sb_addf(&line, &len, &cap,
                 ", file: !1, line: 0, baseType: !%u, size: %llu, "
                 "offset: %llu%s)\n",
                 base, (unsigned long long)size_bits,
                 (unsigned long long)offset_bits, extra);
  }
  if (rc == 0) {
    rc = dbg_putf(dbg, "%s", line);
  }
  free(line);
  return rc;
}

/* Write one DICompositeType node. `name` may be NULL and `scope`, `base` and
 * `discriminator` may be 0; absent attributes are omitted. */
static int dbg_put_composite(DbgInfo *dbg, uint32_t id, const char *tag,
                             const char *name, uint32_t scope,
                             uint64_t size_bits, uint32_t base,
                             const uint32_t *elems, size_t n_elems,
                             uint32_t discriminator) {
  char *line = NULL;
  size_t len = 0;
  size_t cap = 0;
  int rc = sb_addf(&line, &len, &cap, "!%u = !DICompositeType(tag: %s", id,
                   tag);
  if (rc == 0 && name != NULL) {
    rc = sb_addf(&line, &len, &cap, ", name: ");
    if (rc == 0) {
      rc = sb_put_md_string(&line, &len, &cap, name);
    }
  }
  if (rc == 0 && scope != 0u) {
    rc = sb_addf(&line, &len, &cap, ", scope: !%u", scope);
  }
  if (rc == 0) {
    rc = sb_addf(&line, &len, &cap, ", file: !1, line: 0");
  }
  if (rc == 0 && base != 0u) {
    rc = sb_addf(&line, &len, &cap, ", baseType: !%u", base);
  }
  if (rc == 0) {
    rc = sb_addf(&line, &len, &cap, ", size: %llu",
                 (unsigned long long)size_bits);
  }
  if (rc == 0 && n_elems > 0u) {
    rc = sb_addf(&line, &len, &cap, ", elements: !{");
    for (size_t k = 0; k < n_elems && rc == 0; k++) {
      rc = sb_addf(&line, &len, &cap, "%s!%u", k == 0u ? "" : ", ", elems[k]);
    }
    if (rc == 0) {
      rc = sb_addf(&line, &len, &cap, "}");
    }
  }
  if (rc == 0 && discriminator != 0u) {
    rc = sb_addf(&line, &len, &cap, ", discriminator: !%u", discriminator);
  }
  if (rc == 0) {
    rc = sb_addf(&line, &len, &cap, ")\n");
  }
  if (rc == 0) {
    rc = dbg_putf(dbg, "%s", line);
  }
  free(line);
  return rc;
}

static uint32_t *dbg_alloc_ids(size_t n) {
  return (uint32_t *)calloc(n == 0u ? 1u : n, sizeof(uint32_t));
}

static int dbg_put_struct_type(DbgInfo *dbg, const LangIrModule *m,
                               uint32_t t, uint32_t root) {
  const LangIrType *ty = &m->types[t];
  uint32_t *members = dbg_alloc_ids(ty->n_fields);
  if (members == NULL) {
    return -1;
  }
  uint64_t size = 0u;
  uint64_t align = 1u;
  int rc = 0;
  for (uint32_t f = 0; f < ty->n_fields && rc == 0; f++) {
    uint64_t fs = 0u;
    uint64_t fa = 1u;
    if (ty->fields[f].compact_width != 0u) {
      fs = (uint64_t)ty->fields[f].compact_width;
      fa = fs;
    } else {
      dbg_type_layout(dbg, m, ty->fields[f].type, &fs, &fa);
    }
    uint64_t offset = dbg_layout_add(&size, &align, fs, fa);
    uint32_t base =
        ty->fields[f].compact_width != 0u
            ? dbg_narrow_basic(dbg, m, ty->fields[f].type,
                               ty->fields[f].compact_width)
            : dbg_type_id(dbg, m, ty->fields[f].type);
    members[f] = dbg_next_id(dbg);
    if (base == 0u || members[f] == 0u) {
      rc = -1;
      break;
    }
    rc = dbg_put_member(
        dbg, members[f],
        ty->fields[f].name != NULL ? ty->fields[f].name : "field", 0u, base,
        fs * 8u, offset * 8u, "");
  }
  if (rc == 0) {
    dbg_type_layout(dbg, m, t, &size, &align);
    rc = dbg_put_composite(dbg, root, "DW_TAG_structure_type",
                           ty->name != NULL ? ty->name : "struct", 0u,
                           size * 8u, 0u, members, ty->n_fields, 0u);
  }
  free(members);
  return rc;
}

/* Write the DW_TAG_enumeration_type describing the variant tag. */
static int dbg_put_tag_enum(DbgInfo *dbg, const LangIrType *ty, uint32_t id,
                            const char *name, uint32_t scope) {
  int packed = ty->enum_packing != 0u;
  uint32_t base = packed
                      ? dbg_alloc_basic(dbg, "u64", 64u, "DW_ATE_unsigned")
                      : dbg_alloc_basic(dbg, "i32", 32u, "DW_ATE_signed");
  uint32_t *enums = dbg_alloc_ids(ty->n_variants);
  if (base == 0u || enums == NULL) {
    free(enums);
    return -1;
  }
  int rc = 0;
  for (uint32_t v = 0; v < ty->n_variants && rc == 0; v++) {
    enums[v] = dbg_next_id(dbg);
    if (enums[v] == 0u) {
      rc = -1;
      break;
    }
    char *line = NULL;
    size_t len = 0;
    size_t cap = 0;
    rc = sb_addf(&line, &len, &cap, "!%u = !DIEnumerator(name: ", enums[v]);
    if (rc == 0) {
      rc = sb_put_md_string(&line, &len, &cap,
                            ty->variants[v].name != NULL
                                ? ty->variants[v].name
                                : "variant");
    }
    if (rc == 0) {
      rc = sb_addf(&line, &len, &cap, ", value: %u)\n", (unsigned)v);
    }
    if (rc == 0) {
      rc = dbg_putf(dbg, "%s", line);
    }
    free(line);
  }
  if (rc == 0) {
    rc = dbg_put_composite(dbg, id, "DW_TAG_enumeration_type", name, scope,
                           packed ? 64u : 32u, base, enums, ty->n_variants,
                           0u);
  }
  free(enums);
  return rc;
}

/* Write the payload structure of one enum variant. Packed enums describe
 * their payloads as bit fields of the shared 64-bit scalar. */
static int dbg_put_variant_struct(DbgInfo *dbg, const LangIrModule *m,
                                  uint32_t t, uint32_t v, uint32_t id,
                                  uint32_t scope, uint64_t size_bytes) {
  const LangIrType *ty = &m->types[t];
  const LangIrVariant *var = &ty->variants[v];
  int packed = ty->enum_packing != 0u;
  uint32_t *members = dbg_alloc_ids(var->n_payload);
  if (members == NULL) {
    return -1;
  }
  size_t n_members = 0u;
  uint64_t size = 0u;
  uint64_t align = 1u;
  int rc = 0;
  for (uint32_t p = 0; p < var->n_payload && rc == 0; p++) {
    uint32_t pt = var->payload_types[p];
    uint64_t ps = 0u;
    uint64_t pa = 1u;
    dbg_type_layout(dbg, m, pt, &ps, &pa);
    uint64_t size_bits = ps * 8u;
    uint64_t offset_bits = dbg_layout_add(&size, &align, ps, pa) * 8u;
    const char *extra = "";
    if (packed) {
      size_bits = lang_ir_enum_payload_width(m, t, v, p);
      offset_bits = lang_ir_enum_payload_shift(m, t, v, p);
      extra = ", flags: DIFlagBitField, extraData: i64 0";
      if (size_bits == 0u) {
        continue;
      }
    }
    uint32_t base = dbg_type_id(dbg, m, pt);
    uint32_t mid = dbg_next_id(dbg);
    if (base == 0u || mid == 0u) {
      rc = -1;
      break;
    }
    char name[32];
    (void)snprintf(name, sizeof(name), "__%u", (unsigned)p);
    rc = dbg_put_member(dbg, mid, name, id, base, size_bits, offset_bits,
                        extra);
    members[n_members++] = mid;
  }
  if (rc == 0) {
    rc = dbg_put_composite(dbg, id, "DW_TAG_structure_type",
                           var->name != NULL ? var->name : "variant", scope,
                           size_bytes * 8u, 0u, members, n_members, 0u);
  }
  free(members);
  return rc;
}

/* Enums without payloads are plain enumeration types. Enums with payloads are
 * tagged unions: a structure holding a DW_TAG_variant_part whose discriminator
 * is the tag and whose variants each name one payload structure at its real
 * storage offset (unpacked variants occupy disjoint storage). */
static int dbg_put_enum_type(DbgInfo *dbg, const LangIrModule *m, uint32_t t,
                             uint32_t root) {
  const LangIrType *ty = &m->types[t];
  const char *name = ty->name != NULL ? ty->name : "enum";
  int packed = ty->enum_packing != 0u;
  unsigned tag_shift = packed ? lang_ir_enum_tag_shift(m, t) : 0u;
  int has_payload = 0;
  for (uint32_t v = 0; v < ty->n_variants; v++) {
    if (ty->variants[v].n_payload > 0u) {
      has_payload = 1;
      break;
    }
  }
  if (!has_payload && tag_shift == 0u) {
    return dbg_put_tag_enum(dbg, ty, root, name, 0u);
  }
  uint32_t part = dbg_next_id(dbg);
  uint32_t tag_type = dbg_next_id(dbg);
  uint32_t tag_member = 0u;
  uint32_t *variants = dbg_alloc_ids(ty->n_variants);
  if (part == 0u || tag_type == 0u || variants == NULL) {
    free(variants);
    return -1;
  }
  int rc = dbg_put_tag_enum(dbg, ty, tag_type, "Tag", root);
  /* A shift of 64 means the scalar has no tag bits (the tag is always 0). */
  if (rc == 0 && tag_shift < 64u) {
    tag_member = dbg_next_id(dbg);
    rc = tag_member == 0u
             ? -1
             : dbg_put_member(
                   dbg, tag_member, "tag", part, tag_type,
                   packed ? 64u - tag_shift : 32u, tag_shift,
                   packed ? ", flags: DIFlagArtificial | DIFlagBitField, "
                            "extraData: i64 0"
                          : ", flags: DIFlagArtificial");
  }
  uint64_t size = 4u;
  uint64_t align = 4u;
  for (uint32_t v = 0; v < ty->n_variants && rc == 0; v++) {
    uint64_t vs = 8u;
    uint64_t offset = 0u;
    if (!packed) {
      uint64_t va = 1u;
      dbg_variant_layout(dbg, m, &ty->variants[v], &vs, &va);
      offset = dbg_layout_add(&size, &align, vs, va);
    }
    uint32_t payload = dbg_next_id(dbg);
    variants[v] = dbg_next_id(dbg);
    if (payload == 0u || variants[v] == 0u) {
      rc = -1;
      break;
    }
    rc = dbg_put_variant_struct(dbg, m, t, v, payload, root, vs);
    if (rc == 0) {
      /* extraData holds the discriminant value; it is only meaningful (and
       * only accepted by LLVM) when the variant part has a discriminator. */
      char extra[48];
      extra[0] = '\0';
      if (tag_member != 0u) {
        (void)snprintf(extra, sizeof(extra), ", extraData: i32 %u",
                       (unsigned)v);
      }
      rc = dbg_put_member(
          dbg, variants[v],
          ty->variants[v].name != NULL ? ty->variants[v].name : "variant",
          part, payload, vs * 8u, offset * 8u, extra);
    }
  }
  if (rc == 0) {
    dbg_type_layout(dbg, m, t, &size, &align);
    rc = dbg_put_composite(dbg, part, "DW_TAG_variant_part", NULL, root,
                           size * 8u, 0u, variants, ty->n_variants,
                           tag_member);
  }
  if (rc == 0) {
    rc = dbg_put_composite(dbg, root, "DW_TAG_structure_type", name, 0u,
                           size * 8u, 0u, &part, 1u, 0u);
  }
  free(variants);
  return rc;
}

static uint32_t dbg_alloc_type_uncached(DbgInfo *dbg, const LangIrModule *m,
                                        uint32_t t) {
  const LangIrType *ty = &m->types[t];
  switch (ty->kind) {
    case LIR_T_BOOL:
      return dbg_alloc_basic(dbg, "bool", 8u, "DW_ATE_boolean");
    case LIR_T_I32:
      return dbg_alloc_basic(dbg, "i32", 32u, "DW_ATE_signed");
    case LIR_T_I64:
      return dbg_alloc_basic(dbg, "i64", 64u, "DW_ATE_signed");
    case LIR_T_U32:
      return dbg_alloc_basic(dbg, "u32", 32u, "DW_ATE_unsigned");
    case LIR_T_U64:
      return dbg_alloc_basic(dbg, "u64", 64u, "DW_ATE_unsigned");
    case LIR_T_FN:
      return dbg_alloc_basic(dbg, "fn", 64u, "DW_ATE_unsigned");
    case LIR_T_F64:
      return dbg_alloc_basic(dbg, "f64", 64u, "DW_ATE_float");
    case LIR_T_STR: {
      uint32_t ch = dbg_alloc_basic(dbg, "char", 8u, "DW_ATE_signed_char");
      if (ch == 0u) {
        return 0u;
      }
      uint32_t id = dbg_next_id(dbg);
      if (id == 0u) {
        return 0u;
      }
      if (dbg_putf(dbg,
                   "!%u = !DIDerivedType(tag: DW_TAG_pointer_type, "
                   "name: \"str\", file: !1, line: 0, baseType: !%u, "
                   "size: 64)\n",
                   id, ch) != 0) {
        return 0u;
      }
      return id;
    }
    case LIR_T_ARRAY: {
      uint32_t root = dbg_next_id(dbg);
      if (root == 0u) {
        return 0u;
      }
      uint32_t elem =
          ty->compact_elem_width != 0u
              ? dbg_narrow_basic(dbg, m, ty->elem, ty->compact_elem_width)
              : dbg_type_id(dbg, m, ty->elem);
      if (elem == 0u) {
        return 0u;
      }
      uint32_t sub = dbg_next_id(dbg);
      if (sub == 0u) {
        return 0u;
      }
      long long len = (long long)ty->len;
      if (len < 0) {
        len = 0;
      }
      if (dbg_putf(dbg, "!%u = !DISubrange(count: %lld)\n", sub, len) != 0) {
        return 0u;
      }
      uint64_t size = 0u;
      uint64_t align = 1u;
      dbg_type_layout(dbg, m, t, &size, &align);
      if (dbg_putf(dbg,
                   "!%u = !DICompositeType(tag: DW_TAG_array_type, "
                   "name: \"array\", file: !1, line: 0, baseType: !%u, "
                   "size: %llu, elements: !{!%u})\n",
                   root, elem, (unsigned long long)(size * 8u), sub) != 0) {
        return 0u;
      }
      return root;
    }
    case LIR_T_STRUCT: {
      uint32_t root = dbg_next_id(dbg);
      if (root == 0u) {
        return 0u;
      }
      return dbg_put_struct_type(dbg, m, t, root) == 0 ? root : 0u;
    }
    case LIR_T_ENUM: {
      uint32_t root = dbg_next_id(dbg);
      if (root == 0u) {
        return 0u;
      }
      return dbg_put_enum_type(dbg, m, t, root) == 0 ? root : 0u;
    }
    default:
      return dbg_alloc_basic(dbg, "u8", 8u, "DW_ATE_unsigned");
  }
}

static uint32_t dbg_type_id(DbgInfo *dbg, const LangIrModule *m, uint32_t t) {
  if (dbg == NULL || !dbg->enabled || m == NULL || t >= m->n_types ||
      t >= dbg->n_type_root) {
    return 0u;
  }
  if (m->types[t].kind == LIR_T_VOID) {
    return 0u;
  }
  if (dbg->type_root[t] != 0u) {
    return dbg->type_root[t];
  }
  uint32_t id = dbg_alloc_type_uncached(dbg, m, t);
  if (id != 0u) {
    dbg->type_root[t] = id;
  }
  return id;
}

static uint32_t dbg_subprogram_id(const DbgInfo *dbg, size_t fi) {
  return dbg != NULL && dbg->fn_subprog != NULL ? dbg->fn_subprog[fi] : 0u;
}

/* Best known declaration position of local `li`: parameters use the function
 * declaration line, other locals their first store (the initializer), falling
 * back to the first other access. `out_col` is 0 when unknown. */
static void fn_local_pos(const LangIrFunction *fn, size_t li,
                         uint32_t *out_line, uint32_t *out_col) {
  *out_line = fn_decl_line_of(fn);
  *out_col = 0u;
  if (li < fn->n_params) {
    return;
  }
  int found = 0;
  for (size_t k = 0; k < fn->n_instrs; k++) {
    const LangIrInstr *in = &fn->instrs[k];
    if ((in->op != LIR_LOAD_LOCAL && in->op != LIR_STORE_LOCAL &&
         in->op != LIR_LADDR_LOCAL) ||
        (size_t)in->a != li || in->line == 0u) {
      continue;
    }
    if (in->op == LIR_STORE_LOCAL || !found) {
      *out_line = in->line;
      *out_col = in->col;
      found = 1;
    }
    if (in->op == LIR_STORE_LOCAL) {
      return;
    }
  }
}

/* Scalars whose SSA values can be described directly by `llvm.dbg.value`. */
static int dbg_is_scalar(const LangIrModule *m, uint32_t t) {
  if (t >= m->n_types) {
    return 0;
  }
  switch (m->types[t].kind) {
    case LIR_T_BOOL:
    case LIR_T_I32:
    case LIR_T_I64:
    case LIR_T_U32:
    case LIR_T_U64:
    case LIR_T_F64:
      return 1;
    default:
      return 0;
  }
}

/* Per-local DILocalVariable ids eligible for `llvm.dbg.value` (0 = not
 * eligible): named scalars whose address is never taken, so every assignment
 * is a visible STORE_LOCAL. Returns NULL when none or out of memory; the
 * `llvm.dbg.declare` description then remains the only one. */
static uint32_t *dbg_value_vars(const DbgInfo *dbg, const LangIrModule *m,
                                const LangIrFunction *fn, size_t fi) {
  if (dbg->var_ids == NULL || fn->n_locals == 0u) {
    return NULL;
  }
  uint32_t *vars = (uint32_t *)calloc(fn->n_locals, sizeof(uint32_t));
  if (vars == NULL) {
    return NULL;
  }
  for (size_t li = 0; li < fn->n_locals; li++) {
    if (dbg_is_scalar(m, fn->locals[li].type)) {
      vars[li] = dbg->var_ids[dbg->fn_var_base[fi] + li];
    }
  }
  for (size_t k = 0; k < fn->n_instrs; k++) {
    const LangIrInstr *in = &fn->instrs[k];
    if (in->op == LIR_LADDR_LOCAL && (size_t)in->a < fn->n_locals) {
      vars[in->a] = 0u;
    }
  }
  return vars;
}

static void dbg_info_init(DbgInfo *dbg, int enabled,
                          const LangIrModule *m) {
  memset(dbg, 0, sizeof(*dbg));
  dbg->enabled = enabled;
  dbg->next_id = LANG_LLVM_DBG_ID_FIRST;
  dbg->last_index = SIZE_MAX;
  if (!enabled || m == NULL) {
    dbg->enabled = 0;
    return;
  }
  size_t nf = m->n_funcs;
  size_t nt = m->n_types;
  if (nt > 0u) {
    dbg->type_root = (uint32_t *)calloc(nt, sizeof(uint32_t));
    dbg->n_type_root = nt;
    dbg->type_size = (uint64_t *)calloc(nt, sizeof(uint64_t));
    dbg->type_align = (uint64_t *)calloc(nt, sizeof(uint64_t));
    if (dbg->type_root == NULL || dbg->type_size == NULL ||
        dbg->type_align == NULL) {
      dbg->enabled = 0;
      return;
    }
  }
  if (nf > 0u) {
    dbg->fn_subprog = (uint32_t *)calloc(nf, sizeof(uint32_t));
    dbg->fn_typelist = (uint32_t *)calloc(nf, sizeof(uint32_t));
    dbg->fn_var_base = (size_t *)calloc(nf, sizeof(size_t));
    dbg->fn_var_count = (size_t *)calloc(nf, sizeof(size_t));
    if (dbg->fn_subprog == NULL ||
        dbg->fn_typelist == NULL || dbg->fn_var_base == NULL ||
        dbg->fn_var_count == NULL) {
      dbg->enabled = 0;
      return;
    }
  }
  for (size_t i = 0; i < nf; i++) {
    const LangIrFunction *fn = &m->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    uint32_t sp = dbg_next_id(dbg);
    uint32_t subr = dbg_next_id(dbg);
    uint32_t tlist = dbg_next_id(dbg);
    if (sp == 0u || subr == 0u || tlist == 0u) {
      dbg->enabled = 0;
      return;
    }
    dbg->fn_subprog[i] = sp;
    dbg->fn_typelist[i] = tlist;

    char *list = NULL;
    size_t llen = 0, lcap = 0;
    int failed = 0;
    if (sb_addf(&list, &llen, &lcap, "!{") != 0) {
      failed = 1;
    }
    uint32_t ret_id =
        fn->ret_type != LIR_T_VOID
            ? dbg_type_id(dbg, m, fn->ret_type)
            : 0u;
    if (!failed) {
      if (ret_id != 0u) {
        if (sb_addf(&list, &llen, &lcap, "!%u", ret_id) != 0) {
          failed = 1;
        }
      } else if (sb_addf(&list, &llen, &lcap, "null") != 0) {
        failed = 1;
      }
    }
    for (size_t p = 0; p < fn->n_params && !failed; p++) {
      uint32_t pid = dbg_type_id(dbg, m, fn->param_types[p]);
      if (pid == 0u) {
        if (sb_addf(&list, &llen, &lcap, ", null") != 0) {
          failed = 1;
        }
      } else if (sb_addf(&list, &llen, &lcap, ", !%u", pid) != 0) {
        failed = 1;
      }
    }
    if (!failed && sb_addf(&list, &llen, &lcap, "}") != 0) {
      failed = 1;
    }
    if (!failed) {
      if (dbg_putf(dbg, "!%u = %s\n", tlist, list) != 0) {
        failed = 1;
      }
    }
    free(list);
    if (failed) {
      dbg->enabled = 0;
      return;
    }
    uint32_t decl_line = fn_decl_line_of(fn);
    if (dbg_putf(dbg, "!%u = !DISubroutineType(types: !%u)\n", subr,
                 tlist) != 0) {
      dbg->enabled = 0;
      return;
    }
    char *line = NULL;
    size_t ln = 0, lc = 0;
    int rc = sb_addf(&line, &ln, &lc,
                     "!%u = distinct !DISubprogram(name: ", sp);
    if (rc == 0) {
      char namebuf[256];
      sanitize_ident(fn->name != NULL ? fn->name : "?", namebuf,
                     sizeof(namebuf));
      rc = sb_put_md_string(&line, &ln, &lc, namebuf);
    }
    if (rc == 0) {
      rc = sb_addf(&line, &ln, &lc,
                   ", scope: !1, file: !1, line: %u, type: !%u, scopeLine: "
                   "%u, spFlags: DISPFlagDefinition, unit: !0)\n",
                   (unsigned)decl_line, subr, (unsigned)decl_line);
    }
    if (rc == 0) {
      rc = dbg_putf(dbg, "%s", line);
    }
    free(line);
    if (rc != 0) {
      dbg->enabled = 0;
      return;
    }

    /* Parameters and locals: DILocalVariable + llvm.dbg.declare. */
    dbg->fn_var_base[i] = dbg->n_vars;
    for (size_t li = 0; li < fn->n_locals; li++) {
      uint32_t vid = 0u;
      const LangIrLocal *loc = &fn->locals[li];
      uint32_t ty_id = loc->type < m->n_types
                           ? dbg_type_id(dbg, m, loc->type)
                           : 0u;
      if (ty_id != 0u && loc->name != NULL && loc->name[0] != '\0') {
        vid = dbg_next_id(dbg);
        if (vid == 0u) {
          dbg->enabled = 0;
          return;
        }
        char *vline = NULL;
        size_t vn = 0, vc = 0;
        int vrc = sb_addf(&vline, &vn, &vc,
                          "!%u = !DILocalVariable(name: ", vid);
        if (vrc == 0) {
          vrc = sb_put_md_string(&vline, &vn, &vc, loc->name);
        }
        if (vrc == 0 && li < fn->n_params) {
          vrc = sb_addf(&vline, &vn, &vc, ", arg: %zu", li + 1u);
        }
        if (vrc == 0) {
          uint32_t vline_no = 0u;
          uint32_t vcol_no = 0u;
          fn_local_pos(fn, li, &vline_no, &vcol_no);
          vrc = sb_addf(&vline, &vn, &vc,
                        ", scope: !%u, file: !1, line: %u, type: !%u)\n", sp,
                        (unsigned)vline_no, ty_id);
        }
        if (vrc == 0) {
          vrc = dbg_putf(dbg, "%s", vline);
        }
        free(vline);
        if (vrc != 0) {
          dbg->enabled = 0;
          return;
        }
      }
      if (dbg->n_vars == dbg->cap_vars) {
        size_t ncap = dbg->cap_vars == 0u ? 16u : dbg->cap_vars * 2u;
        uint32_t *grown =
            (uint32_t *)realloc(dbg->var_ids, ncap * sizeof(uint32_t));
        if (grown == NULL) {
          dbg->enabled = 0;
          return;
        }
        dbg->var_ids = grown;
        dbg->cap_vars = ncap;
      }
      dbg->var_ids[dbg->n_vars++] = vid;
      dbg->fn_var_count[i]++;
    }
  }
  dbg->loc_base = dbg->next_id;
}

static void dbg_info_free(DbgInfo *dbg) {
  if (dbg == NULL) {
    return;
  }
  free(dbg->locs);
  free(dbg->meta);
  free(dbg->type_root);
  free(dbg->type_size);
  free(dbg->type_align);
  free(dbg->fn_subprog);
  free(dbg->fn_typelist);
  free(dbg->fn_var_base);
  free(dbg->fn_var_count);
  free(dbg->var_ids);
  memset(dbg, 0, sizeof(*dbg));
  dbg->last_index = SIZE_MAX;
}

/* Return the metadata id of the DILocation for `(scope, line, col)`,
 * allocating a fresh id on first use. Returns 0 when debug info is disabled
 * or allocation fails (callers then emit no `!dbg` attachment). Column 0 is
 * kept as is: DWARF defines it as "unknown column". */
static uint32_t dbg_location_id(DbgInfo *dbg, uint32_t scope, uint32_t line,
                                uint32_t col) {
  if (dbg == NULL || !dbg->enabled) {
    return 0u;
  }
  if (line == 0u) {
    line = 1u;
    col = 0u;
  }
  if (dbg->last_index < dbg->n_locs) {
    const DbgLoc *l = &dbg->locs[dbg->last_index];
    if (l->scope == scope && l->line == line && l->col == col) {
      return l->id;
    }
  }
  for (size_t i = 0; i < dbg->n_locs; i++) {
    const DbgLoc *l = &dbg->locs[i];
    if (l->scope == scope && l->line == line && l->col == col) {
      dbg->last_index = i;
      return l->id;
    }
  }
  if (dbg->n_locs == dbg->cap_locs) {
    size_t cap = dbg->cap_locs == 0u ? 32u : dbg->cap_locs * 2u;
    if (cap > (size_t)UINT32_MAX / 2u) {
      return 0u;
    }
    DbgLoc *grown = (DbgLoc *)realloc(dbg->locs, cap * sizeof(DbgLoc));
    if (grown == NULL) {
      return 0u;
    }
    dbg->locs = grown;
    dbg->cap_locs = cap;
  }
  DbgLoc *slot = &dbg->locs[dbg->n_locs];
  slot->line = line;
  slot->col = col;
  slot->scope = scope;
  slot->id = (uint32_t)(dbg->loc_base + dbg->n_locs);
  dbg->last_index = dbg->n_locs;
  dbg->n_locs++;
  return slot->id;
}

/* Escape a string for inclusion in LLVM metadata `"..."` literals. */
static void emit_llvm_md_string(FILE *out, const char *text) {
  fputc('"', out);
  for (const char *p = text != NULL ? text : ""; *p != '\0'; p++) {
    unsigned char c = (unsigned char)*p;
    if (c == '"' || c == '\\') {
      fputc('\\', out);
      fputc((int)c, out);
    } else if (c < 0x20u || c >= 0x7fu) {
      fprintf(out, "\\%02X", (unsigned int)c);
    } else {
      fputc((int)c, out);
    }
  }
  fputc('"', out);
}

static uint32_t fn_decl_line_of(const LangIrFunction *fn) {
  uint32_t line = fn->decl_line;
  if (line == 0u) {
    line = 1u;
    for (size_t k = 0; k < fn->n_instrs; k++) {
      if (fn->instrs[k].line != 0u) {
        line = fn->instrs[k].line;
        break;
      }
    }
  }
  return line;
}

static void emit_debug_metadata(const LangIrModule *m, FILE *out,
                                const DbgInfo *dbg) {
  if (dbg == NULL || !dbg->enabled) {
    return;
  }
  char filebuf[512];
  char dirbuf[2048];
  const char *file = llvm_frame_leaf(m, filebuf, sizeof(filebuf));
  const char *dir = llvm_frame_dir(m, dirbuf, sizeof(dirbuf));
  fputs("!llvm.dbg.cu = !{!0}\n", out);
  fputs("!llvm.module.flags = !{!2, !3}\n\n", out);
  fputs("!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, "
        "producer: \"lang\", isOptimized: true, runtimeVersion: 0, "
        "emissionKind: FullDebug)\n",
        out);
  fputs("!1 = !DIFile(filename: ", out);
  emit_llvm_md_string(out, file);
  fputs(", directory: ", out);
  emit_llvm_md_string(out, dir);
  fputs(")\n", out);
  fputs("!2 = !{i32 7, !\"Dwarf Version\", i32 4}\n", out);
  fputs("!3 = !{i32 2, !\"Debug Info Version\", i32 3}\n", out);
  if (dbg->meta != NULL && dbg->meta_len > 0u) {
    (void)fwrite(dbg->meta, 1u, dbg->meta_len, out);
  }
  for (size_t i = 0; i < dbg->n_locs; i++) {
    const DbgLoc *l = &dbg->locs[i];
    fprintf(out,
            "!%u = !DILocation(line: %u, column: %u, scope: !%u)\n",
            l->id, (unsigned)l->line, (unsigned)l->col, (unsigned)l->scope);
  }
  fputc('\n', out);
}

static const char *llvm_frame_file(const LangIrModule *m, char *buf,
                                   size_t cap) {
  return llvm_frame_leaf(m, buf, cap);
}

static void emit_frame_data(const LangIrModule *m, FILE *out) {
  char filebuf[512];
  const char *file = llvm_frame_file(m, filebuf, sizeof(filebuf));
  for (size_t i = 0; i < m->n_funcs; i++) {
    const LangIrFunction *fn = &m->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    const char *fname = fn->name != NULL ? fn->name : "?";
    char nm[96];
    (void)snprintf(nm, sizeof(nm), "__lang_fname_%zu", i);
    emit_named_global_cstr(out, nm, (const unsigned char *)fname,
                           strlen(fname));
    (void)snprintf(nm, sizeof(nm), "__lang_ffile_%zu", i);
    emit_named_global_cstr(out, nm, (const unsigned char *)file,
                           strlen(file));
    uint32_t line = fn_decl_line_of(fn);
    uint32_t col = 1u;
    for (size_t k = 0; k < fn->n_instrs; k++) {
      if (fn->instrs[k].line == line && fn->instrs[k].col != 0u) {
        col = fn->instrs[k].col;
        break;
      }
    }
    fprintf(out,
            "@__lang_frame_%zu = private unnamed_addr constant "
            "{ ptr, ptr, ptr, i32, i32 } "
            "{ ptr @__lang_fname_%zu, ptr @__lang_ffile_%zu, ptr null, "
            "i32 %u, i32 %u }, align 8\n",
            i, i, i, (unsigned)line, (unsigned)col);
  }
  fputc('\n', out);
}

static void emit_cbytes(FILE *out, const uint8_t *b, size_t n) {
  fputs("c\"", out);
  for (size_t i = 0u; i < n; i++) {
    fprintf(out, "\\%02X", (unsigned)b[i]);
  }
  fputc('"', out);
}

static void llvm_put32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xffu);
  p[1] = (uint8_t)((v >> 8) & 0xffu);
  p[2] = (uint8_t)((v >> 16) & 0xffu);
  p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void llvm_put64(uint8_t *p, uint64_t v) {
  for (size_t i = 0u; i < 8u; i++) {
    p[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
  }
}

/* Runtime backtrace metadata table (`__lang_bt_meta`, flag 2 = symbol-only):
 * entries carry function start pointers + name/file/line/column; `size` is 0
 * so the runtime uses nearest-preceding-start symbolization while the
 * frame-pointer chain supplies unwinding (LLVM emits -fno-omit-frame-pointer). */
static void emit_bt_meta(const LangIrModule *m, FILE *out) {
  size_t n = 0u;
  for (size_t i = 0u; i < m->n_funcs; i++) {
    if (!m->funcs[i].is_extern) n++;
  }
  if (n == 0u) return;
  char filebuf[512];
  const char *file = llvm_frame_file(m, filebuf, sizeof(filebuf));
  size_t blob_cap = strlen(file) + 1u;
  for (size_t i = 0u; i < m->n_funcs; i++) {
    const LangIrFunction *fn = &m->funcs[i];
    if (fn->is_extern) continue;
    const char *name = fn->name != NULL ? fn->name : "?";
    blob_cap += strlen(name) + 1u;
  }
  uint8_t *blob = (uint8_t *)malloc(blob_cap);
  uint32_t *name_offs = (uint32_t *)calloc(n, sizeof(uint32_t));
  uint32_t *lines = (uint32_t *)calloc(n, sizeof(uint32_t));
  uint32_t *cols = (uint32_t *)calloc(n, sizeof(uint32_t));
  char *names_buf = (char *)malloc(n * 160u);
  if (blob == NULL || name_offs == NULL || lines == NULL ||
      cols == NULL || names_buf == NULL) {
    free(blob); free(name_offs); free(lines); free(cols); free(names_buf);
    return;
  }
  size_t blob_len = 0u;
  uint32_t file_off = (uint32_t)(32u + 48u * n + blob_len);
  memcpy(blob + blob_len, file, strlen(file) + 1u);
  blob_len += strlen(file) + 1u;
  size_t k = 0u;
  for (size_t i = 0u; i < m->n_funcs; i++) {
    const LangIrFunction *fn = &m->funcs[i];
    if (fn->is_extern) continue;
    const char *name = fn->name != NULL ? fn->name : "?";
    char *nm = names_buf + k * 160u;
    fn_symbol_name(fn, i, nm, 160u);
    name_offs[k] = (uint32_t)(32u + 48u * n + blob_len);
    memcpy(blob + blob_len, name, strlen(name) + 1u);
    blob_len += strlen(name) + 1u;
    uint32_t line = fn->decl_line;
    if (line == 0u) {
      line = 1u;
      for (size_t q = 0u; q < fn->n_instrs; q++) {
        if (fn->instrs[q].line != 0u) { line = fn->instrs[q].line; break; }
      }
    }
    uint32_t col = 1u;
    for (size_t q = 0u; q < fn->n_instrs; q++) {
      if (fn->instrs[q].line == line && fn->instrs[q].col != 0u) {
        col = fn->instrs[q].col;
        break;
      }
    }
    lines[k] = line;
    cols[k] = col;
    k++;
  }
  uint8_t hdr[32];
  memset(hdr, 0, sizeof(hdr));
  hdr[0] = 'L'; hdr[1] = 'B'; hdr[2] = 'T'; hdr[3] = '1';
  hdr[4] = 1u; hdr[5] = 0u; hdr[6] = 2u; hdr[7] = 0u; /* version 1, flags 2 */
  llvm_put32(hdr + 8, (uint32_t)n);
  llvm_put32(hdr + 12, 0u);
  llvm_put32(hdr + 16, 0u);
  llvm_put32(hdr + 20, 0u);
  llvm_put64(hdr + 24, (uint64_t)(32u + 48u * n + blob_len));
  fprintf(out, "%%__lang_bt_entry = type { ptr, [40 x i8] }\n");
  fprintf(out,
          "@__lang_bt_meta = weak global { [32 x i8], [%zu x %%__lang_bt_entry], "
          "[%zu x i8] } { [32 x i8] ",
          n, blob_len);
  emit_cbytes(out, hdr, sizeof(hdr));
  fprintf(out, ", [%zu x %%__lang_bt_entry] [\n", n);
  k = 0u;
  for (size_t i = 0u; i < m->n_funcs; i++) {
    const LangIrFunction *fn = &m->funcs[i];
    if (fn->is_extern) continue;
    char *nm = names_buf + k * 160u;
    uint8_t rest[40];
    memset(rest, 0, sizeof(rest));
    llvm_put64(rest + 0, 0u); /* size 0: nearest-start symbolization */
    llvm_put32(rest + 8, name_offs[k]);
    llvm_put32(rest + 12, file_off);
    llvm_put32(rest + 16, lines[k]);
    llvm_put32(rest + 20, cols[k]);
    fprintf(out, "  %%__lang_bt_entry { ptr @%s, [40 x i8] ", nm);
    emit_cbytes(out, rest, sizeof(rest));
    fprintf(out, " }%s\n", k + 1u < n ? "," : "");
    k++;
  }
  fprintf(out, "], [%zu x i8] ", blob_len);
  emit_cbytes(out, blob, blob_len);
  fprintf(out, " }, align 8\n\n");
  free(blob); free(name_offs); free(lines); free(cols); free(names_buf);
}

/* Append `, !dbg !<id>` to every non-empty line of a buffered function body
 * that falls inside the statement range of an instruction. Label lines and
 * separator blank lines live in the gaps between ranges and are untouched. */
static void write_body_with_dbg(FILE *out, const char *body, size_t len,
                                const size_t *r_start, const size_t *r_end,
                                const uint32_t *r_dbg, size_t n) {
  size_t pos = 0;
  size_t ri = 0;
  while (pos < len) {
    size_t eol = pos;
    while (eol < len && body[eol] != '\n') {
      eol++;
    }
    while (ri < n && r_end[ri] <= pos) {
      ri++;
    }
    uint32_t id = 0u;
    if (ri < n && r_start[ri] <= pos && pos < r_end[ri]) {
      id = r_dbg[ri];
    }
    size_t line_len = eol - pos;
    if (id != 0u && line_len > 0u) {
      (void)fwrite(body + pos, 1u, line_len, out);
      fprintf(out, ", !dbg !%u\n", (unsigned)id);
    } else if (eol < len) {
      (void)fwrite(body + pos, 1u, line_len + 1u, out);
    } else {
      (void)fwrite(body + pos, 1u, line_len, out);
    }
    pos = eol < len ? eol + 1u : eol;
  }
}

static int emit_function(const LangIrModule *m, const LangIrFunction *fn,
                         size_t fi, FILE *out, LangIrIssueList *issues,
                         DbgInfo *dbg) {
  FnInfo info;
  if (analyze_function(m, fn, &info, issues) != 0) {
    return 1;
  }
  size_t n = fn->n_instrs;
  uint32_t *label_pos = NULL;
  if (fn->n_labels > 0) {
    label_pos = (uint32_t *)malloc(fn->n_labels * sizeof(uint32_t));
    if (label_pos == NULL) {
      info_free(&info);
      (void)lang_ir_issue_add(issues, "E0000", fn->name, SIZE_MAX,
                              "out of memory in LLVM emitter");
      return 1;
    }
    for (uint32_t l = 0; l < fn->n_labels; l++) {
      label_pos[l] = LANG_IR_NO_INDEX;
    }
    for (size_t i = 0; i < n; i++) {
      if (fn->instrs[i].op == LIR_LABEL &&
          fn->instrs[i].a < fn->n_labels) {
        label_pos[fn->instrs[i].a] = (uint32_t)i;
      }
    }
  }
  EmitFn E;
  memset(&E, 0, sizeof(E));
  E.m = m;
  E.fn = fn;
  E.fi = fi;
  E.out = out;
  E.issues = issues;
  LangIrRangeProof rp;
  (void)lang_ir_range_proof_compute(m, fn, &rp);
  const uint8_t *pflags = rp.flags;

  char rb[128];
  char sym[160];
  type_text(m, fn->ret_type, rb, sizeof(rb));
  fn_symbol_name(fn, fi, sym, sizeof(sym));
  fprintf(out, "define %s @%s(", rb, sym);
  if (fn->n_params == 0) {
    fputs(")", out);
  } else {
    for (size_t p = 0; p < fn->n_params; p++) {
      char pb[128];
      type_text(m, fn->param_types[p], pb, sizeof(pb));
      if (p > 0) {
        fputs(", ", out);
      }
      fprintf(out, "%s %%a%zu", pb, p);
    }
    fputs(")", out);
  }
  int use_dbg = dbg != NULL && dbg->enabled;
  uint32_t fn_scope = use_dbg ? dbg_subprogram_id(dbg, fi) : 0u;
  uint32_t *value_vars = use_dbg ? dbg_value_vars(dbg, m, fn, fi) : NULL;
  if (use_dbg) {
    fprintf(out, " !dbg !%u", (unsigned)fn_scope);
  }
  fputs(" {\n", out);
  fputs("entry:\n", out);
  for (size_t i = 0; i < fn->n_locals; i++) {
    char tb[128];
    type_text(m, fn->locals[i].type, tb, sizeof(tb));
    fprintf(out, "  %%l%zu = alloca %s\n", i, tb);
  }
  for (size_t i = 0; i < info.n_slots; i++) {
    char tb[128];
    char slot[64];
    type_text(m, info.slots[i].type, tb, sizeof(tb));
    slot_ref(slot, sizeof(slot), info.slots[i].depth, info.slots[i].type);
    fprintf(out, "  %s = alloca %s\n", slot, tb);
  }
  for (size_t i = 0; i < fn->n_locals; i++) {
    char tb[128];
    type_text(m, fn->locals[i].type, tb, sizeof(tb));
    fprintf(out, "  store %s zeroinitializer, ptr %%l%zu\n", tb, i);
  }
  for (size_t i = 0; i < info.n_slots; i++) {
    char tb[128];
    char slot[64];
    type_text(m, info.slots[i].type, tb, sizeof(tb));
    slot_ref(slot, sizeof(slot), info.slots[i].depth, info.slots[i].type);
    fprintf(out, "  store %s zeroinitializer, ptr %s\n", tb, slot);
  }
  for (size_t p = 0; p < fn->n_params; p++) {
    char tb[128];
    type_text(m, fn->param_types[p], tb, sizeof(tb));
    fprintf(out, "  store %s %%a%zu, ptr %%l%zu\n", tb, p, p);
  }
  if (use_dbg && dbg->var_ids != NULL && fn->n_locals > 0u) {
    size_t vbase = dbg->fn_var_base[fi];
    for (size_t li = 0; li < fn->n_locals; li++) {
      uint32_t vid = dbg->var_ids[vbase + li];
      if (vid == 0u) {
        continue;
      }
      uint32_t vline = 0u;
      uint32_t vcol = 0u;
      fn_local_pos(fn, li, &vline, &vcol);
      uint32_t decl_loc = dbg_location_id(dbg, fn_scope, vline, vcol);
      if (decl_loc == 0u) {
        /* LLVM rejects debug intrinsics without a location. */
        continue;
      }
      fprintf(out,
              "  call void @llvm.dbg.declare(metadata ptr %%l%zu, "
              "metadata !%u, metadata !DIExpression()), !dbg !%u\n",
              li, vid, decl_loc);
      if (li < fn->n_params && value_vars != NULL && value_vars[li] != 0u) {
        char tb[128];
        type_text(m, fn->param_types[li], tb, sizeof(tb));
        fprintf(out,
                "  call void @llvm.dbg.value(metadata %s %%a%zu, "
                "metadata !%u, metadata !DIExpression()), !dbg !%u\n",
                tb, li, vid, decl_loc);
      }
    }
  }
  fprintf(out, "  call void @lang_rt_frame_push(ptr @__lang_frame_%zu)\n",
          fi);
  if (n > 0) {
    fputs("  br label %bb0\n", out);
  } else {
    fputs("  br label %bb.default\n", out);
  }
  fputc('\n', out);

  /* With debug info enabled, instruction statements are buffered per
   * function so each complete statement line can carry its own DILocation. */
  FILE *fn_out = out;
  FILE *bout = NULL;
  char *body = NULL;
  size_t body_len = 0u;
  size_t *range_start = NULL;
  size_t *range_end = NULL;
  uint32_t *range_dbg = NULL;
  if (use_dbg && n > 0u) {
    bout = open_memstream(&body, &body_len);
    if (bout != NULL) {
      range_start = (size_t *)calloc(n, sizeof(size_t));
      range_end = (size_t *)calloc(n, sizeof(size_t));
      range_dbg = (uint32_t *)calloc(n, sizeof(uint32_t));
      if (range_start == NULL || range_end == NULL || range_dbg == NULL) {
        (void)fclose(bout);
        free(body);
        body = NULL;
        free(range_start);
        free(range_end);
        free(range_dbg);
        range_start = NULL;
        range_end = NULL;
        range_dbg = NULL;
        bout = NULL;
      } else {
        out = bout;
        E.out = bout;
      }
    }
  }

  /* Instructions synthesized without a source position inherit the previous
   * position within the same straight-line region; at region starts they fall
   * back to the declaration line with an unknown column. */
  uint32_t region_line = 0u;
  uint32_t region_col = 0u;
  for (size_t pos = 0; pos < n && E.failed == 0; pos++) {
    if (info.depth_before[pos] == SIZE_MAX) {
      region_line = 0u;
      region_col = 0u;
      continue;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    if (in->op == LIR_LABEL) {
      region_line = 0u;
      region_col = 0u;
    }
    if (in->line != 0u) {
      region_line = in->line;
      region_col = in->col;
    }
    uint32_t dbg_id = 0u;
    if (bout != NULL) {
      dbg_id = dbg_location_id(
          dbg, fn_scope,
          region_line != 0u ? region_line : fn_decl_line_of(fn), region_col);
    }
    size_t d = info.depth_before[pos];
    uint32_t top1 = info.top1[pos];
    uint32_t top2 = info.top2[pos];
    int pops = op_pops(m, in);
    int has_res = op_has_result(in);
    uint32_t rtype = has_res ? result_type(m, in, top1) : LIR_T_VOID;
    size_t rdepth = d;
    if ((size_t)pops <= d) {
      rdepth = d - (size_t)pops;
    } else {
      rdepth = 0;
    }
    if (has_res) {
      rdepth++;
    }
    char resslot[64];
    resslot[0] = '\0';
    if (has_res) {
      slot_ref(resslot, sizeof(resslot), rdepth, rtype);
    }
    fprintf(out, "bb%zu:\n", pos);
    if (bout != NULL) {
      (void)fflush(bout);
      range_start[pos] = body_len;
    }
    int terminated = 0;
    switch (in->op) {
      case LIR_NOP:
      case LIR_LABEL:
        break;
      case LIR_PUSH_I32: {
        int32_t v = (int32_t)(uint32_t)(uint64_t)in->i64;
        fprintf(out, "  store i32 %d, ptr %s\n", (int)v, resslot);
        break;
      }
      case LIR_PUSH_I64:
        fprintf(out, "  store i64 %lld, ptr %s\n",
                (long long)in->i64, resslot);
        break;
      case LIR_PUSH_U32: {
        uint32_t v = (uint32_t)in->u64;
        fprintf(out, "  store i32 %u, ptr %s\n", (unsigned)v, resslot);
        break;
      }
      case LIR_PUSH_U64:
        fprintf(out, "  store i64 %llu, ptr %s\n",
                (unsigned long long)in->u64, resslot);
        break;
      case LIR_PUSH_BOOL:
        fprintf(out, "  store i1 %d, ptr %s\n",
                in->u64 != 0 ? 1 : 0, resslot);
        break;
      case LIR_PUSH_F64: {
        uint64_t bits = 0;
        memcpy(&bits, &in->f64, sizeof(bits));
        fprintf(out, "  store double 0x%016llX, ptr %s\n",
                (unsigned long long)bits, resslot);
        break;
      }
      case LIR_PUSH_STR: {
        size_t slen = 0;
        if (in->a < m->n_strings) {
          slen = m->strings[in->a].len;
        }
        char p0[32];
        char p1[32];
        char p2[32];
        new_temp(&E, p0, sizeof(p0));
        new_temp(&E, p1, sizeof(p1));
        new_temp(&E, p2, sizeof(p2));
        fprintf(out,
                "  %s = getelementptr inbounds [%zu x i8], ptr "
                "@lang.str.%u, i64 0, i64 0\n",
                p0, slen + 1u, (unsigned)in->a);
        fprintf(out, "  %s = insertvalue %%lang.str undef, ptr %s, 0\n",
                p1, p0);
        fprintf(out, "  %s = insertvalue %%lang.str %s, i64 %zu, 1\n",
                p2, p1, slen);
        fprintf(out, "  store %%lang.str %s, ptr %s\n", p2, resslot);
        break;
      }
      case LIR_FN_ADDR: {
        if (in->a >= m->n_funcs) {
          E.failed = 1;
          (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                  "function index out of range");
          break;
        }
        char fsym[160];
        char p[32];
        fn_symbol_name(&m->funcs[in->a], in->a, fsym, sizeof(fsym));
        new_temp(&E, p, sizeof(p));
        fprintf(out, "  %s = ptrtoint ptr @%s to i64\n", p, fsym);
        emit_store_slot(&E, rdepth, rtype, p);
        break;
      }
      case LIR_LOAD_LOCAL: {
        char tb[128];
        char v[32];
        type_text(m, in->type, tb, sizeof(tb));
        new_temp(&E, v, sizeof(v));
        fprintf(out, "  %s = load %s, ptr %%l%u\n", v, tb,
                (unsigned)in->a);
        emit_store_slot(&E, rdepth, rtype, v);
        break;
      }
      case LIR_STORE_LOCAL: {
        char v[32];
        char tb[128];
        emit_load_slot(&E, d, in->type, v, sizeof(v));
        type_text(m, in->type, tb, sizeof(tb));
        fprintf(out, "  store %s %s, ptr %%l%u\n", tb, v,
                (unsigned)in->a);
        /* The `!dbg` attachment is appended by write_body_with_dbg. */
        if (dbg_id != 0u && value_vars != NULL &&
            (size_t)in->a < fn->n_locals && value_vars[in->a] != 0u &&
            in->type == fn->locals[in->a].type) {
          fprintf(out,
                  "  call void @llvm.dbg.value(metadata %s %s, "
                  "metadata !%u, metadata !DIExpression())\n",
                  tb, v, (unsigned)value_vars[in->a]);
        }
        break;
      }
      case LIR_LOAD_GLOBAL: {
        char gname[160];
        char tb[128];
        char v[32];
        global_symbol_name(&m->globals[in->a], in->a, gname,
                           sizeof(gname));
        type_text(m, in->type, tb, sizeof(tb));
        new_temp(&E, v, sizeof(v));
        fprintf(out, "  %s = load %s, ptr @%s\n", v, tb, gname);
        emit_store_slot(&E, rdepth, rtype, v);
        break;
      }
      case LIR_STORE_GLOBAL: {
        char gname[160];
        char v[32];
        char tb[128];
        global_symbol_name(&m->globals[in->a], in->a, gname,
                           sizeof(gname));
        emit_load_slot(&E, d, in->type, v, sizeof(v));
        type_text(m, in->type, tb, sizeof(tb));
        fprintf(out, "  store %s %s, ptr @%s\n", tb, v, gname);
        break;
      }
      case LIR_ARRAY_NEW: {
        const LangIrType *t = &m->types[in->type];
        char arrty[128];
        char elemty[128];
        type_text(m, in->type, arrty, sizeof(arrty));
        array_elem_type_text(m, t, elemty, sizeof(elemty));
        uint32_t count = in->a;
        if (count == 0) {
          fprintf(out, "  store %s zeroinitializer, ptr %s\n", arrty,
                  resslot);
        } else {
          char cur[32];
          for (uint32_t k = 0; k < count; k++) {
            char ev[32];
            char sv[32];
            emit_load_slot(&E, d - (size_t)count + 1u + (size_t)k,
                           t->elem, ev, sizeof(ev));
            llvm_coerce_to_storage(&E, t->elem, t->compact_elem_width, ev,
                                   sv, sizeof(sv));
            char next[32];
            new_temp(&E, next, sizeof(next));
            if (k == 0) {
              fprintf(out,
                      "  %s = insertvalue %s zeroinitializer, %s %s, 0, "
                      "0\n",
                      next, arrty, elemty, sv);
            } else {
              fprintf(out,
                      "  %s = insertvalue %s %s, %s %s, 0, %u\n", next,
                      arrty, cur, elemty, sv, (unsigned)k);
            }
            snprintf(cur, sizeof(cur), "%s", next);
          }
          fprintf(out, "  store %s %s, ptr %s\n", arrty, cur, resslot);
        }
        break;
      }
      case LIR_ARRAY_GET: {
        const LangIrType *t = &m->types[in->type];
        char elemty[128];
        char arrty[128];
        char arrslot[64];
        array_elem_type_text(m, t, elemty, sizeof(elemty));
        type_text(m, in->type, arrty, sizeof(arrty));
        slot_ref(arrslot, sizeof(arrslot), d - 1u, in->type);
        char idx[32];
        emit_index_i64(&E, d, top1, idx, sizeof(idx));
        long long alen = (long long)(t->len < 0 ? 0 : t->len);
        if (pflags == NULL ||
            (pflags[pos] & LANG_IR_PROOF_INDEX_BOUNDS) == 0u) {
          fprintf(out, "  call void @lang_rt_bounds(i64 %s, i64 %lld)\n",
                  idx, alen);
        }
        char gep[32];
        new_temp(&E, gep, sizeof(gep));
        fprintf(out,
                "  %s = getelementptr %s, ptr %s, i32 0, i32 0, i64 %s\n",
                gep, arrty, arrslot, idx);
        char val[32];
        char canon[32];
        new_temp(&E, val, sizeof(val));
        fprintf(out, "  %s = load %s, ptr %s\n", val, elemty, gep);
        llvm_coerce_from_storage(&E, t->elem, t->compact_elem_width, val,
                                 canon, sizeof(canon));
        emit_store_slot(&E, rdepth, rtype, canon);
        break;
      }
      case LIR_ARRAY_SET: {
        const LangIrType *t = &m->types[in->type];
        char arrslot[64];
        char valslot_ty[128];
        type_text(m, in->type, valslot_ty, sizeof(valslot_ty));
        slot_ref(arrslot, sizeof(arrslot), d - 2u, in->type);
        char idx[32];
        emit_index_i64(&E, d - 1u, top2, idx, sizeof(idx));
        long long alen = (long long)(t->len < 0 ? 0 : t->len);
        if (pflags == NULL ||
            (pflags[pos] & LANG_IR_PROOF_INDEX_BOUNDS) == 0u) {
          fprintf(out, "  call void @lang_rt_bounds(i64 %s, i64 %lld)\n",
                  idx, alen);
        }
        char val[32];
        char sv[32];
        emit_load_slot(&E, d, top1, val, sizeof(val));
        llvm_coerce_to_storage(&E, t->elem, t->compact_elem_width, val, sv,
                               sizeof(sv));
        char gep[32];
        new_temp(&E, gep, sizeof(gep));
        fprintf(out,
                "  %s = getelementptr %s, ptr %s, i32 0, i32 0, i64 %s\n",
                gep, valslot_ty, arrslot, idx);
        char elemty[128];
        array_elem_type_text(m, t, elemty, sizeof(elemty));
        fprintf(out, "  store %s %s, ptr %s\n", elemty, sv, gep);
        break;
      }
      case LIR_STRUCT_NEW: {
        const LangIrType *t = &m->types[in->type];
        char sty[128];
        type_text(m, in->type, sty, sizeof(sty));
        uint32_t count = in->a;
        if (count == 0) {
          fprintf(out, "  store %s zeroinitializer, ptr %s\n", sty,
                  resslot);
        } else {
          char cur[32];
          for (uint32_t k = 0; k < count; k++) {
            uint32_t ft = t->fields[k].type;
            char fty[128];
            char fv[32];
            char sv[32];
            struct_field_type_text(m, &t->fields[k], fty, sizeof(fty));
            emit_load_slot(&E, d - (size_t)count + 1u + (size_t)k, ft,
                           fv, sizeof(fv));
            llvm_coerce_to_storage(&E, ft, t->fields[k].compact_width, fv,
                                   sv, sizeof(sv));
            char next[32];
            new_temp(&E, next, sizeof(next));
            if (k == 0) {
              fprintf(out,
                      "  %s = insertvalue %s zeroinitializer, %s %s, 0\n",
                      next, sty, fty, sv);
            } else {
              fprintf(out, "  %s = insertvalue %s %s, %s %s, %u\n", next,
                      sty, cur, fty, sv, (unsigned)k);
            }
            snprintf(cur, sizeof(cur), "%s", next);
          }
          fprintf(out, "  store %s %s, ptr %s\n", sty, cur, resslot);
        }
        break;
      }
      case LIR_STRUCT_GET: {
        const LangIrType *t = &m->types[in->type];
        char sty[128];
        char fty[128];
        char sty_slot[64];
        char agg[32];
        char val[32];
        char canon[32];
        type_text(m, in->type, sty, sizeof(sty));
        struct_field_type_text(m, &t->fields[in->a], fty, sizeof(fty));
        slot_ref(sty_slot, sizeof(sty_slot), d, in->type);
        new_temp(&E, agg, sizeof(agg));
        fprintf(out, "  %s = load %s, ptr %s\n", agg, sty, sty_slot);
        new_temp(&E, val, sizeof(val));
        fprintf(out, "  %s = extractvalue %s %s, %u\n", val, sty, agg,
                (unsigned)in->a);
        llvm_coerce_from_storage(&E, t->fields[in->a].type,
                                 t->fields[in->a].compact_width, val, canon,
                                 sizeof(canon));
        emit_store_slot(&E, rdepth, rtype, canon);
        break;
      }
      case LIR_STRUCT_SET: {
        const LangIrType *t = &m->types[in->type];
        char sty[128];
        char fty[128];
        char sty_slot[64];
        char agg[32];
        char val[32];
        char sv[32];
        char updated[32];
        type_text(m, in->type, sty, sizeof(sty));
        struct_field_type_text(m, &t->fields[in->a], fty, sizeof(fty));
        slot_ref(sty_slot, sizeof(sty_slot), d - 1u, in->type);
        new_temp(&E, agg, sizeof(agg));
        fprintf(out, "  %s = load %s, ptr %s\n", agg, sty, sty_slot);
        emit_load_slot(&E, d, t->fields[in->a].type, val, sizeof(val));
        llvm_coerce_to_storage(&E, t->fields[in->a].type,
                               t->fields[in->a].compact_width, val, sv,
                               sizeof(sv));
        new_temp(&E, updated, sizeof(updated));
        fprintf(out, "  %s = insertvalue %s %s, %s %s, %u\n", updated,
                sty, agg, fty, sv, (unsigned)in->a);
        fprintf(out, "  store %s %s, ptr %s\n", sty, updated, sty_slot);
        break;
      }
      case LIR_BOX_NEW: {
        char ty[128];
        type_text(m, in->type, ty, sizeof(ty));
        char val[32];
        emit_load_slot(&E, d, in->type, val, sizeof(val));
        char szp[32];
        new_temp(&E, szp, sizeof(szp));
        fprintf(out, "  %s = getelementptr %s, ptr null, i32 1\n", szp,
                ty);
        char sz0[32];
        new_temp(&E, sz0, sizeof(sz0));
        fprintf(out, "  %s = ptrtoint ptr %s to i64\n", sz0, szp);
        char sz[32];
        new_temp(&E, sz, sizeof(sz));
        fprintf(out, "  %s = add i64 %s, 16\n", sz, sz0);
        char raw[32];
        new_temp(&E, raw, sizeof(raw));
        fprintf(out, "  %s = call ptr @lang_rt_alloc(i64 %s)\n", raw, sz);
        fprintf(out, "  store i64 5498704127461382193, ptr %s, align 8\n",
                raw);
        char payload[32];
        new_temp(&E, payload, sizeof(payload));
        fprintf(out, "  %s = getelementptr i8, ptr %s, i64 16\n", payload,
                raw);
        fprintf(out, "  store %s %s, ptr %s\n", ty, val, payload);
        char handle[32];
        new_temp(&E, handle, sizeof(handle));
        fprintf(out, "  %s = ptrtoint ptr %s to i64\n", handle, payload);
        emit_store_slot(&E, rdepth, LIR_T_I64, handle);
        break;
      }
      case LIR_BOX_GET: {
        char handle[32];
        emit_load_slot(&E, d, LIR_T_I64, handle, sizeof(handle));
        char raw[32];
        new_temp(&E, raw, sizeof(raw));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", raw, handle);
        char ty[128];
        type_text(m, in->type, ty, sizeof(ty));
        char val[32];
        new_temp(&E, val, sizeof(val));
        fprintf(out, "  %s = load %s, ptr %s\n", val, ty, raw);
        emit_store_slot(&E, rdepth, in->type, val);
        break;
      }
      case LIR_BOX_SET: {
        char handle[32];
        emit_load_slot(&E, d - 1u, LIR_T_I64, handle, sizeof(handle));
        char val[32];
        emit_load_slot(&E, d, in->type, val, sizeof(val));
        char raw[32];
        new_temp(&E, raw, sizeof(raw));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", raw, handle);
        char ty[128];
        type_text(m, in->type, ty, sizeof(ty));
        fprintf(out, "  store %s %s, ptr %s\n", ty, val, raw);
        emit_store_slot(&E, rdepth, LIR_T_I64, handle);
        break;
      }
      case LIR_BOX_FREE: {
        char handle[32];
        emit_load_slot(&E, d, LIR_T_I64, handle, sizeof(handle));
        fprintf(out, "  call void @__lang_llvm_box_free(i64 %s)\n", handle);
        break;
      }
      case LIR_LADDR_LOCAL: {
        char r[32];
        new_temp(&E, r, sizeof(r));
        fprintf(out, "  %s = ptrtoint ptr %%l%u to i64\n", r,
                (unsigned)in->a);
        emit_store_slot(&E, rdepth, LIR_T_I64, r);
        break;
      }
      case LIR_LADDR_GLOBAL: {
        char gname[160];
        char r[32];
        global_symbol_name(&m->globals[in->a], in->a, gname,
                           sizeof(gname));
        new_temp(&E, r, sizeof(r));
        fprintf(out, "  %s = ptrtoint ptr @%s to i64\n", r, gname);
        emit_store_slot(&E, rdepth, LIR_T_I64, r);
        break;
      }
      case LIR_LFIELD_ADDR: {
        char sty[128];
        type_text(m, in->type, sty, sizeof(sty));
        char pin[32];
        emit_load_slot(&E, d, LIR_T_I64, pin, sizeof(pin));
        char bp[32];
        new_temp(&E, bp, sizeof(bp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", bp, pin);
        char fp[32];
        new_temp(&E, fp, sizeof(fp));
        fprintf(out, "  %s = getelementptr %s, ptr %s, i32 0, i32 %u\n",
                fp, sty, bp, (unsigned)in->a);
        char r[32];
        new_temp(&E, r, sizeof(r));
        fprintf(out, "  %s = ptrtoint ptr %s to i64\n", r, fp);
        emit_store_slot(&E, rdepth, LIR_T_I64, r);
        break;
      }
      case LIR_LARRAY_ADDR: {
        const LangIrType *t = &m->types[in->type];
        char arrty[128];
        type_text(m, in->type, arrty, sizeof(arrty));
        char idx[32];
        emit_index_i64(&E, d, top1, idx, sizeof(idx));
        char pin[32];
        emit_load_slot(&E, d - 1u, LIR_T_I64, pin, sizeof(pin));
        long long alen = (long long)(t->len < 0 ? 0 : t->len);
        if (pflags == NULL ||
            (pflags[pos] & LANG_IR_PROOF_INDEX_BOUNDS) == 0u) {
          fprintf(out, "  call void @lang_rt_bounds(i64 %s, i64 %lld)\n",
                  idx, alen);
        }
        char bp[32];
        new_temp(&E, bp, sizeof(bp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", bp, pin);
        char gp[32];
        new_temp(&E, gp, sizeof(gp));
        fprintf(out,
                "  %s = getelementptr %s, ptr %s, i32 0, i32 0, i64 %s\n",
                gp, arrty, bp, idx);
        char r[32];
        new_temp(&E, r, sizeof(r));
        fprintf(out, "  %s = ptrtoint ptr %s to i64\n", r, gp);
        emit_store_slot(&E, rdepth, LIR_T_I64, r);
        break;
      }
      case LIR_PTR_LOAD: {
        char vy[128];
        type_text(m, in->type, vy, sizeof(vy));
        char pin[32];
        emit_load_slot(&E, d, LIR_T_I64, pin, sizeof(pin));
        fprintf(out, "  call void @__lang_llvm_null_check(i64 %s)\n", pin);
        char pp[32];
        new_temp(&E, pp, sizeof(pp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", pp, pin);
        char v[32];
        new_temp(&E, v, sizeof(v));
        fprintf(out, "  %s = load %s, ptr %s\n", v, vy, pp);
        emit_store_slot(&E, rdepth, in->type, v);
        break;
      }
      case LIR_PTR_STORE: {
        char vy[128];
        type_text(m, in->type, vy, sizeof(vy));
        char val[32];
        emit_load_slot(&E, d, in->type, val, sizeof(val));
        char pin[32];
        emit_load_slot(&E, d - 1u, LIR_T_I64, pin, sizeof(pin));
        fprintf(out, "  call void @__lang_llvm_null_check(i64 %s)\n", pin);
        char pp[32];
        new_temp(&E, pp, sizeof(pp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", pp, pin);
        fprintf(out, "  store %s %s, ptr %s\n", vy, val, pp);
        emit_store_slot(&E, rdepth, in->type, val);
        break;
      }
      case LIR_VIEW_NEW: {
        char target[32];
        emit_load_slot(&E, d, LIR_T_I64, target, sizeof(target));
        char owner[32];
        emit_load_slot(&E, d - 1u, LIR_T_I64, owner, sizeof(owner));
        char h[32];
        new_temp(&E, h, sizeof(h));
        fprintf(out,
                "  %s = call i64 @__lang_llvm_view_new(i64 %s, i64 %s, "
                "i64 %llu, i64 %llu, i64 %llu)\n",
                h, target, owner, (unsigned long long)in->a,
                (unsigned long long)in->b, (unsigned long long)in->u64);
        emit_store_slot(&E, rdepth, LIR_T_I64, h);
        break;
      }
      case LIR_VIEW_GET: {
        char vy[128];
        type_text(m, in->type, vy, sizeof(vy));
        char h[32];
        emit_load_slot(&E, d, LIR_T_I64, h, sizeof(h));
        char sp[32], spi[32];
        new_temp(&E, sp, sizeof(sp));
        new_temp(&E, spi, sizeof(spi));
        fprintf(out, "  %s = call ptr @llvm.stacksave()\n", sp);
        fprintf(out, "  %s = ptrtoint ptr %s to i64\n", spi, sp);
        fprintf(out,
                "  call void @__lang_llvm_view_check(i64 %s, i64 0, i64 %s)\n",
                h, spi);
        char hp[32];
        new_temp(&E, hp, sizeof(hp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", hp, h);
        char tp[32];
        new_temp(&E, tp, sizeof(tp));
        fprintf(out, "  %s = load i64, ptr %s\n", tp, hp);
        char pp[32];
        new_temp(&E, pp, sizeof(pp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", pp, tp);
        char v[32];
        new_temp(&E, v, sizeof(v));
        fprintf(out, "  %s = load %s, ptr %s\n", v, vy, pp);
        emit_store_slot(&E, rdepth, in->type, v);
        break;
      }
      case LIR_VIEW_SET: {
        char vy[128];
        type_text(m, in->type, vy, sizeof(vy));
        char val[32];
        emit_load_slot(&E, d, in->type, val, sizeof(val));
        char h[32];
        emit_load_slot(&E, d - 1u, LIR_T_I64, h, sizeof(h));
        char sp[32], spi[32];
        new_temp(&E, sp, sizeof(sp));
        new_temp(&E, spi, sizeof(spi));
        fprintf(out, "  %s = call ptr @llvm.stacksave()\n", sp);
        fprintf(out, "  %s = ptrtoint ptr %s to i64\n", spi, sp);
        fprintf(out,
                "  call void @__lang_llvm_view_check(i64 %s, i64 1, i64 %s)\n",
                h, spi);
        char hp[32];
        new_temp(&E, hp, sizeof(hp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", hp, h);
        char tp[32];
        new_temp(&E, tp, sizeof(tp));
        fprintf(out, "  %s = load i64, ptr %s\n", tp, hp);
        char pp[32];
        new_temp(&E, pp, sizeof(pp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", pp, tp);
        fprintf(out, "  store %s %s, ptr %s\n", vy, val, pp);
        emit_store_slot(&E, rdepth, in->type, val);
        break;
      }
      case LIR_VIEW_TARGET: {
        char h[32];
        emit_load_slot(&E, d, LIR_T_I64, h, sizeof(h));
        char sp[32], spi[32];
        new_temp(&E, sp, sizeof(sp));
        new_temp(&E, spi, sizeof(spi));
        fprintf(out, "  %s = call ptr @llvm.stacksave()\n", sp);
        fprintf(out, "  %s = ptrtoint ptr %s to i64\n", spi, sp);
        fprintf(out,
                "  call void @__lang_llvm_view_check(i64 %s, i64 %llu, "
                "i64 %s)\n",
                h, (unsigned long long)(in->a != 0u ? 1u : 0u), spi);
        char hp[32];
        new_temp(&E, hp, sizeof(hp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", hp, h);
        char tp[32];
        new_temp(&E, tp, sizeof(tp));
        fprintf(out, "  %s = load i64, ptr %s\n", tp, hp);
        emit_store_slot(&E, rdepth, LIR_T_I64, tp);
        break;
      }
      case LIR_VIEW_INDEX_ADDR:
      case LIR_VIEW_INDEX_GET:
      case LIR_VIEW_INDEX_SET: {
        size_t hslot = d - 1u;
        size_t islot = d;
        if (in->op == LIR_VIEW_INDEX_SET) {
          hslot = d - 2u;
          islot = d - 1u;
        }
        char ety[128];
        type_text(m, in->type, ety, sizeof(ety));
        char h[32];
        emit_load_slot(&E, hslot, LIR_T_I64, h, sizeof(h));
        char sp[32], spi[32];
        new_temp(&E, sp, sizeof(sp));
        new_temp(&E, spi, sizeof(spi));
        fprintf(out, "  %s = call ptr @llvm.stacksave()\n", sp);
        fprintf(out, "  %s = ptrtoint ptr %s to i64\n", spi, sp);
        int need_mut = in->op == LIR_VIEW_INDEX_SET ||
                       (in->op == LIR_VIEW_INDEX_ADDR && in->a != 0u);
        fprintf(out,
                "  call void @__lang_llvm_view_check(i64 %s, i64 %d, i64 %s)\n",
                h, need_mut ? 1 : 0, spi);
        char hp[32];
        new_temp(&E, hp, sizeof(hp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", hp, h);
        char tptr[32];
        new_temp(&E, tptr, sizeof(tptr));
        fprintf(out, "  %s = load i64, ptr %s\n", tptr, hp);
        char lptr[32];
        new_temp(&E, lptr, sizeof(lptr));
        fprintf(out, "  %s = getelementptr i64, ptr %s, i64 1\n", lptr,
                hp);
        char len[32];
        new_temp(&E, len, sizeof(len));
        fprintf(out, "  %s = load i64, ptr %s\n", len, lptr);
        char idx[32];
        emit_index_i64(&E, islot, in->op == LIR_VIEW_INDEX_SET
                                          ? top2
                                          : top1,
                       idx, sizeof(idx));
        fprintf(out, "  call void @lang_rt_bounds(i64 %s, i64 %s)\n", idx,
                len);
        char bp[32];
        new_temp(&E, bp, sizeof(bp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", bp, tptr);
        char ep[32];
        new_temp(&E, ep, sizeof(ep));
        fprintf(out, "  %s = getelementptr %s, ptr %s, i64 %s\n", ep, ety,
                bp, idx);
        if (in->op == LIR_VIEW_INDEX_ADDR) {
          char r[32];
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = ptrtoint ptr %s to i64\n", r, ep);
          emit_store_slot(&E, rdepth, LIR_T_I64, r);
        } else if (in->op == LIR_VIEW_INDEX_GET) {
          char v[32];
          new_temp(&E, v, sizeof(v));
          fprintf(out, "  %s = load %s, ptr %s\n", v, ety, ep);
          emit_store_slot(&E, rdepth, in->type, v);
        } else {
          char val[32];
          emit_load_slot(&E, d, in->type, val, sizeof(val));
          fprintf(out, "  store %s %s, ptr %s\n", ety, val, ep);
          emit_store_slot(&E, rdepth, in->type, val);
        }
        break;
      }
      case LIR_ENUM_NEW: {
        const LangIrType *t = &m->types[in->type];
        char ety[128];
        type_text(m, in->type, ety, sizeof(ety));
        uint32_t variant = in->a;
        uint32_t count = in->b;
        int packing = lang_ir_enum_packing(m, in->type);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          char cur[32];
          int pv_idx = lang_ir_enum_niche_payload(m, in->type);
          if ((int)variant == pv_idx && count >= 1u) {
            const LangIrVariant *v = &t->variants[variant];
            char pv[32];
            emit_load_slot(&E, d - (size_t)count + 1u, v->payload_types[0],
                           pv, sizeof(pv));
            new_temp(&E, cur, sizeof(cur));
            fprintf(out, "  %s = or i64 %s, 0\n", cur, pv);
          } else {
            new_temp(&E, cur, sizeof(cur));
            fprintf(out, "  %s = or i64 0, 0\n", cur);
          }
          fprintf(out, "  store %s %s, ptr %s\n", ety, cur, resslot);
          break;
        }
        if (packing != LANG_IR_ENUM_PACK_NONE) {
          char cur[32];
          unsigned tshift = lang_ir_enum_tag_shift(m, in->type);
          uint64_t base = tshift >= 64u
                              ? 0u
                              : ((uint64_t)variant << tshift);
          new_temp(&E, cur, sizeof(cur));
          fprintf(out, "  %s = or i64 0, %llu\n", cur,
                  (unsigned long long)base);
          if (variant < t->n_variants) {
            const LangIrVariant *v = &t->variants[variant];
            for (uint32_t k = 0; k < count && k < v->n_payload; k++) {
              uint32_t pt = v->payload_types[k];
              unsigned pshift = lang_ir_enum_payload_shift(m, in->type,
                                                           variant, k);
              unsigned pbits = lang_ir_enum_payload_width(m, in->type,
                                                          variant, k);
              if (pbits == 0u) {
                pbits = 32u;
              }
              char pv[32];
              emit_load_slot(&E, d - (size_t)count + 1u + (size_t)k, pt,
                             pv, sizeof(pv));
              char wide[32];
              if (pt == LIR_T_I64 || pt == LIR_T_U64) {
                snprintf(wide, sizeof(wide), "%s", pv);
              } else {
                new_temp(&E, wide, sizeof(wide));
                if (pt == LIR_T_BOOL) {
                  fprintf(out, "  %s = zext i1 %s to i64\n", wide, pv);
                } else {
                  fprintf(out, "  %s = zext i32 %s to i64\n", wide, pv);
                }
              }
              if (pbits < 64u) {
                char masked[32];
                uint64_t mask = (UINT64_C(1) << pbits) - 1u;
                new_temp(&E, masked, sizeof(masked));
                fprintf(out, "  %s = and i64 %s, %llu\n", masked, wide,
                        (unsigned long long)mask);
                snprintf(wide, sizeof(wide), "%s", masked);
              }
              if (pshift > 0u && pshift < 64u) {
                char sh[32];
                new_temp(&E, sh, sizeof(sh));
                fprintf(out, "  %s = shl i64 %s, %u\n", sh, wide, pshift);
                snprintf(wide, sizeof(wide), "%s", sh);
              }
              char next[32];
              new_temp(&E, next, sizeof(next));
              fprintf(out, "  %s = or i64 %s, %s\n", next, cur, wide);
              snprintf(cur, sizeof(cur), "%s", next);
            }
          }
          fprintf(out, "  store %s %s, ptr %s\n", ety, cur, resslot);
          break;
        }
        char cur[32];
        new_temp(&E, cur, sizeof(cur));
        fprintf(out, "  %s = insertvalue %s zeroinitializer, i32 %u, 0\n",
                cur, ety, (unsigned)variant);
        if (variant < t->n_variants) {
          const LangIrVariant *v = &t->variants[variant];
          for (uint32_t k = 0; k < count && k < v->n_payload; k++) {
            uint32_t pt = v->payload_types[k];
            char pty[128];
            char pv[32];
            char next[32];
            type_text(m, pt, pty, sizeof(pty));
            emit_load_slot(&E, d - (size_t)count + 1u + (size_t)k, pt,
                           pv, sizeof(pv));
            new_temp(&E, next, sizeof(next));
            fprintf(out,
                    "  %s = insertvalue %s %s, %s %s, %u, %u\n", next,
                    ety, cur, pty, pv, (unsigned)(1u + variant),
                    (unsigned)k);
            snprintf(cur, sizeof(cur), "%s", next);
          }
        }
        fprintf(out, "  store %s %s, ptr %s\n", ety, cur, resslot);
        break;
      }
      case LIR_ENUM_TAG: {
        char ety[128];
        char eslot[64];
        char agg[32];
        char tag[32];
        int packing = lang_ir_enum_packing(m, in->type);
        type_text(m, in->type, ety, sizeof(ety));
        slot_ref(eslot, sizeof(eslot), d, in->type);
        new_temp(&E, agg, sizeof(agg));
        fprintf(out, "  %s = load %s, ptr %s\n", agg, ety, eslot);
        new_temp(&E, tag, sizeof(tag));
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          int nullary = lang_ir_enum_niche_nullary(m, in->type);
          int payload = lang_ir_enum_niche_payload(m, in->type);
          char nz[32];
          char sel[32];
          char t32[32];
          new_temp(&E, nz, sizeof(nz));
          fprintf(out, "  %s = icmp ne i64 %s, 0\n", nz, agg);
          new_temp(&E, sel, sizeof(sel));
          fprintf(out, "  %s = select i1 %s, i64 %d, i64 %d\n", sel, nz,
                  payload >= 0 ? payload : 0,
                  nullary >= 0 ? nullary : 0);
          new_temp(&E, t32, sizeof(t32));
          fprintf(out, "  %s = trunc i64 %s to i32\n", t32, sel);
          snprintf(tag, sizeof(tag), "%s", t32);
        } else if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned shift = lang_ir_enum_tag_shift(m, in->type);
          if (shift >= 64u) {
            fprintf(out, "  %s = or i64 0, 0\n", tag);
          } else if (shift > 0u) {
            fprintf(out, "  %s = lshr i64 %s, %u\n", tag, agg, shift);
          } else {
            fprintf(out, "  %s = or i64 %s, 0\n", tag, agg);
          }
          char t32[32];
          new_temp(&E, t32, sizeof(t32));
          fprintf(out, "  %s = trunc i64 %s to i32\n", t32, tag);
          snprintf(tag, sizeof(tag), "%s", t32);
        } else {
          fprintf(out, "  %s = extractvalue %s %s, 0\n", tag, ety, agg);
        }
        emit_store_slot(&E, rdepth, rtype, tag);
        break;
      }
      case LIR_ENUM_PAYLOAD: {
        const LangIrType *t = &m->types[in->type];
        char ety[128];
        char pt[128];
        char eslot[64];
        char agg[32];
        char val[32];
        uint32_t vtype = t->variants[in->a].payload_types[in->b];
        int packing = lang_ir_enum_packing(m, in->type);
        type_text(m, in->type, ety, sizeof(ety));
        type_text(m, vtype, pt, sizeof(pt));
        slot_ref(eslot, sizeof(eslot), d, in->type);
        new_temp(&E, agg, sizeof(agg));
        fprintf(out, "  %s = load %s, ptr %s\n", agg, ety, eslot);
        new_temp(&E, val, sizeof(val));
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          fprintf(out, "  %s = or i64 %s, 0\n", val, agg);
        } else if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned pshift = lang_ir_enum_payload_shift(m, in->type, in->a,
                                                       in->b);
          if (pshift >= 64u) {
            fprintf(out, "  %s = or i64 0, 0\n", agg);
          } else if (pshift > 0u) {
            char shifted[32];
            new_temp(&E, shifted, sizeof(shifted));
            fprintf(out, "  %s = lshr i64 %s, %u\n", shifted, agg, pshift);
            snprintf(agg, sizeof(agg), "%s", shifted);
          }
          unsigned pbits = lang_ir_enum_payload_width(m, in->type, in->a,
                                                      in->b);
          if (pbits == 0u) {
            pbits = 32u;
          }
          if (vtype == LIR_T_BOOL) {
            char masked[32];
            new_temp(&E, masked, sizeof(masked));
            fprintf(out, "  %s = and i64 %s, 1\n", masked, agg);
            fprintf(out, "  %s = trunc i64 %s to i1\n", val, masked);
          } else if (pbits >= 64u) {
            fprintf(out, "  %s = or i64 %s, 0\n", val, agg);
          } else if (pbits == 32u) {
            fprintf(out, "  %s = trunc i64 %s to i32\n", val, agg);
          } else {
            char narrow[32];
            char ext[32];
            new_temp(&E, narrow, sizeof(narrow));
            fprintf(out, "  %s = trunc i64 %s to i%u\n", narrow, agg,
                    pbits);
            new_temp(&E, ext, sizeof(ext));
            const char *op =
                lang_ir_enum_payload_signed(m, in->type, in->a, in->b)
                    ? "sext"
                    : "zext";
            fprintf(out, "  %s = %s i%u %s to i32\n", ext, op, pbits,
                    narrow);
            snprintf(val, sizeof(val), "%s", ext);
          }
        } else {
          fprintf(out, "  %s = extractvalue %s %s, %u, %u\n", val, ety,
                  agg, (unsigned)(1u + in->a), (unsigned)in->b);
        }
        emit_store_slot(&E, rdepth, rtype, val);
        break;
      }
      case LIR_STR_LEN: {
        char sslot[64];
        char s[32];
        char len64[32];
        char len32[32];
        slot_ref(sslot, sizeof(sslot), d, LIR_T_STR);
        new_temp(&E, s, sizeof(s));
        fprintf(out, "  %s = load %%lang.str, ptr %s\n", s, sslot);
        new_temp(&E, len64, sizeof(len64));
        fprintf(out, "  %s = extractvalue %%lang.str %s, 1\n", len64, s);
        new_temp(&E, len32, sizeof(len32));
        fprintf(out, "  %s = trunc i64 %s to i32\n", len32, len64);
        emit_store_slot(&E, rdepth, rtype, len32);
        break;
      }
      case LIR_STR_GET: {
        char sslot[64];
        char s[32];
        char data[32];
        char len64[32];
        char idx[32];
        slot_ref(sslot, sizeof(sslot), d - 1u, LIR_T_STR);
        new_temp(&E, s, sizeof(s));
        fprintf(out, "  %s = load %%lang.str, ptr %s\n", s, sslot);
        new_temp(&E, data, sizeof(data));
        fprintf(out, "  %s = extractvalue %%lang.str %s, 0\n", data, s);
        new_temp(&E, len64, sizeof(len64));
        fprintf(out, "  %s = extractvalue %%lang.str %s, 1\n", len64, s);
        emit_index_i64(&E, d, top1, idx, sizeof(idx));
        if (pflags == NULL ||
            (pflags[pos] & LANG_IR_PROOF_STR_BOUNDS) == 0u) {
          fprintf(out, "  call void @lang_rt_bounds(i64 %s, i64 %s)\n", idx,
                  len64);
        }
        char gep[32];
        char ch[32];
        char ch32[32];
        new_temp(&E, gep, sizeof(gep));
        fprintf(out, "  %s = getelementptr i8, ptr %s, i64 %s\n", gep,
                data, idx);
        new_temp(&E, ch, sizeof(ch));
        fprintf(out, "  %s = load i8, ptr %s\n", ch, gep);
        new_temp(&E, ch32, sizeof(ch32));
        fprintf(out, "  %s = zext i8 %s to i32\n", ch32, ch);
        emit_store_slot(&E, rdepth, rtype, ch32);
        break;
      }
      case LIR_CAST: {
        emit_cast_at(&E, d, rdepth, top1, in, resslot);
        break;
      }
      case LIR_NEG: {
        char x[32];
        emit_load_slot(&E, d, top1, x, sizeof(x));
        char r[32];
        LangIrTypeKind k = m->types[in->type].kind;
        if (k == LIR_T_I32) {
          new_temp(&E, r, sizeof(r));
          if (pflags != NULL &&
              (pflags[pos] & LANG_IR_PROOF_NO_SIGNED_OVERFLOW) != 0u) {
            fprintf(out, "  %s = sub i32 0, %s\n", r, x);
          } else {
            fprintf(out, "  %s = call i32 @lang_rt_neg_i32(i32 %s)\n", r,
                    x);
          }
        } else if (k == LIR_T_I64) {
          new_temp(&E, r, sizeof(r));
          if (pflags != NULL &&
              (pflags[pos] & LANG_IR_PROOF_NO_SIGNED_OVERFLOW) != 0u) {
            fprintf(out, "  %s = sub i64 0, %s\n", r, x);
          } else {
            fprintf(out, "  %s = call i64 @lang_rt_neg_i64(i64 %s)\n", r,
                    x);
          }
        } else if (k == LIR_T_U32) {
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = sub i32 0, %s\n", r, x);
        } else if (k == LIR_T_U64) {
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = sub i64 0, %s\n", r, x);
        } else {
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = fneg double %s\n", r, x);
        }
        emit_store_slot(&E, rdepth, rtype, r);
        break;
      }
      case LIR_NOT: {
        char x[32];
        char r[32];
        emit_load_slot(&E, d, LIR_T_BOOL, x, sizeof(x));
        new_temp(&E, r, sizeof(r));
        fprintf(out, "  %s = xor i1 %s, true\n", r, x);
        emit_store_slot(&E, rdepth, rtype, r);
        break;
      }
      case LIR_BITNOT: {
        char x[32];
        char r[32];
        char ty[128];
        emit_load_slot(&E, d, in->type, x, sizeof(x));
        type_text(m, in->type, ty, sizeof(ty));
        new_temp(&E, r, sizeof(r));
        fprintf(out, "  %s = xor %s %s, -1\n", r, ty, x);
        emit_store_slot(&E, rdepth, rtype, r);
        break;
      }
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL: {
        char lhs[32];
        char rhs[32];
        char r[32];
        emit_load_slot(&E, d - 1u, in->type, lhs, sizeof(lhs));
        emit_load_slot(&E, d, in->type, rhs, sizeof(rhs));
        new_temp(&E, r, sizeof(r));
        if (in->a == 1u && (in->op == LIR_ADD || in->op == LIR_SUB) &&
            in->b < m->n_types) {
          char ety[128];
          type_text(m, in->b, ety, sizeof(ety));
          char bp[32];
          char ip[32];
          new_temp(&E, bp, sizeof(bp));
          fprintf(out, "  %s = inttoptr i64 %s to ptr\n", bp, lhs);
          if (in->op == LIR_SUB) {
            new_temp(&E, ip, sizeof(ip));
            fprintf(out, "  %s = sub i64 0, %s\n", ip, rhs);
          } else {
            snprintf(ip, sizeof(ip), "%s", rhs);
          }
          char gp[32];
          new_temp(&E, gp, sizeof(gp));
          fprintf(out, "  %s = getelementptr %s, ptr %s, i64 %s\n", gp,
                  ety, bp, ip);
          fprintf(out, "  %s = ptrtoint ptr %s to i64\n", r, gp);
          emit_store_slot(&E, rdepth, in->type, r);
          break;
        }
        if (in->op == LIR_ADD && in->type == LIR_T_STR) {
          fprintf(out,
                  "  %s = call %%lang.str @lang_rt_str_concat(%%lang.str "
                  "%s, %%lang.str %s)\n",
                  r, lhs, rhs);
        } else {
          LangIrTypeKind k = m->types[in->type].kind;
          const char *bop = in->op == LIR_ADD
                                ? "add"
                                : (in->op == LIR_SUB ? "sub" : "mul");
          if (k == LIR_T_I32) {
            if (pflags != NULL &&
                (pflags[pos] & LANG_IR_PROOF_NO_SIGNED_OVERFLOW) != 0u) {
              fprintf(out, "  %s = %s i32 %s, %s\n", r, bop, lhs, rhs);
            } else {
              const char *fnc = in->op == LIR_ADD
                                    ? "lang_rt_add_i32"
                                    : (in->op == LIR_SUB
                                           ? "lang_rt_sub_i32"
                                           : "lang_rt_mul_i32");
              fprintf(out, "  %s = call i32 @%s(i32 %s, i32 %s)\n", r,
                      fnc, lhs, rhs);
            }
          } else if (k == LIR_T_I64) {
            if (pflags != NULL &&
                (pflags[pos] & LANG_IR_PROOF_NO_SIGNED_OVERFLOW) != 0u) {
              fprintf(out, "  %s = %s i64 %s, %s\n", r, bop, lhs, rhs);
            } else {
              const char *fnc = in->op == LIR_ADD
                                    ? "lang_rt_add_i64"
                                    : (in->op == LIR_SUB
                                           ? "lang_rt_sub_i64"
                                           : "lang_rt_mul_i64");
              fprintf(out, "  %s = call i64 @%s(i64 %s, i64 %s)\n", r,
                      fnc, lhs, rhs);
            }
          } else if (k == LIR_T_U32) {
            fprintf(out, "  %s = %s i32 %s, %s\n", r, bop, lhs, rhs);
          } else if (k == LIR_T_U64) {
            fprintf(out, "  %s = %s i64 %s, %s\n", r, bop, lhs, rhs);
          } else {
            const char *fop = in->op == LIR_ADD
                                  ? "fadd"
                                  : (in->op == LIR_SUB ? "fsub" : "fmul");
            fprintf(out, "  %s = %s double %s, %s\n", r, fop, lhs, rhs);
          }
        }
        emit_store_slot(&E, rdepth, rtype, r);
        break;
      }
      case LIR_DIV:
      case LIR_MOD: {
        char lhs[32];
        char rhs[32];
        char r[32];
        emit_load_slot(&E, d - 1u, in->type, lhs, sizeof(lhs));
        emit_load_slot(&E, d, in->type, rhs, sizeof(rhs));
        new_temp(&E, r, sizeof(r));
        LangIrTypeKind k = m->types[in->type].kind;
        if (k == LIR_T_F64) {
          fprintf(out, "  %s = fdiv double %s, %s\n", r, lhs, rhs);
        } else if (pflags != NULL &&
                   (pflags[pos] & LANG_IR_PROOF_DIV_NONZERO) != 0u &&
                   ((k == LIR_T_U32 || k == LIR_T_U64) ||
                    (pflags[pos] & LANG_IR_PROOF_DIV_NO_OVERFLOW) != 0u)) {
          int is_uns = (k == LIR_T_U32 || k == LIR_T_U64);
          const char *op = is_uns ? (in->op == LIR_DIV ? "udiv" : "urem")
                                  : (in->op == LIR_DIV ? "sdiv" : "srem");
          char ty[128];
          type_text(m, in->type, ty, sizeof(ty));
          fprintf(out, "  %s = %s %s %s, %s\n", r, op, ty, lhs, rhs);
        } else {
          const char *fnc = NULL;
          if (k == LIR_T_I32) {
            fnc = in->op == LIR_DIV ? "lang_rt_div_i32"
                                    : "lang_rt_mod_i32";
          } else if (k == LIR_T_I64) {
            fnc = in->op == LIR_DIV ? "lang_rt_div_i64"
                                    : "lang_rt_mod_i64";
          } else if (k == LIR_T_U32) {
            fnc = in->op == LIR_DIV ? "lang_rt_div_u32"
                                    : "lang_rt_mod_u32";
          } else {
            fnc = in->op == LIR_DIV ? "lang_rt_div_u64"
                                    : "lang_rt_mod_u64";
          }
          char ty[128];
          type_text(m, in->type, ty, sizeof(ty));
          fprintf(out, "  %s = call %s @%s(%s %s, %s %s)\n", r, ty, fnc,
                  ty, lhs, ty, rhs);
        }
        emit_store_slot(&E, rdepth, rtype, r);
        break;
      }
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR: {
        char lhs[32];
        char rhs[32];
        char r[32];
        char ty[128];
        emit_load_slot(&E, d - 1u, in->type, lhs, sizeof(lhs));
        emit_load_slot(&E, d, in->type, rhs, sizeof(rhs));
        type_text(m, in->type, ty, sizeof(ty));
        new_temp(&E, r, sizeof(r));
        const char *op = NULL;
        if (in->op == LIR_BITAND) {
          op = "and";
        } else if (in->op == LIR_BITOR) {
          op = "or";
        } else if (in->op == LIR_BITXOR) {
          op = "xor";
        } else if (in->op == LIR_SHL) {
          op = "shl";
        } else if (lang_ir_type_is_signed(m, in->type)) {
          op = "ashr";
        } else {
          op = "lshr";
        }
        fprintf(out, "  %s = %s %s %s, %s\n", r, op, ty, lhs, rhs);
        emit_store_slot(&E, rdepth, rtype, r);
        break;
      }
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE: {
        char lhs[32];
        char rhs[32];
        char r[32];
        emit_load_slot(&E, d - 1u, in->type, lhs, sizeof(lhs));
        emit_load_slot(&E, d, in->type, rhs, sizeof(rhs));
        new_temp(&E, r, sizeof(r));
        LangIrTypeKind k = m->types[in->type].kind;
        if (k == LIR_T_STR) {
          if (in->op == LIR_EQ || in->op == LIR_NE) {
            char eq64[32];
            char eq[32];
            new_temp(&E, eq64, sizeof(eq64));
            fprintf(out,
                    "  %s = call i64 @lang_rt_str_eq(%%lang.str %s, "
                    "%%lang.str %s)\n",
                    eq64, lhs, rhs);
            new_temp(&E, eq, sizeof(eq));
            fprintf(out, "  %s = icmp ne i64 %s, 0\n", eq, eq64);
            if (in->op == LIR_EQ) {
              fprintf(out, "  %s = xor i1 %s, false\n", r, eq);
            } else {
              fprintf(out, "  %s = xor i1 %s, true\n", r, eq);
            }
          } else {
            char cmp[32];
            new_temp(&E, cmp, sizeof(cmp));
            fprintf(out,
                    "  %s = call i64 @lang_rt_str_cmp(%%lang.str %s, "
                    "%%lang.str %s)\n",
                    cmp, lhs, rhs);
            const char *pred = in->op == LIR_LT   ? "slt"
                               : in->op == LIR_LE ? "sle"
                               : in->op == LIR_GT ? "sgt"
                                                  : "sge";
            fprintf(out, "  %s = icmp %s i64 %s, 0\n", r, pred, cmp);
          }
        } else if (k == LIR_T_F64) {
          const char *pred = "oeq";
          switch (in->op) {
            case LIR_EQ:
              pred = "oeq";
              break;
            case LIR_NE:
              pred = "une";
              break;
            case LIR_LT:
              pred = "olt";
              break;
            case LIR_LE:
              pred = "ole";
              break;
            case LIR_GT:
              pred = "ogt";
              break;
            case LIR_GE:
              pred = "oge";
              break;
            default:
              break;
          }
          fprintf(out, "  %s = fcmp %s double %s, %s\n", r, pred, lhs,
                  rhs);
        } else if (k == LIR_T_BOOL) {
          const char *pred = in->op == LIR_EQ ? "eq" : "ne";
          fprintf(out, "  %s = icmp %s i1 %s, %s\n", r, pred, lhs, rhs);
        } else {
          const char *pred = "eq";
          int sgn = lang_ir_type_is_signed(m, in->type);
          switch (in->op) {
            case LIR_EQ:
              pred = "eq";
              break;
            case LIR_NE:
              pred = "ne";
              break;
            case LIR_LT:
              pred = sgn ? "slt" : "ult";
              break;
            case LIR_LE:
              pred = sgn ? "sle" : "ule";
              break;
            case LIR_GT:
              pred = sgn ? "sgt" : "ugt";
              break;
            case LIR_GE:
              pred = sgn ? "sge" : "uge";
              break;
            default:
              break;
          }
          char ty[128];
          type_text(m, in->type, ty, sizeof(ty));
          fprintf(out, "  %s = icmp %s %s %s, %s\n", r, pred, ty, lhs,
                  rhs);
        }
        emit_store_slot(&E, rdepth, rtype, r);
        break;
      }
      case LIR_DUP: {
        char x[32];
        emit_load_slot(&E, d, top1, x, sizeof(x));
        emit_store_slot(&E, rdepth, rtype, x);
        break;
      }
      case LIR_POP:
        break;
      case LIR_JMP: {
        if (label_pos == NULL || in->a >= fn->n_labels ||
            label_pos[in->a] == LANG_IR_NO_INDEX) {
          E.failed = 1;
          (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                  "jump target label %u is undefined",
                                  (unsigned)in->a);
          break;
        }
        fprintf(out, "  br label %%bb%u\n", label_pos[in->a]);
        terminated = 1;
        break;
      }
      case LIR_JZ:
      case LIR_JNZ: {
        if (label_pos == NULL || in->a >= fn->n_labels ||
            label_pos[in->a] == LANG_IR_NO_INDEX) {
          E.failed = 1;
          (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                  "jump target label %u is undefined",
                                  (unsigned)in->a);
          break;
        }
        char cond[32];
        char cslot[64];
        slot_ref(cslot, sizeof(cslot), d, LIR_T_BOOL);
        new_temp(&E, cond, sizeof(cond));
        fprintf(out, "  %s = load i1, ptr %s\n", cond, cslot);
        if (pos + 1u >= n || info.depth_before[pos + 1u] == SIZE_MAX) {
          E.failed = 1;
          (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                  "conditional jump falls off end of "
                                  "function");
          break;
        }
        if (in->op == LIR_JNZ) {
          fprintf(out, "  br i1 %s, label %%bb%u, label %%bb%zu\n", cond,
                  label_pos[in->a], pos + 1u);
        } else {
          fprintf(out, "  br i1 %s, label %%bb%zu, label %%bb%u\n", cond,
                  pos + 1u, label_pos[in->a]);
        }
        terminated = 1;
        break;
      }
      case LIR_CALL: {
        const LangIrFunction *callee = &m->funcs[in->a];
        char cname[160];
        fn_symbol_name(callee, in->a, cname, sizeof(cname));
        size_t na = callee->n_params;
        size_t argcap = (na + 1u) * 256u + 64u;
        if (lang_ir_tail_call_eligible(m, fn, pos,
                                       LANG_IR_TAIL_LLVM) &&
            llvm_musttail_signature_ok(m, fn, callee)) {
          char *targs = (char *)calloc(argcap, 1u);
          if (targs == NULL) {
            E.failed = 1;
            (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                    "out of memory in LLVM emitter");
            break;
          }
          for (size_t k = 0u; k < na; k++) {
            char raw[40];
            char pty[128];
            emit_load_slot(&E, d - na + 1u + k, callee->param_types[k],
                           raw, sizeof(raw));
            type_text(m, callee->param_types[k], pty, sizeof(pty));
            if (k > 0u) {
              strncat(targs, ", ", argcap - strlen(targs) - 1u);
            }
            char piece[224];
            snprintf(piece, sizeof(piece), "%s %s", pty, raw);
            strncat(targs, piece, argcap - strlen(targs) - 1u);
          }
          fputs("  call void @lang_rt_frame_pop()\n", out);
          char retty[128];
          type_text(m, callee->ret_type, retty, sizeof(retty));
          if (callee->ret_type == LIR_T_VOID) {
            fprintf(out, "  musttail call void @%s(%s)\n", cname, targs);
            fputs("  ret void\n", out);
          } else {
            char tr[32];
            new_temp(&E, tr, sizeof(tr));
            fprintf(out, "  %s = musttail call %s @%s(%s)\n", tr, retty,
                    cname, targs);
            fprintf(out, "  ret %s %s\n", retty, tr);
          }
          free(targs);
          terminated = 1;
          break;
        }
        char *argvals = (char *)calloc(argcap, 1u);
        if (argvals == NULL) {
          E.failed = 1;
          (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                  "out of memory in LLVM emitter");
          break;
        }
        ExtAbiInfo rinfo;
        memset(&rinfo, 0, sizeof(rinfo));
        LlvmExtKind rk = callee->is_extern
                             ? llvm_ext_ret_plan(m, callee->ret_type, &rinfo)
                             : LLVM_EXT_DIRECT;
        size_t nargout = 0;
        size_t gi = 0u, xi = 0u;
        char sret_buf[32];
        sret_buf[0] = '\0';
        if (rk == LLVM_EXT_SRET) {
          char rty[128];
          type_text(m, callee->ret_type, rty, sizeof(rty));
          new_temp(&E, sret_buf, sizeof(sret_buf));
          fprintf(out, "  %s = alloca %s, align 8\n", sret_buf, rty);
          char piece[224];
          snprintf(piece, sizeof(piece), "ptr sret(%s) align %u %s", rty,
                   (unsigned)(rinfo.align > 0u ? rinfo.align : 1u), sret_buf);
          strncat(argvals, piece, argcap - strlen(argvals) - 1u);
          nargout++;
          gi = 1u;
        }
        for (size_t k = 0; k < na; k++) {
          char raw[40];
          emit_load_slot(&E, d - na + 1u + k, callee->param_types[k], raw,
                         sizeof(raw));
          char piece[224];
          if (callee->is_extern) {
            ExtAbiInfo pinfo;
            LlvmExtKind pk = llvm_ext_param_plan(m, callee->param_types[k],
                                                 &gi, &xi, &pinfo);
            llvm_ext_emit_arg(m, &E, callee->param_types[k], pk, &pinfo, raw,
                              piece, sizeof(piece));
            lang_ext_abi_info_free(&pinfo);
          } else {
            char pty[128];
            type_text(m, callee->param_types[k], pty, sizeof(pty));
            snprintf(piece, sizeof(piece), "%s %s", pty, raw);
          }
          if (nargout > 0) {
            strncat(argvals, ", ", argcap - strlen(argvals) - 1u);
          }
          strncat(argvals, piece, argcap - strlen(argvals) - 1u);
          nargout++;
        }
        char retty[128];
        llvm_ext_ret_type_str(m, callee->ret_type, rk, &rinfo, retty,
                              sizeof(retty));
        char r[32];
        r[0] = '\0';
        if (callee->ret_type != LIR_T_VOID && rk != LLVM_EXT_SRET) {
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = call %s @%s(", r, retty, cname);
        } else {
          fputs("  call void @", out);
          fputs(cname, out);
          fputc('(', out);
        }
        fputs(argvals, out);
        fputs(")\n", out);
        free(argvals);
        if (callee->ret_type != LIR_T_VOID) {
          if (rk == LLVM_EXT_SRET) {
            char rty[128], conv[32];
            type_text(m, callee->ret_type, rty, sizeof(rty));
            new_temp(&E, conv, sizeof(conv));
            fprintf(out, "  %s = load %s, ptr %s, align 8\n", conv, rty,
                    sret_buf);
            emit_store_slot(&E, rdepth, rtype, conv);
          } else if (rk != LLVM_EXT_DIRECT) {
            char conv[32];
            llvm_ext_emit_ret_convert(m, &E, callee->ret_type, rk, &rinfo, r,
                                      conv, sizeof(conv));
            emit_store_slot(&E, rdepth, rtype, conv);
          } else {
            emit_store_slot(&E, rdepth, rtype, r);
          }
        }
        lang_ext_abi_info_free(&rinfo);
        break;
      }
      case LIR_CALL_INDIRECT: {
        if (in->a >= m->n_types || m->types[in->a].kind != LIR_T_FN) {
          E.failed = 1;
          (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                  "call.indirect requires a function type");
          break;
        }
        const LangIrType *ft = &m->types[in->a];
        size_t na = (size_t)in->b;
        char cal[32];
        emit_load_slot(&E, d - na, in->a, cal, sizeof(cal));
        char fp[32];
        new_temp(&E, fp, sizeof(fp));
        fprintf(out, "  %s = inttoptr i64 %s to ptr\n", fp, cal);
        size_t argcap = (na + 1u) * 256u + 64u;
        char *argvals = (char *)calloc(argcap, 1u);
        if (argvals == NULL) {
          E.failed = 1;
          (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                  "out of memory in LLVM emitter");
          break;
        }
        for (size_t k = 0; k < na; k++) {
          char raw[40];
          emit_load_slot(&E, d - na + 1u + k, ft->fn_params[k], raw,
                         sizeof(raw));
          char pty[128];
          type_text(m, ft->fn_params[k], pty, sizeof(pty));
          char piece[224];
          snprintf(piece, sizeof(piece), "%s %s", pty, raw);
          if (k > 0u) {
            strncat(argvals, ", ", argcap - strlen(argvals) - 1u);
          }
          strncat(argvals, piece, argcap - strlen(argvals) - 1u);
        }
        char retty[128];
        type_text(m, ft->fn_ret, retty, sizeof(retty));
        if (ft->fn_ret != LIR_T_VOID) {
          char r[32];
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = call %s %s(%s)\n", r, retty, fp, argvals);
          emit_store_slot(&E, rdepth, rtype, r);
        } else {
          fprintf(out, "  call void %s(%s)\n", fp, argvals);
        }
        free(argvals);
        break;
      }
      case LIR_CALL_BUILTIN: {
        if ((in->a == (uint32_t)LIR_B_ASSERT ||
             in->a == (uint32_t)LIR_B_CONTRACT) &&
            pflags != NULL && pos < rp.n_instrs) {
          unsigned needed = in->a == (uint32_t)LIR_B_ASSERT
                                ? LANG_IR_PROOF_ASSERT_TRUE
                                : LANG_IR_PROOF_CONTRACT_TRUE;
          if ((pflags[pos] & needed) != 0u) {
            break;
          }
        }
        const char *helper = "lang_rt_print_nl";
        const char *os_sym = lang_ir_os_builtin_symbol(in->a);
        if (os_sym != NULL) {
          uint32_t argc = in->b;
          uint32_t brt = lang_ir_builtin_ret_type(in->a);
          char av[2][64];
          for (uint32_t k = 0; k < argc && k < 2u; k++) {
            uint32_t at = lang_ir_builtin_arg_type(in->a, k);
            if (at == LIR_T_STR) {
              slot_ref(av[k], sizeof(av[k]),
                       d - (size_t)argc + 1u + (size_t)k, at);
            } else {
              emit_load_slot(&E, d - (size_t)argc + 1u + (size_t)k, at,
                             av[k], sizeof(av[k]));
            }
          }
          char r[32];
          if (brt == LIR_T_STR) {
            new_temp(&E, r, sizeof(r));
            fprintf(out, "  %s = call ptr @%s(", r, os_sym);
          } else if (brt != LIR_T_VOID) {
            char retty[128];
            type_text(m, brt, retty, sizeof(retty));
            new_temp(&E, r, sizeof(r));
            fprintf(out, "  %s = call %s @%s(", r, retty, os_sym);
          } else {
            fprintf(out, "  call void @%s(", os_sym);
          }
          for (uint32_t k = 0; k < argc; k++) {
            uint32_t at = lang_ir_builtin_arg_type(in->a, k);
            char aty[128];
            if (at == LIR_T_STR) {
              fputs(k > 0 ? ", ptr " : "ptr ", out);
            } else {
              type_text(m, at, aty, sizeof(aty));
              if (k > 0) {
                fputs(", ", out);
              }
              fprintf(out, "%s ", aty);
            }
            fputs(av[k], out);
          }
          fputs(")\n", out);
          if (brt == LIR_T_STR) {
            char sslot[64];
            slot_ref(sslot, sizeof(sslot), rdepth, brt);
            char sv[32];
            new_temp(&E, sv, sizeof(sv));
            fprintf(out, "  %s = load %%lang.str, ptr %s\n", sv, r);
            fprintf(out, "  store %%lang.str %s, ptr %s\n", sv, sslot);
          } else if (brt != LIR_T_VOID) {
            emit_store_slot(&E, rdepth, rtype, r);
          }
          break;
        }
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
          case LIR_B_CONTRACT:
            helper = "__lang_llvm_contract_check";
            break;
          case LIR_B_STR_LEN:
            helper = "lang_rt_str_len";
            break;
          case LIR_B_STR_CONCAT:
            helper = "lang_rt_str_concat";
            break;
          default:
            helper = "lang_rt_print_nl";
            break;
        }
        uint32_t argc = in->b;
        char av[2][40];
        for (uint32_t k = 0; k < argc && k < 2u; k++) {
          uint32_t at = lang_ir_builtin_arg_type(in->a, k);
          emit_load_slot(&E, d - (size_t)argc + 1u + (size_t)k, at,
                         av[k], sizeof(av[k]));
        }
        uint32_t brt = lang_ir_builtin_ret_type(in->a);
        char r[32];
        int call_has_res = brt != LIR_T_VOID;
        if (call_has_res) {
          char retty[128];
          type_text(m, brt, retty, sizeof(retty));
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = call %s @%s(", r, retty, helper);
        } else {
          fprintf(out, "  call void @%s(", helper);
        }
        for (uint32_t k = 0; k < argc; k++) {
          uint32_t at = lang_ir_builtin_arg_type(in->a, k);
          char aty[128];
          type_text(m, at, aty, sizeof(aty));
          if (k > 0) {
            fputs(", ", out);
          }
          const char *avp = k < 2u ? av[k] : "";
          fprintf(out, "%s %s", aty, avp);
        }
        fputs(")\n", out);
        if (call_has_res) {
          emit_store_slot(&E, rdepth, rtype, r);
        }
        break;
      }
      case LIR_RET: {
        fputs("  call void @lang_rt_frame_pop()\n", out);
        if (in->type == LIR_T_VOID) {
          fputs("  ret void\n", out);
        } else {
          char v[32];
          char ty[128];
          emit_load_slot(&E, d, in->type, v, sizeof(v));
          type_text(m, in->type, ty, sizeof(ty));
          fprintf(out, "  ret %s %s\n", ty, v);
        }
        terminated = 1;
        break;
      }
      default:
        E.failed = 1;
        (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                "unsupported IR opcode in LLVM emitter");
        break;
    }
    if (bout != NULL) {
      (void)fflush(bout);
      range_end[pos] = body_len;
      range_dbg[pos] = dbg_id;
    }
    if (E.failed != 0) {
      break;
    }
    if (!terminated) {
      if (pos + 1u < n && info.depth_before[pos + 1u] != SIZE_MAX) {
        fprintf(out, "  br label %%bb%zu\n", pos + 1u);
      } else {
        fputs("  br label %bb.default\n", out);
      }
    }
    fputc('\n', out);
  }
  if (bout != NULL) {
    (void)fclose(bout);
    bout = NULL;
    write_body_with_dbg(fn_out, body, body_len, range_start, range_end,
                        range_dbg, n);
    free(body);
    body = NULL;
    free(range_start);
    free(range_end);
    free(range_dbg);
    range_start = NULL;
    range_end = NULL;
    range_dbg = NULL;
    out = fn_out;
    E.out = fn_out;
  }
  free(value_vars);
  if (E.failed != 0) {
    free(label_pos);
    info_free(&info);
    lang_ir_range_proof_free(&rp);
    return 1;
  }
  /* Fallback return block (normally unreachable after verified IR). */
  fputs("bb.default:\n", out);
  fputs("  call void @lang_rt_frame_pop()\n", out);
  if (fn->ret_type == LIR_T_VOID) {
    fputs("  ret void\n", out);
  } else {
    char rb2[128];
    type_text(m, fn->ret_type, rb2, sizeof(rb2));
    fprintf(out, "  ret %s zeroinitializer\n", rb2);
  }
  fputs("}\n\n", out);
  free(label_pos);
  info_free(&info);
  lang_ir_range_proof_free(&rp);
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Public entry point                                                     */
/* ---------------------------------------------------------------------- */

int lang_emit_llvm_ex(const LangIrModule *mod, FILE *out, int opt_level,
                      unsigned flags, LangIrIssueList *issues) {
  if (issues == NULL || mod == NULL || out == NULL) {
    return 1;
  }
  size_t before = issues->count;
  if (lang_ir_verify_module(mod, issues) != 0) {
    return 1;
  }
  int shared = (flags & LANG_LLVM_EMIT_SHARED) != 0u;
  int library = shared || (flags & LANG_LLVM_EMIT_LIBRARY) != 0u;
  if ((flags & LANG_LLVM_EMIT_TARGET_RISCV64) != 0u) {
    /* RISC-V uses the AAPCS-like general-register aggregate classification
     * available from the shared non-x86 classifier. */
    g_llvm_target_aarch64 = 1;
  } else if ((flags & LANG_LLVM_EMIT_TARGET_AARCH64) != 0u) {
    g_llvm_target_aarch64 = 1;
  } else if ((flags & LANG_LLVM_EMIT_TARGET_X86_64) != 0u) {
    g_llvm_target_aarch64 = 0;
  } else {
#if defined(__aarch64__) && defined(__linux__)
    g_llvm_target_aarch64 = 1;
#else
    g_llvm_target_aarch64 = 0;
#endif
  }
  size_t main_idx = SIZE_MAX;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (!mod->funcs[i].is_extern && mod->funcs[i].name != NULL &&
        strcmp(mod->funcs[i].name, "main") == 0) {
      main_idx = i;
      break;
    }
  }
  if (main_idx == SIZE_MAX && !library) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "cannot emit LLVM IR: missing main function");
    return 1;
  }
  fputs("; Generated by the Lang LLVM backend. Do not edit.\n", out);
  fprintf(out, "; opt_level: %d\n", opt_level);
  fputs("source_filename = \"lang\"\n", out);
  if ((flags & LANG_LLVM_EMIT_TARGET_RISCV64) != 0u) {
    fputs("target triple = \"riscv64-unknown-linux-gnu\"\n", out);
  } else if ((flags & LANG_LLVM_EMIT_TARGET_AARCH64) != 0u) {
    fputs("target triple = \"aarch64-unknown-linux-gnu\"\n", out);
  } else if ((flags & LANG_LLVM_EMIT_TARGET_X86_64) != 0u) {
    fputs("target triple = \"x86_64-pc-linux-gnu\"\n", out);
  } else {
#if defined(__x86_64__) && defined(__linux__)
    fputs("target triple = \"x86_64-pc-linux-gnu\"\n", out);
#elif defined(__aarch64__) && defined(__linux__)
    fputs("target triple = \"aarch64-unknown-linux-gnu\"\n", out);
#endif
  }
  fputc('\n', out);
  emit_type_defs(mod, out);
  emit_string_data(mod, out);
  emit_frame_data(mod, out);
  emit_bt_meta(mod, out);
  emit_runtime(out);
  emit_globals(mod, out);
  emit_extern_decls(mod, out);
  DbgInfo dbg;
  dbg_info_init(&dbg, (flags & LANG_LLVM_EMIT_DEBUG_INFO) != 0u, mod);
  if (dbg.enabled) {
    fputs("declare void @llvm.dbg.declare(metadata, metadata, metadata)\n"
          "declare void @llvm.dbg.value(metadata, metadata, metadata)\n\n",
          out);
  }
  for (size_t i = 0; i < mod->n_funcs; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    if (emit_function(mod, fn, i, out, issues, &dbg) != 0) {
      (void)lang_ir_issue_add(issues, "E0000",
                              fn->name != NULL ? fn->name : "?",
                              SIZE_MAX,
                              "failed to emit LLVM IR for function");
      dbg_info_free(&dbg);
      return 1;
    }
  }
  /* C ABI entry wrapper: run globals initializer, then language main.
   * Library modules (LANG_LLVM_EMIT_LIBRARY, no main function) omit it so
   * several emitted modules can be linked into one program. Shared-library
   * modules always omit it and run the globals initializer at load time. */
  if (shared && mod->has_init) {
    char ctor_sym[160];
    fn_symbol_name(&mod->funcs[mod->init_func], mod->init_func, ctor_sym,
                   sizeof(ctor_sym));
    fprintf(out,
            "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] "
            "[{ i32, ptr, ptr } { i32 65535, ptr @%s, ptr null }]\n\n",
            ctor_sym);
  }
  if (main_idx == SIZE_MAX || shared) {
    emit_debug_metadata(mod, out, &dbg);
    dbg_info_free(&dbg);
    return issues->count > before ? 1 : 0;
  }
  fputs("define i32 @main() {\nentry:\n", out);
  if (mod->has_init) {
    char init_sym[160];
    fn_symbol_name(&mod->funcs[mod->init_func], mod->init_func,
                   init_sym, sizeof(init_sym));
    fprintf(out, "  call void @%s()\n", init_sym);
  }
  const LangIrFunction *mf = &mod->funcs[main_idx];
  char main_sym[160];
  fn_symbol_name(mf, main_idx, main_sym, sizeof(main_sym));
  if (mf->ret_type == LIR_T_VOID) {
    fprintf(out, "  call void @%s()\n  ret i32 0\n}\n", main_sym);
  } else {
    char rty[128];
    type_text(mod, mf->ret_type, rty, sizeof(rty));
    fputs("  %lang.main.ret = call ", out);
    fprintf(out, "%s @%s()\n", rty, main_sym);
    LangIrTypeKind mk = mod->types[mf->ret_type].kind;
    if (mk == LIR_T_I32 || mk == LIR_T_U32) {
      fputs("  ret i32 %lang.main.ret\n", out);
    } else if (mk == LIR_T_I64 || mk == LIR_T_U64) {
      fputs("  %lang.main.i32 = trunc i64 %lang.main.ret to i32\n", out);
      fputs("  ret i32 %lang.main.i32\n", out);
    } else if (mk == LIR_T_BOOL) {
      fputs("  %lang.main.i32 = zext i1 %lang.main.ret to i32\n", out);
      fputs("  ret i32 %lang.main.i32\n", out);
    } else {
      fputs("  ret i32 0\n", out);
    }
    fputs("}\n", out);
  }
  emit_debug_metadata(mod, out, &dbg);
  dbg_info_free(&dbg);
  return issues->count > before ? 1 : 0;
}

int lang_emit_llvm(const LangIrModule *mod, FILE *out, int opt_level,
                   LangIrIssueList *issues) {
  return lang_emit_llvm_ex(mod, out, opt_level, LANG_LLVM_EMIT_DEBUG_INFO,
                           issues);
}
