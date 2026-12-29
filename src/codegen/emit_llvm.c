#include "emit_llvm.h"

#include "../ir/verify.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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

static void emit_named_global_text(FILE *out, const char *name,
                                   const char *text) {
  emit_named_global_cstr(out, name, (const unsigned char *)text,
                         strlen(text));
}

static void emit_runtime(FILE *out) {
  emit_named_global_text(out, "lang.rt.code_bounds", "R0001");
  emit_named_global_text(out, "lang.rt.code_overflow", "R0002");
  emit_named_global_text(out, "lang.rt.code_divzero", "R0003");
  emit_named_global_text(out, "lang.rt.msg_bounds",
                         "index out of bounds");
  emit_named_global_text(out, "lang.rt.msg_overflow",
                         "integer overflow");
  emit_named_global_text(out, "lang.rt.msg_divzero",
                         "divide by zero");
  emit_named_global_text(out, "lang.rt.msg_assert",
                         "assertion failed");
  emit_named_global_text(out, "lang.rt.msg_strlarge",
                         "string too large");
  emit_named_global_text(out, "lang.rt.msg_oom", "out of memory");
  emit_named_global_text(out, "lang.rt.fmt_trap",
                         "lang: runtime error [%s]: %s\n");
  emit_named_global_text(out, "lang.rt.fmt_fatal",
                         "lang: runtime error: %s\n");
  emit_named_global_text(out, "lang.rt.fmt_i32", "%d");
  emit_named_global_text(out, "lang.rt.fmt_i64", "%lld");
  emit_named_global_text(out, "lang.rt.fmt_u32", "%u");
  emit_named_global_text(out, "lang.rt.fmt_u64", "%llu");
  emit_named_global_text(out, "lang.rt.true", "true");
  emit_named_global_text(out, "lang.rt.false", "false");
  fputc('\n', out);

  fputs("@stdout = external global ptr\n"
        "@stderr = external global ptr\n"
        "\n"
        "declare i32 @fprintf(ptr, ptr, ...)\n"
        "declare i64 @fwrite(ptr, i64, i64, ptr)\n"
        "declare i32 @fputs(ptr, ptr)\n"
        "declare i32 @fputc(i32, ptr)\n"
        "declare i32 @fflush(ptr)\n"
        "declare void @exit(i32) noreturn\n"
        "declare ptr @malloc(i64)\n"
        "declare ptr @memcpy(ptr, ptr, i64)\n"
        "declare i32 @memcmp(ptr, ptr, i64)\n"
        "\n",
        out);

  fputs(
      "define void @lang_rt_trap(ptr %code, ptr %msg) noreturn {\n"
      "entry:\n"
      "  %e0 = load ptr, ptr @stderr, align 8\n"
      "  %r0 = call i32 (ptr, ptr, ...) @fprintf(ptr %e0, ptr "
      "@lang.rt.fmt_trap, ptr %code, ptr %msg)\n"
      "  %e1 = load ptr, ptr @stderr, align 8\n"
      "  %r1 = call i32 @fflush(ptr %e1)\n"
      "  call void @exit(i32 101)\n"
      "  unreachable\n"
      "}\n"
      "\n"
      "define void @lang_rt_fatal(ptr %msg) noreturn {\n"
      "entry:\n"
      "  %e0 = load ptr, ptr @stderr, align 8\n"
      "  %r0 = call i32 (ptr, ptr, ...) @fprintf(ptr %e0, ptr "
      "@lang.rt.fmt_fatal, ptr %msg)\n"
      "  %e1 = load ptr, ptr @stderr, align 8\n"
      "  %r1 = call i32 @fflush(ptr %e1)\n"
      "  call void @exit(i32 1)\n"
      "  unreachable\n"
      "}\n"
      "\n"
      "define void @lang_rt_bounds(i64 %idx, i64 %len) {\n"
      "entry:\n"
      "  %oob = icmp uge i64 %idx, %len\n"
      "  br i1 %oob, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_bounds, ptr "
      "@lang.rt.msg_bounds)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret void\n"
      "}\n"
      "\n",
      out);

  /* Checked signed 32-bit arithmetic. */
  fputs(
      "define i32 @lang_rt_add_i32(i32 %a, i32 %b) {\n"
      "entry:\n"
      "  %a64 = sext i32 %a to i64\n"
      "  %b64 = sext i32 %b to i64\n"
      "  %s64 = add i64 %a64, %b64\n"
      "  %s32 = trunc i64 %s64 to i32\n"
      "  %back = sext i32 %s32 to i64\n"
      "  %ov = icmp ne i64 %s64, %back\n"
      "  br i1 %ov, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret i32 %s32\n"
      "}\n"
      "\n"
      "define i32 @lang_rt_sub_i32(i32 %a, i32 %b) {\n"
      "entry:\n"
      "  %a64 = sext i32 %a to i64\n"
      "  %b64 = sext i32 %b to i64\n"
      "  %s64 = sub i64 %a64, %b64\n"
      "  %s32 = trunc i64 %s64 to i32\n"
      "  %back = sext i32 %s32 to i64\n"
      "  %ov = icmp ne i64 %s64, %back\n"
      "  br i1 %ov, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret i32 %s32\n"
      "}\n"
      "\n"
      "define i32 @lang_rt_mul_i32(i32 %a, i32 %b) {\n"
      "entry:\n"
      "  %a64 = sext i32 %a to i64\n"
      "  %b64 = sext i32 %b to i64\n"
      "  %s64 = mul i64 %a64, %b64\n"
      "  %s32 = trunc i64 %s64 to i32\n"
      "  %back = sext i32 %s32 to i64\n"
      "  %ov = icmp ne i64 %s64, %back\n"
      "  br i1 %ov, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret i32 %s32\n"
      "}\n"
      "\n"
      "define i32 @lang_rt_neg_i32(i32 %a) {\n"
      "entry:\n"
      "  %ismin = icmp eq i32 %a, -2147483648\n"
      "  br i1 %ismin, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = sub i32 0, %a\n"
      "  ret i32 %r\n"
      "}\n"
      "\n",
      out);

  /* Checked signed 64-bit arithmetic. */
  fputs(
      "define i64 @lang_rt_add_i64(i64 %a, i64 %b) {\n"
      "entry:\n"
      "  %a128 = sext i64 %a to i128\n"
      "  %b128 = sext i64 %b to i128\n"
      "  %s128 = add i128 %a128, %b128\n"
      "  %s64 = trunc i128 %s128 to i64\n"
      "  %back = sext i64 %s64 to i128\n"
      "  %ov = icmp ne i128 %s128, %back\n"
      "  br i1 %ov, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret i64 %s64\n"
      "}\n"
      "\n"
      "define i64 @lang_rt_sub_i64(i64 %a, i64 %b) {\n"
      "entry:\n"
      "  %a128 = sext i64 %a to i128\n"
      "  %b128 = sext i64 %b to i128\n"
      "  %s128 = sub i128 %a128, %b128\n"
      "  %s64 = trunc i128 %s128 to i64\n"
      "  %back = sext i64 %s64 to i128\n"
      "  %ov = icmp ne i128 %s128, %back\n"
      "  br i1 %ov, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret i64 %s64\n"
      "}\n"
      "\n"
      "define i64 @lang_rt_mul_i64(i64 %a, i64 %b) {\n"
      "entry:\n"
      "  %a128 = sext i64 %a to i128\n"
      "  %b128 = sext i64 %b to i128\n"
      "  %s128 = mul i128 %a128, %b128\n"
      "  %s64 = trunc i128 %s128 to i64\n"
      "  %back = sext i64 %s64 to i128\n"
      "  %ov = icmp ne i128 %s128, %back\n"
      "  br i1 %ov, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret i64 %s64\n"
      "}\n"
      "\n"
      "define i64 @lang_rt_neg_i64(i64 %a) {\n"
      "entry:\n"
      "  %ismin = icmp eq i64 %a, -9223372036854775808\n"
      "  br i1 %ismin, label %trap, label %ok\n"
      "trap:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = sub i64 0, %a\n"
      "  ret i64 %r\n"
      "}\n"
      "\n",
      out);

  /* Division/modulo helpers. */
  fputs(
      "define i32 @lang_rt_div_i32(i32 %a, i32 %b) {\n"
      "entry:\n"
      "  %z = icmp eq i32 %b, 0\n"
      "  br i1 %z, label %trapz, label %chk\n"
      "trapz:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_divzero, ptr "
      "@lang.rt.msg_divzero)\n"
      "  unreachable\n"
      "chk:\n"
      "  %amin = icmp eq i32 %a, -2147483648\n"
      "  %bm1 = icmp eq i32 %b, -1\n"
      "  %ov = and i1 %amin, %bm1\n"
      "  br i1 %ov, label %trapo, label %ok\n"
      "trapo:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = sdiv i32 %a, %b\n"
      "  ret i32 %r\n"
      "}\n"
      "\n"
      "define i32 @lang_rt_mod_i32(i32 %a, i32 %b) {\n"
      "entry:\n"
      "  %z = icmp eq i32 %b, 0\n"
      "  br i1 %z, label %trapz, label %chk\n"
      "trapz:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_divzero, ptr "
      "@lang.rt.msg_divzero)\n"
      "  unreachable\n"
      "chk:\n"
      "  %amin = icmp eq i32 %a, -2147483648\n"
      "  %bm1 = icmp eq i32 %b, -1\n"
      "  %ov = and i1 %amin, %bm1\n"
      "  br i1 %ov, label %trapo, label %ok\n"
      "trapo:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = srem i32 %a, %b\n"
      "  ret i32 %r\n"
      "}\n"
      "\n"
      "define i64 @lang_rt_div_i64(i64 %a, i64 %b) {\n"
      "entry:\n"
      "  %z = icmp eq i64 %b, 0\n"
      "  br i1 %z, label %trapz, label %chk\n"
      "trapz:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_divzero, ptr "
      "@lang.rt.msg_divzero)\n"
      "  unreachable\n"
      "chk:\n"
      "  %amin = icmp eq i64 %a, -9223372036854775808\n"
      "  %bm1 = icmp eq i64 %b, -1\n"
      "  %ov = and i1 %amin, %bm1\n"
      "  br i1 %ov, label %trapo, label %ok\n"
      "trapo:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = sdiv i64 %a, %b\n"
      "  ret i64 %r\n"
      "}\n"
      "\n"
      "define i64 @lang_rt_mod_i64(i64 %a, i64 %b) {\n"
      "entry:\n"
      "  %z = icmp eq i64 %b, 0\n"
      "  br i1 %z, label %trapz, label %chk\n"
      "trapz:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_divzero, ptr "
      "@lang.rt.msg_divzero)\n"
      "  unreachable\n"
      "chk:\n"
      "  %amin = icmp eq i64 %a, -9223372036854775808\n"
      "  %bm1 = icmp eq i64 %b, -1\n"
      "  %ov = and i1 %amin, %bm1\n"
      "  br i1 %ov, label %trapo, label %ok\n"
      "trapo:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_overflow, ptr "
      "@lang.rt.msg_overflow)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = srem i64 %a, %b\n"
      "  ret i64 %r\n"
      "}\n"
      "\n"
      "define i32 @lang_rt_div_u32(i32 %a, i32 %b) {\n"
      "entry:\n"
      "  %z = icmp eq i32 %b, 0\n"
      "  br i1 %z, label %trapz, label %ok\n"
      "trapz:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_divzero, ptr "
      "@lang.rt.msg_divzero)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = udiv i32 %a, %b\n"
      "  ret i32 %r\n"
      "}\n"
      "\n"
      "define i32 @lang_rt_mod_u32(i32 %a, i32 %b) {\n"
      "entry:\n"
      "  %z = icmp eq i32 %b, 0\n"
      "  br i1 %z, label %trapz, label %ok\n"
      "trapz:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_divzero, ptr "
      "@lang.rt.msg_divzero)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = urem i32 %a, %b\n"
      "  ret i32 %r\n"
      "}\n"
      "\n"
      "define i64 @lang_rt_div_u64(i64 %a, i64 %b) {\n"
      "entry:\n"
      "  %z = icmp eq i64 %b, 0\n"
      "  br i1 %z, label %trapz, label %ok\n"
      "trapz:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_divzero, ptr "
      "@lang.rt.msg_divzero)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = udiv i64 %a, %b\n"
      "  ret i64 %r\n"
      "}\n"
      "\n"
      "define i64 @lang_rt_mod_u64(i64 %a, i64 %b) {\n"
      "entry:\n"
      "  %z = icmp eq i64 %b, 0\n"
      "  br i1 %z, label %trapz, label %ok\n"
      "trapz:\n"
      "  call void @lang_rt_trap(ptr @lang.rt.code_divzero, ptr "
      "@lang.rt.msg_divzero)\n"
      "  unreachable\n"
      "ok:\n"
      "  %r = urem i64 %a, %b\n"
      "  ret i64 %r\n"
      "}\n"
      "\n",
      out);

  /* String helpers. */
  fputs(
      "define i1 @lang_rt_str_eq(%lang.str %a, %lang.str %b) {\n"
      "entry:\n"
      "  %ad = extractvalue %lang.str %a, 0\n"
      "  %al = extractvalue %lang.str %a, 1\n"
      "  %bd = extractvalue %lang.str %b, 0\n"
      "  %bl = extractvalue %lang.str %b, 1\n"
      "  %ne = icmp ne i64 %al, %bl\n"
      "  br i1 %ne, label %false, label %same_len\n"
      "same_len:\n"
      "  %zero = icmp eq i64 %al, 0\n"
      "  br i1 %zero, label %true, label %cmp\n"
      "cmp:\n"
      "  %c = call i32 @memcmp(ptr %ad, ptr %bd, i64 %al)\n"
      "  %eq = icmp eq i32 %c, 0\n"
      "  ret i1 %eq\n"
      "false:\n"
      "  ret i1 false\n"
      "true:\n"
      "  ret i1 true\n"
      "}\n"
      "\n"
      "define i32 @lang_rt_str_cmp(%lang.str %a, %lang.str %b) {\n"
      "entry:\n"
      "  %ad = extractvalue %lang.str %a, 0\n"
      "  %al = extractvalue %lang.str %a, 1\n"
      "  %bd = extractvalue %lang.str %b, 0\n"
      "  %bl = extractvalue %lang.str %b, 1\n"
      "  %lt = icmp ult i64 %al, %bl\n"
      "  %n = select i1 %lt, i64 %al, i64 %bl\n"
      "  %has = icmp ugt i64 %n, 0\n"
      "  br i1 %has, label %cmp, label %lens\n"
      "cmp:\n"
      "  %c = call i32 @memcmp(ptr %ad, ptr %bd, i64 %n)\n"
      "  br label %lens\n"
      "lens:\n"
      "  %res = phi i32 [ 0, %entry ], [ %c, %cmp ]\n"
      "  %resne = icmp ne i32 %res, 0\n"
      "  br i1 %resne, label %ret_res, label %lencheck\n"
      "ret_res:\n"
      "  ret i32 %res\n"
      "lencheck:\n"
      "  %lt2 = icmp ult i64 %al, %bl\n"
      "  br i1 %lt2, label %ret_neg, label %gtcheck\n"
      "ret_neg:\n"
      "  ret i32 -1\n"
      "gtcheck:\n"
      "  %gt = icmp ugt i64 %al, %bl\n"
      "  br i1 %gt, label %ret_pos, label %ret_zero\n"
      "ret_pos:\n"
      "  ret i32 1\n"
      "ret_zero:\n"
      "  ret i32 0\n"
      "}\n"
      "\n"
      "define i64 @lang_rt_str_len(%lang.str %s) {\n"
      "entry:\n"
      "  %l = extractvalue %lang.str %s, 1\n"
      "  ret i64 %l\n"
      "}\n"
      "\n"
      "define %lang.str @lang_rt_str_concat(%lang.str %a, %lang.str %b) {\n"
      "entry:\n"
      "  %ap = extractvalue %lang.str %a, 0\n"
      "  %al = extractvalue %lang.str %a, 1\n"
      "  %bp = extractvalue %lang.str %b, 0\n"
      "  %bl = extractvalue %lang.str %b, 1\n"
      "  %max = sub i64 -1, %bl\n"
      "  %ov = icmp ugt i64 %al, %max\n"
      "  br i1 %ov, label %trap_large, label %alloc\n"
      "trap_large:\n"
      "  call void @lang_rt_fatal(ptr @lang.rt.msg_strlarge)\n"
      "  unreachable\n"
      "alloc:\n"
      "  %total = add i64 %al, %bl\n"
      "  %iszero = icmp eq i64 %total, 0\n"
      "  %asz = select i1 %iszero, i64 1, i64 %total\n"
      "  %p = call ptr @malloc(i64 %asz)\n"
      "  %isnull = icmp eq ptr %p, null\n"
      "  br i1 %isnull, label %trap_oom, label %check_a\n"
      "trap_oom:\n"
      "  call void @lang_rt_fatal(ptr @lang.rt.msg_oom)\n"
      "  unreachable\n"
      "check_a:\n"
      "  %ha = icmp ugt i64 %al, 0\n"
      "  br i1 %ha, label %copy_a, label %check_b\n"
      "copy_a:\n"
      "  %cp1 = call ptr @memcpy(ptr %p, ptr %ap, i64 %al)\n"
      "  br label %check_b\n"
      "check_b:\n"
      "  %hb = icmp ugt i64 %bl, 0\n"
      "  br i1 %hb, label %copy_b, label %done\n"
      "copy_b:\n"
      "  %dst = getelementptr i8, ptr %p, i64 %al\n"
      "  %cp2 = call ptr @memcpy(ptr %dst, ptr %bp, i64 %bl)\n"
      "  br label %done\n"
      "done:\n"
      "  %r0 = insertvalue %lang.str undef, ptr %p, 0\n"
      "  %r1 = insertvalue %lang.str %r0, i64 %total, 1\n"
      "  ret %lang.str %r1\n"
      "}\n"
      "\n",
      out);

  /* Assert and print helpers. */
  fputs(
      "define void @lang_rt_assert(i1 %v) {\n"
      "entry:\n"
      "  br i1 %v, label %ok, label %fail\n"
      "fail:\n"
      "  call void @lang_rt_fatal(ptr @lang.rt.msg_assert)\n"
      "  unreachable\n"
      "ok:\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_print_str(%lang.str %s) {\n"
      "entry:\n"
      "  %p = extractvalue %lang.str %s, 0\n"
      "  %l = extractvalue %lang.str %s, 1\n"
      "  %has = icmp ugt i64 %l, 0\n"
      "  br i1 %has, label %write, label %done\n"
      "write:\n"
      "  %out = load ptr, ptr @stdout, align 8\n"
      "  %n = call i64 @fwrite(ptr %p, i64 1, i64 %l, ptr %out)\n"
      "  br label %done\n"
      "done:\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_print_i32(i32 %v) {\n"
      "entry:\n"
      "  %out = load ptr, ptr @stdout, align 8\n"
      "  %n = call i32 (ptr, ptr, ...) @fprintf(ptr %out, ptr "
      "@lang.rt.fmt_i32, i32 %v)\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_print_i64(i64 %v) {\n"
      "entry:\n"
      "  %out = load ptr, ptr @stdout, align 8\n"
      "  %n = call i32 (ptr, ptr, ...) @fprintf(ptr %out, ptr "
      "@lang.rt.fmt_i64, i64 %v)\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_print_u32(i32 %v) {\n"
      "entry:\n"
      "  %out = load ptr, ptr @stdout, align 8\n"
      "  %n = call i32 (ptr, ptr, ...) @fprintf(ptr %out, ptr "
      "@lang.rt.fmt_u32, i32 %v)\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_print_u64(i64 %v) {\n"
      "entry:\n"
      "  %out = load ptr, ptr @stdout, align 8\n"
      "  %n = call i32 (ptr, ptr, ...) @fprintf(ptr %out, ptr "
      "@lang.rt.fmt_u64, i64 %v)\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_print_bool(i1 %v) {\n"
      "entry:\n"
      "  %out = load ptr, ptr @stdout, align 8\n"
      "  %s = select i1 %v, ptr @lang.rt.true, ptr @lang.rt.false\n"
      "  %n = call i32 @fputs(ptr %s, ptr %out)\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_print_nl() {\n"
      "entry:\n"
      "  %out = load ptr, ptr @stdout, align 8\n"
      "  %n = call i32 @fputc(i32 10, ptr %out)\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_eprint_str(%lang.str %s) {\n"
      "entry:\n"
      "  %p = extractvalue %lang.str %s, 0\n"
      "  %l = extractvalue %lang.str %s, 1\n"
      "  %has = icmp ugt i64 %l, 0\n"
      "  br i1 %has, label %write, label %done\n"
      "write:\n"
      "  %out = load ptr, ptr @stderr, align 8\n"
      "  %n = call i64 @fwrite(ptr %p, i64 1, i64 %l, ptr %out)\n"
      "  br label %done\n"
      "done:\n"
      "  ret void\n"
      "}\n"
      "\n"
      "define void @lang_rt_eprint_nl() {\n"
      "entry:\n"
      "  %out = load ptr, ptr @stderr, align 8\n"
      "  %n = call i32 @fputc(i32 10, ptr %out)\n"
      "  ret void\n"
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
      type_text(m, t->elem, eb, sizeof(eb));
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
        type_text(m, t->fields[f].type, fb, sizeof(fb));
        if (f > 0) {
          fputs(", ", out);
        }
        fputs(fb, out);
      }
      fputs(" }\n", out);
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

static void emit_extern_decls(const LangIrModule *m, FILE *out) {
  int any = 0;
  for (size_t i = 0; i < m->n_funcs; i++) {
    const LangIrFunction *fn = &m->funcs[i];
    if (!fn->is_extern) {
      continue;
    }
    char rb[128];
    char sym[160];
    type_text(m, fn->ret_type, rb, sizeof(rb));
    fn_symbol_name(fn, i, sym, sizeof(sym));
    fprintf(out, "declare %s @%s(", rb, sym);
    for (size_t p = 0; p < fn->n_params; p++) {
      char pb[128];
      type_text(m, fn->param_types[p], pb, sizeof(pb));
      if (p > 0) {
        fputs(", ", out);
      }
      fputs(pb, out);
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

typedef struct EmitFn {
  const LangIrModule *m;
  const LangIrFunction *fn;
  size_t fi;
  FILE *out;
  LangIrIssueList *issues;
  int next_tmp;
  int failed;
} EmitFn;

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
  LangTypeKind dst_kind = (LangTypeKind)in->a;
  char x[32];
  emit_load_slot(E, d, src_type, x, sizeof(x));
  LangIrTypeKind sk = LIR_T_VOID;
  if (src_type < m->n_types) {
    sk = m->types[src_type].kind;
  }
  int src_i64 = (sk == LIR_T_I64 || sk == LIR_T_U64);
  int src_signed = (sk == LIR_T_I32 || sk == LIR_T_I64);
  const char *src_ty = src_i64 ? "i64" : "i32";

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
      if (narrow_signed) {
        fprintf(E->out, "  %s = fptosi double %s to i32\n", ival, x);
      } else {
        fprintf(E->out, "  %s = fptoui double %s to i32\n", ival, x);
      }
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
        new_temp(E, res, sizeof(res));
        if (target_kind_is_signed(dst_kind, dst_type)) {
          fprintf(E->out, "  %s = fptosi double %s to %s\n", res, x,
                  dst_ty);
        } else {
          fprintf(E->out, "  %s = fptoui double %s to %s\n", res, x,
                  dst_ty);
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

static int emit_function(const LangIrModule *m, const LangIrFunction *fn,
                         size_t fi, FILE *out, LangIrIssueList *issues) {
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
  if (n > 0) {
    fputs("  br label %bb0\n", out);
  } else {
    fputs("  br label %bb.default\n", out);
  }
  fputc('\n', out);

  for (size_t pos = 0; pos < n && E.failed == 0; pos++) {
    if (info.depth_before[pos] == SIZE_MAX) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[pos];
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
        type_text(m, t->elem, elemty, sizeof(elemty));
        uint32_t count = in->a;
        if (count == 0) {
          fprintf(out, "  store %s zeroinitializer, ptr %s\n", arrty,
                  resslot);
        } else {
          char cur[32];
          for (uint32_t k = 0; k < count; k++) {
            char ev[32];
            emit_load_slot(&E, d - (size_t)count + 1u + (size_t)k,
                           t->elem, ev, sizeof(ev));
            char next[32];
            new_temp(&E, next, sizeof(next));
            if (k == 0) {
              fprintf(out,
                      "  %s = insertvalue %s zeroinitializer, %s %s, 0, "
                      "0\n",
                      next, arrty, elemty, ev);
            } else {
              fprintf(out,
                      "  %s = insertvalue %s %s, %s %s, 0, %u\n", next,
                      arrty, cur, elemty, ev, (unsigned)k);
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
        type_text(m, t->elem, elemty, sizeof(elemty));
        type_text(m, in->type, arrty, sizeof(arrty));
        slot_ref(arrslot, sizeof(arrslot), d - 1u, in->type);
        char idx[32];
        emit_index_i64(&E, d, top1, idx, sizeof(idx));
        long long alen = (long long)(t->len < 0 ? 0 : t->len);
        fprintf(out, "  call void @lang_rt_bounds(i64 %s, i64 %lld)\n",
                idx, alen);
        char gep[32];
        new_temp(&E, gep, sizeof(gep));
        fprintf(out,
                "  %s = getelementptr %s, ptr %s, i32 0, i32 0, i64 %s\n",
                gep, arrty, arrslot, idx);
        char val[32];
        new_temp(&E, val, sizeof(val));
        fprintf(out, "  %s = load %s, ptr %s\n", val, elemty, gep);
        emit_store_slot(&E, rdepth, rtype, val);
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
        fprintf(out, "  call void @lang_rt_bounds(i64 %s, i64 %lld)\n",
                idx, alen);
        char val[32];
        emit_load_slot(&E, d, top1, val, sizeof(val));
        char gep[32];
        new_temp(&E, gep, sizeof(gep));
        fprintf(out,
                "  %s = getelementptr %s, ptr %s, i32 0, i32 0, i64 %s\n",
                gep, valslot_ty, arrslot, idx);
        char elemty[128];
        type_text(m, t->elem, elemty, sizeof(elemty));
        fprintf(out, "  store %s %s, ptr %s\n", elemty, val, gep);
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
            type_text(m, ft, fty, sizeof(fty));
            emit_load_slot(&E, d - (size_t)count + 1u + (size_t)k, ft,
                           fv, sizeof(fv));
            char next[32];
            new_temp(&E, next, sizeof(next));
            if (k == 0) {
              fprintf(out,
                      "  %s = insertvalue %s zeroinitializer, %s %s, 0\n",
                      next, sty, fty, fv);
            } else {
              fprintf(out, "  %s = insertvalue %s %s, %s %s, %u\n", next,
                      sty, cur, fty, fv, (unsigned)k);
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
        type_text(m, in->type, sty, sizeof(sty));
        type_text(m, t->fields[in->a].type, fty, sizeof(fty));
        slot_ref(sty_slot, sizeof(sty_slot), d, in->type);
        new_temp(&E, agg, sizeof(agg));
        fprintf(out, "  %s = load %s, ptr %s\n", agg, sty, sty_slot);
        new_temp(&E, val, sizeof(val));
        fprintf(out, "  %s = extractvalue %s %s, %u\n", val, sty, agg,
                (unsigned)in->a);
        emit_store_slot(&E, rdepth, rtype, val);
        break;
      }
      case LIR_STRUCT_SET: {
        const LangIrType *t = &m->types[in->type];
        char sty[128];
        char fty[128];
        char sty_slot[64];
        char agg[32];
        char val[32];
        char updated[32];
        type_text(m, in->type, sty, sizeof(sty));
        type_text(m, t->fields[in->a].type, fty, sizeof(fty));
        slot_ref(sty_slot, sizeof(sty_slot), d - 1u, in->type);
        new_temp(&E, agg, sizeof(agg));
        fprintf(out, "  %s = load %s, ptr %s\n", agg, sty, sty_slot);
        emit_load_slot(&E, d, t->fields[in->a].type, val, sizeof(val));
        new_temp(&E, updated, sizeof(updated));
        fprintf(out, "  %s = insertvalue %s %s, %s %s, %u\n", updated,
                sty, agg, fty, val, (unsigned)in->a);
        fprintf(out, "  store %s %s, ptr %s\n", sty, updated, sty_slot);
        break;
      }
      case LIR_ENUM_NEW: {
        const LangIrType *t = &m->types[in->type];
        char ety[128];
        type_text(m, in->type, ety, sizeof(ety));
        uint32_t variant = in->a;
        uint32_t count = in->b;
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
        type_text(m, in->type, ety, sizeof(ety));
        slot_ref(eslot, sizeof(eslot), d, in->type);
        new_temp(&E, agg, sizeof(agg));
        fprintf(out, "  %s = load %s, ptr %s\n", agg, ety, eslot);
        new_temp(&E, tag, sizeof(tag));
        fprintf(out, "  %s = extractvalue %s %s, 0\n", tag, ety, agg);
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
        type_text(m, in->type, ety, sizeof(ety));
        type_text(m, vtype, pt, sizeof(pt));
        slot_ref(eslot, sizeof(eslot), d, in->type);
        new_temp(&E, agg, sizeof(agg));
        fprintf(out, "  %s = load %s, ptr %s\n", agg, ety, eslot);
        new_temp(&E, val, sizeof(val));
        fprintf(out, "  %s = extractvalue %s %s, %u, %u\n", val, ety,
                agg, (unsigned)(1u + in->a), (unsigned)in->b);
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
        fprintf(out, "  call void @lang_rt_bounds(i64 %s, i64 %s)\n", idx,
                len64);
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
          fprintf(out, "  %s = call i32 @lang_rt_neg_i32(i32 %s)\n", r,
                  x);
        } else if (k == LIR_T_I64) {
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = call i64 @lang_rt_neg_i64(i64 %s)\n", r,
                  x);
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
            const char *fnc = in->op == LIR_ADD
                                  ? "lang_rt_add_i32"
                                  : (in->op == LIR_SUB
                                         ? "lang_rt_sub_i32"
                                         : "lang_rt_mul_i32");
            fprintf(out, "  %s = call i32 @%s(i32 %s, i32 %s)\n", r,
                    fnc, lhs, rhs);
          } else if (k == LIR_T_I64) {
            const char *fnc = in->op == LIR_ADD
                                  ? "lang_rt_add_i64"
                                  : (in->op == LIR_SUB
                                         ? "lang_rt_sub_i64"
                                         : "lang_rt_mul_i64");
            fprintf(out, "  %s = call i64 @%s(i64 %s, i64 %s)\n", r,
                    fnc, lhs, rhs);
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
            char eq[32];
            new_temp(&E, eq, sizeof(eq));
            fprintf(out,
                    "  %s = call i1 @lang_rt_str_eq(%%lang.str %s, "
                    "%%lang.str %s)\n",
                    eq, lhs, rhs);
            if (in->op == LIR_EQ) {
              fprintf(out, "  %s = xor i1 %s, false\n", r, eq);
            } else {
              fprintf(out, "  %s = xor i1 %s, true\n", r, eq);
            }
          } else {
            char cmp[32];
            new_temp(&E, cmp, sizeof(cmp));
            fprintf(out,
                    "  %s = call i32 @lang_rt_str_cmp(%%lang.str %s, "
                    "%%lang.str %s)\n",
                    cmp, lhs, rhs);
            const char *pred = in->op == LIR_LT   ? "slt"
                               : in->op == LIR_LE ? "sle"
                               : in->op == LIR_GT ? "sgt"
                                                  : "sge";
            fprintf(out, "  %s = icmp %s i32 %s, 0\n", r, pred, cmp);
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
        char *argvals = (char *)malloc((na == 0 ? 1u : na) * 40u);
        if (argvals == NULL) {
          E.failed = 1;
          (void)lang_ir_issue_add(issues, "E0000", fn->name, pos,
                                  "out of memory in LLVM emitter");
          break;
        }
        for (size_t k = 0; k < na; k++) {
          emit_load_slot(&E, d - na + 1u + k, callee->param_types[k],
                         argvals + k * 40u, 40u);
        }
        char retty[128];
        type_text(m, callee->ret_type, retty, sizeof(retty));
        char r[32];
        r[0] = '\0';
        if (callee->ret_type != LIR_T_VOID) {
          new_temp(&E, r, sizeof(r));
          fprintf(out, "  %s = call %s @%s(", r, retty, cname);
        } else {
          fputs("  call void @", out);
          fputs(cname, out);
          fputc('(', out);
        }
        for (size_t k = 0; k < na; k++) {
          char pty[128];
          type_text(m, callee->param_types[k], pty, sizeof(pty));
          if (k > 0) {
            fputs(", ", out);
          }
          fprintf(out, "%s %s", pty, argvals + k * 40u);
        }
        fputs(")\n", out);
        free(argvals);
        if (callee->ret_type != LIR_T_VOID) {
          emit_store_slot(&E, rdepth, rtype, r);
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
  if (E.failed != 0) {
    free(label_pos);
    info_free(&info);
    return 1;
  }
  /* Fallback return block (normally unreachable after verified IR). */
  fputs("bb.default:\n", out);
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
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Public entry point                                                     */
/* ---------------------------------------------------------------------- */

int lang_emit_llvm(const LangIrModule *mod, FILE *out, int opt_level,
                   LangIrIssueList *issues) {
  if (issues == NULL || mod == NULL || out == NULL) {
    return 1;
  }
  size_t before = issues->count;
  if (lang_ir_verify_module(mod, issues) != 0) {
    return 1;
  }
  size_t main_idx = SIZE_MAX;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (!mod->funcs[i].is_extern && mod->funcs[i].name != NULL &&
        strcmp(mod->funcs[i].name, "main") == 0) {
      main_idx = i;
      break;
    }
  }
  if (main_idx == SIZE_MAX) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "cannot emit LLVM IR: missing main function");
    return 1;
  }
  fputs("; Generated by the Lang LLVM backend. Do not edit.\n", out);
  fprintf(out, "; opt_level: %d\n", opt_level);
  fputs("source_filename = \"lang\"\n", out);
#if defined(__x86_64__) && defined(__linux__)
  fputs("target triple = \"x86_64-pc-linux-gnu\"\n", out);
#elif defined(__aarch64__) && defined(__linux__)
  fputs("target triple = \"aarch64-unknown-linux-gnu\"\n", out);
#endif
  fputc('\n', out);
  emit_type_defs(mod, out);
  emit_string_data(mod, out);
  emit_runtime(out);
  emit_globals(mod, out);
  emit_extern_decls(mod, out);
  for (size_t i = 0; i < mod->n_funcs; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    if (emit_function(mod, fn, i, out, issues) != 0) {
      (void)lang_ir_issue_add(issues, "E0000",
                              fn->name != NULL ? fn->name : "?",
                              SIZE_MAX,
                              "failed to emit LLVM IR for function");
      return 1;
    }
  }
  /* C ABI entry wrapper: run globals initializer, then language main. */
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
  return issues->count > before ? 1 : 0;
}
