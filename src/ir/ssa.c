#include "ssa.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Shared helpers                                                         */
/* ---------------------------------------------------------------------- */

static void ssa_issue(LangIrIssueList *issues, const char *fn_name,
                      size_t instr, const char *fmt, ...) {
  if (issues == NULL) {
    return;
  }
  char buf[220];
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  const char *fname = fn_name != NULL ? fn_name : "?";
  (void)lang_ir_issue_add(issues, "E0000", fname, instr, "%s", buf);
}

static int ssa_reserve(void **ptr, size_t *cap, size_t need, size_t elem) {
  if (need <= *cap) {
    return 0;
  }
  size_t nc = *cap == 0 ? 8u : *cap;
  while (nc < need) {
    if (nc > SIZE_MAX / 2u) {
      nc = need;
      break;
    }
    nc *= 2u;
  }
  if (elem != 0 && nc > SIZE_MAX / elem) {
    return -1;
  }
  void *grown = realloc(*ptr, nc * elem);
  if (grown == NULL) {
    return -1;
  }
  *ptr = grown;
  *cap = nc;
  return 0;
}

static int ssa_push_u32(uint32_t **arr, size_t *count, size_t *cap,
                        uint32_t value) {
  if (ssa_reserve((void **)arr, cap, *count + 1u, sizeof(uint32_t)) != 0) {
    return -1;
  }
  (*arr)[(*count)++] = value;
  return 0;
}

static int cmp_u32_asc(const void *a, const void *b) {
  uint32_t av = *(const uint32_t *)a;
  uint32_t bv = *(const uint32_t *)b;
  if (av < bv) {
    return -1;
  }
  if (av > bv) {
    return 1;
  }
  return 0;
}

static void sort_dedupe_u32(uint32_t *arr, size_t *count) {
  if (*count <= 1u) {
    return;
  }
  qsort(arr, *count, sizeof(uint32_t), cmp_u32_asc);
  size_t w = 1u;
  for (size_t i = 1u; i < *count; i++) {
    if (arr[i] != arr[w - 1u]) {
      arr[w++] = arr[i];
    }
  }
  *count = w;
}

/* ---------------------------------------------------------------------- */
/* Nominal type size (spill metadata)                                     */
/* ---------------------------------------------------------------------- */

static uint64_t ssa_type_size_rec(const LangIrModule *mod, uint32_t type,
                                  int depth) {
  if (mod == NULL || type >= mod->n_types || depth > 64) {
    return 8u;
  }
  const LangIrType *t = &mod->types[type];
  switch (t->kind) {
    case LIR_T_VOID:
      return 0u;
    case LIR_T_BOOL:
      return 1u;
    case LIR_T_I32:
    case LIR_T_U32:
      return 4u;
    case LIR_T_I64:
    case LIR_T_U64:
    case LIR_T_F64:
    case LIR_T_STR:
      return 8u;
    case LIR_T_ARRAY: {
      if (t->len <= 0) {
        return 0u;
      }
      uint64_t es = ssa_type_size_rec(mod, t->elem, depth + 1);
      if (es != 0u && (uint64_t)t->len > UINT64_MAX / es) {
        return 8u;
      }
      return (uint64_t)t->len * es;
    }
    case LIR_T_STRUCT: {
      if (t->n_fields > 0u && t->fields == NULL) {
        return 8u;
      }
      uint64_t total = 0u;
      for (uint32_t f = 0; f < t->n_fields; f++) {
        uint64_t fs = ssa_type_size_rec(mod, t->fields[f].type, depth + 1);
        if (total > UINT64_MAX - fs) {
          return 8u;
        }
        total += fs;
      }
      return total;
    }
    case LIR_T_ENUM: {
      if (t->n_variants > 0u && t->variants == NULL) {
        return 8u;
      }
      uint64_t max_payload = 0u;
      for (uint32_t v = 0; v < t->n_variants; v++) {
        if (t->variants[v].n_payload > 0u &&
            t->variants[v].payload_types == NULL) {
          return 8u;
        }
        uint64_t ps = 0u;
        for (uint32_t p = 0; p < t->variants[v].n_payload; p++) {
          uint64_t es =
              ssa_type_size_rec(mod, t->variants[v].payload_types[p],
                                depth + 1);
          if (ps > UINT64_MAX - es) {
            ps = UINT64_MAX;
            break;
          }
          ps += es;
        }
        if (ps > max_payload) {
          max_payload = ps;
        }
      }
      if (max_payload > UINT64_MAX - 4u) {
        return 8u;
      }
      return 4u + max_payload;
    }
    default:
      return 8u;
  }
}

uint32_t lang_ssa_type_size_bytes(const LangIrModule *mod, uint32_t type) {
  uint64_t sz = ssa_type_size_rec(mod, type, 0);
  if (sz > UINT32_MAX) {
    return UINT32_MAX;
  }
  return (uint32_t)sz;
}

/* ---------------------------------------------------------------------- */
/* Structural validation of a LangIrFunction                              */
/* ---------------------------------------------------------------------- */

static int ssa_validate_structure(const LangIrModule *mod, size_t fi,
                                  const char *fname,
                                  LangIrIssueList *issues) {
  if (mod == NULL || fi >= mod->n_funcs || mod->funcs == NULL) {
    ssa_issue(issues, fname, SIZE_MAX, "invalid function index %zu", fi);
    return 1;
  }
  size_t before = issues != NULL ? issues->count : 0u;
  const LangIrFunction *fn = &mod->funcs[fi];
  if (mod->n_types < LANG_IR_PRIM_COUNT) {
    ssa_issue(issues, fname, SIZE_MAX,
              "type table has fewer than %u primitive types",
              (unsigned)LANG_IR_PRIM_COUNT);
    return 1;
  }
  if (fn->ret_type >= mod->n_types) {
    ssa_issue(issues, fname, SIZE_MAX, "invalid return type %u",
              (unsigned)fn->ret_type);
  }
  if (fn->n_params > 0u && fn->param_types == NULL) {
    ssa_issue(issues, fname, SIZE_MAX, "null parameter type array");
  } else {
    for (size_t i = 0; i < fn->n_params; i++) {
      if (fn->param_types[i] >= mod->n_types ||
          fn->param_types[i] == LIR_T_VOID) {
        ssa_issue(issues, fname, SIZE_MAX,
                  "invalid parameter type at %zu", i);
      }
    }
  }
  if (!fn->is_extern) {
    if (fn->n_locals < fn->n_params) {
      ssa_issue(issues, fname, SIZE_MAX,
                "local table smaller than parameter list");
    }
    if (fn->n_locals > 0u && fn->locals == NULL) {
      ssa_issue(issues, fname, SIZE_MAX, "null local table");
    } else {
      for (size_t i = 0; i < fn->n_locals; i++) {
        if (fn->locals[i].type >= mod->n_types ||
            fn->locals[i].type == LIR_T_VOID) {
          ssa_issue(issues, fname, SIZE_MAX,
                    "local %zu has invalid type", i);
        }
        if (i < fn->n_params && fn->param_types != NULL &&
            fn->locals[i].type != fn->param_types[i]) {
          ssa_issue(issues, fname, SIZE_MAX,
                    "parameter %zu local type mismatch", i);
        }
      }
    }
    if (fn->n_instrs == 0u) {
      ssa_issue(issues, fname, SIZE_MAX, "function body is empty");
    }
  } else if (fn->n_instrs != 0u) {
    ssa_issue(issues, fname, SIZE_MAX, "extern function has instructions");
  }
  if (fn->n_instrs > 0u && fn->instrs == NULL) {
    ssa_issue(issues, fname, SIZE_MAX, "null instruction array");
    return issues != NULL && issues->count > before ? 1 : 0;
  }
  if (mod->n_globals > 0u && mod->globals == NULL) {
    ssa_issue(issues, fname, SIZE_MAX, "null global table");
  }
  if (mod->n_strings > 0u && mod->strings == NULL) {
    ssa_issue(issues, fname, SIZE_MAX, "null string table");
  }
  size_t nl = fn->n_labels == 0u ? 1u : (size_t)fn->n_labels;
  uint32_t *label_pos = (uint32_t *)malloc(nl * sizeof(uint32_t));
  if (label_pos == NULL) {
    ssa_issue(issues, fname, SIZE_MAX, "out of memory in SSA structure check");
    return 1;
  }
  for (size_t i = 0; i < nl; i++) {
    label_pos[i] = LANG_IR_NO_INDEX;
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if ((int)in->op < (int)LIR_NOP || (int)in->op >= (int)LIR_OP_COUNT) {
      ssa_issue(issues, fname, i, "invalid opcode %d", (int)in->op);
      continue;
    }
    if (in->type != LANG_IR_NO_INDEX && in->type >= mod->n_types) {
      ssa_issue(issues, fname, i, "invalid type index %u",
                (unsigned)in->type);
      continue;
    }
    switch (in->op) {
      case LIR_LABEL:
        if (in->a >= fn->n_labels) {
          ssa_issue(issues, fname, i, "label id %u out of range",
                    (unsigned)in->a);
        } else if (label_pos[in->a] != LANG_IR_NO_INDEX) {
          ssa_issue(issues, fname, i, "duplicate definition of label L%u",
                    (unsigned)in->a);
        } else {
          label_pos[in->a] = (uint32_t)i;
        }
        break;
      case LIR_JMP:
      case LIR_JZ:
      case LIR_JNZ:
        if (in->a >= fn->n_labels) {
          ssa_issue(issues, fname, i, "jump target label %u out of range",
                    (unsigned)in->a);
        }
        break;
      case LIR_PUSH_I32:
        if (in->type != LIR_T_I32) {
          ssa_issue(issues, fname, i, "push.i32 requires type i32");
        }
        break;
      case LIR_PUSH_I64:
        if (in->type != LIR_T_I64) {
          ssa_issue(issues, fname, i, "push.i64 requires type i64");
        }
        break;
      case LIR_PUSH_U32:
        if (in->type != LIR_T_U32) {
          ssa_issue(issues, fname, i, "push.u32 requires type u32");
        }
        break;
      case LIR_PUSH_U64:
        if (in->type != LIR_T_U64) {
          ssa_issue(issues, fname, i, "push.u64 requires type u64");
        }
        break;
      case LIR_PUSH_BOOL:
        if (in->type != LIR_T_BOOL) {
          ssa_issue(issues, fname, i, "push.bool requires type bool");
        }
        break;
      case LIR_PUSH_F64:
        if (in->type != LIR_T_F64) {
          ssa_issue(issues, fname, i, "push.f64 requires type f64");
        }
        break;
      case LIR_PUSH_STR:
        if (in->type != LIR_T_STR) {
          ssa_issue(issues, fname, i, "push.str requires type str");
        }
        if (in->a >= mod->n_strings) {
          ssa_issue(issues, fname, i, "string index %u out of range",
                    (unsigned)in->a);
        }
        break;
      case LIR_FN_ADDR:
        if (in->type != LIR_T_U64 &&
            (in->type >= mod->n_types ||
             mod->types[in->type].kind != LIR_T_FN)) {
          ssa_issue(issues, fname, i, "fn.addr requires type u64 or fn");
        }
        if (in->a >= mod->n_funcs) {
          ssa_issue(issues, fname, i, "function index %u out of range",
                    (unsigned)in->a);
        }
        break;
      case LIR_LOAD_LOCAL:
      case LIR_STORE_LOCAL:
        if (in->a >= fn->n_locals) {
          ssa_issue(issues, fname, i, "local index %u out of range",
                    (unsigned)in->a);
        } else if (fn->locals != NULL && in->type != fn->locals[in->a].type) {
          ssa_issue(issues, fname, i, "local access type mismatch");
        }
        break;
      case LIR_LOAD_GLOBAL:
      case LIR_STORE_GLOBAL:
        if (in->a >= mod->n_globals) {
          ssa_issue(issues, fname, i, "global index %u out of range",
                    (unsigned)in->a);
        } else if (mod->globals != NULL &&
                   in->type != mod->globals[in->a].type) {
          ssa_issue(issues, fname, i, "global access type mismatch");
        }
        break;
      case LIR_ARRAY_NEW:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY) {
          ssa_issue(issues, fname, i, "array.new requires an array type");
        } else if (in->a != (uint32_t)mod->types[in->type].len) {
          ssa_issue(issues, fname, i,
                    "array.new count does not match array length");
        }
        break;
      case LIR_ARRAY_GET:
      case LIR_ARRAY_SET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY) {
          ssa_issue(issues, fname, i, "array operation requires an array type");
        }
        break;
      case LIR_STR_LEN:
      case LIR_STR_GET:
        if (in->type != LIR_T_U32) {
          ssa_issue(issues, fname, i, "string operation must produce u32");
        }
        break;
      case LIR_CAST:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            !(lang_ir_type_is_numeric(mod, in->type) ||
              in->type == LIR_T_BOOL ||
              mod->types[in->type].kind == LIR_T_STR ||
              mod->types[in->type].kind == LIR_T_ARRAY ||
              mod->types[in->type].kind == LIR_T_STRUCT ||
              mod->types[in->type].kind == LIR_T_ENUM)) {
          ssa_issue(issues, fname, i, "cast target must be numeric, bool, or pointer-like");
        }
        break;
      case LIR_NOT:
        if (in->type != LIR_T_BOOL) {
          ssa_issue(issues, fname, i, "not requires type bool");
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
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types) {
          ssa_issue(issues, fname, i, "operation missing type");
        }
        break;
      case LIR_CALL:
        if (in->a >= mod->n_funcs) {
          ssa_issue(issues, fname, i, "call target %u out of range",
                    (unsigned)in->a);
        } else {
          const LangIrFunction *callee = &mod->funcs[in->a];
          if (callee->n_params > 0u && callee->param_types == NULL) {
            ssa_issue(issues, fname, i,
                      "call target has null parameter type array");
          }
          if ((size_t)in->b != callee->n_params) {
            ssa_issue(issues, fname, i,
                      "call argument count mismatch: %u vs %zu",
                      (unsigned)in->b, callee->n_params);
          }
          if (in->type != callee->ret_type) {
            ssa_issue(issues, fname, i, "call result type mismatch");
          }
        }
        break;
      case LIR_CALL_INDIRECT:
        if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
          ssa_issue(issues, fname, i,
                    "call.indirect requires a function type");
        } else {
          const LangIrType *ft = &mod->types[in->a];
          if (in->b != ft->n_fn_params) {
            ssa_issue(issues, fname, i,
                      "call.indirect argument count mismatch");
          }
          if (in->type != ft->fn_ret) {
            ssa_issue(issues, fname, i,
                      "call.indirect result type mismatch");
          }
        }
        break;
      case LIR_CALL_BUILTIN:
        if (in->a >= (uint32_t)LIR_B_COUNT) {
          ssa_issue(issues, fname, i, "unknown builtin id %u",
                    (unsigned)in->a);
        } else {
          if ((int)in->b != lang_ir_builtin_arity(in->a)) {
            ssa_issue(issues, fname, i, "builtin arity mismatch");
          }
          if (in->type != lang_ir_builtin_ret_type(in->a)) {
            ssa_issue(issues, fname, i, "builtin call result type mismatch");
          }
        }
        break;
      case LIR_STRUCT_NEW:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_STRUCT) {
          ssa_issue(issues, fname, i, "struct.new requires a struct type");
        } else if (mod->types[in->type].n_fields > 0u &&
                   mod->types[in->type].fields == NULL) {
          ssa_issue(issues, fname, i, "struct type has null field table");
        } else if (in->a != mod->types[in->type].n_fields) {
          ssa_issue(issues, fname, i,
                    "struct.new count does not match field count");
        }
        break;
      case LIR_STRUCT_GET:
      case LIR_STRUCT_SET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_STRUCT) {
          ssa_issue(issues, fname, i,
                    "struct operation requires a struct type");
        } else if (mod->types[in->type].n_fields > 0u &&
                   mod->types[in->type].fields == NULL) {
          ssa_issue(issues, fname, i, "struct type has null field table");
        } else if (in->a >= mod->types[in->type].n_fields) {
          ssa_issue(issues, fname, i, "struct field index %u out of range",
                    (unsigned)in->a);
        }
        break;
      case LIR_ENUM_NEW:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ENUM) {
          ssa_issue(issues, fname, i, "enum.new requires an enum type");
        } else {
          const LangIrType *et = &mod->types[in->type];
          if (et->n_variants > 0u && et->variants == NULL) {
            ssa_issue(issues, fname, i, "enum type has null variant table");
          } else if (in->a >= et->n_variants) {
            ssa_issue(issues, fname, i, "enum variant %u out of range",
                      (unsigned)in->a);
          } else if (in->b != et->variants[in->a].n_payload) {
            ssa_issue(issues, fname, i, "enum.new payload count mismatch");
          }
        }
        break;
      case LIR_ENUM_TAG:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ENUM) {
          ssa_issue(issues, fname, i, "enum.tag requires an enum type");
        }
        break;
      case LIR_ENUM_PAYLOAD:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ENUM) {
          ssa_issue(issues, fname, i, "enum.payload requires an enum type");
        } else {
          const LangIrType *et = &mod->types[in->type];
          if (et->n_variants > 0u && et->variants == NULL) {
            ssa_issue(issues, fname, i, "enum type has null variant table");
          } else if (in->a >= et->n_variants) {
            ssa_issue(issues, fname, i, "enum variant %u out of range",
                      (unsigned)in->a);
          } else if (et->variants[in->a].n_payload > 0u &&
                     et->variants[in->a].payload_types == NULL) {
            ssa_issue(issues, fname, i,
                      "enum variant has null payload type table");
          } else if (in->b >= et->variants[in->a].n_payload) {
            ssa_issue(issues, fname, i, "enum payload index %u out of range",
                      (unsigned)in->b);
          }
        }
        break;
      case LIR_BOX_NEW:
      case LIR_BOX_GET:
      case LIR_BOX_SET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types ||
            in->type == LIR_T_VOID) {
          ssa_issue(issues, fname, i,
                    "box operation requires a non-void element type");
        }
        break;
      case LIR_BOX_FREE:
        if (in->type != LIR_T_I64) {
          ssa_issue(issues, fname, i, "box.free requires i64 handle type");
        }
        break;
      case LIR_RET:
        if (in->type == LANG_IR_NO_INDEX || in->type >= mod->n_types) {
          ssa_issue(issues, fname, i, "ret missing type");
        } else if (in->type != fn->ret_type) {
          ssa_issue(issues, fname, i,
                    "ret type does not match function return type");
        }
        break;
      default:
        break;
    }
  }
  for (uint32_t l = 0; l < fn->n_labels; l++) {
    if (label_pos[l] == LANG_IR_NO_INDEX) {
      ssa_issue(issues, fname, SIZE_MAX, "label L%u is never defined",
                (unsigned)l);
    }
  }
  free(label_pos);
  return (issues != NULL && issues->count > before) ? 1 : 0;
}

/* ---------------------------------------------------------------------- */
/* CFG construction                                                       */
/* ---------------------------------------------------------------------- */

void lang_ssa_cfg_free(LangSsaCfg *cfg) {
  if (cfg == NULL) {
    return;
  }
  for (size_t i = 0; i < cfg->n_blocks; i++) {
    free(cfg->blocks[i].succs);
    free(cfg->blocks[i].preds);
    free(cfg->blocks[i].entry_types);
  }
  free(cfg->blocks);
  free(cfg->rpo);
  memset(cfg, 0, sizeof(*cfg));
}

static int cfg_add_edge_raw(uint32_t **succs, size_t *n_succs,
                            size_t *cap_succs, uint32_t target) {
  return ssa_push_u32(succs, n_succs, cap_succs, target);
}

static int cfg_compute_rpo(LangSsaCfg *cfg) {
  size_t n = cfg->n_blocks;
  if (n == 0u) {
    cfg->rpo = NULL;
    cfg->n_rpo = 0u;
    cfg->n_unreachable = 0u;
    cfg->entry_block = LANG_SSA_NONE;
    return 0;
  }
  unsigned char *color = (unsigned char *)calloc(n, 1u);
  size_t *post = (size_t *)malloc(n * sizeof(size_t));
  size_t post_n = 0u;
  typedef struct Frame {
    uint32_t block;
    size_t edge;
  } Frame;
  Frame *stack = (Frame *)malloc(n * sizeof(Frame));
  if (color == NULL || post == NULL || stack == NULL) {
    free(color);
    free(post);
    free(stack);
    return -1;
  }
  size_t sp = 0u;
  stack[sp].block = cfg->entry_block;
  stack[sp].edge = 0u;
  sp++;
  color[cfg->entry_block] = 1u;
  while (sp > 0u) {
    Frame *f = &stack[sp - 1u];
    const LangSsaCfgBlock *blk = &cfg->blocks[f->block];
    if (f->edge < blk->n_succs) {
      uint32_t s = blk->succs[f->edge++];
      if (color[s] == 0u) {
        color[s] = 1u;
        stack[sp].block = s;
        stack[sp].edge = 0u;
        sp++;
      }
    } else {
      color[f->block] = 2u;
      post[post_n++] = (size_t)f->block;
      sp--;
    }
  }
  cfg->rpo = (uint32_t *)malloc(post_n * sizeof(uint32_t));
  if (cfg->rpo == NULL) {
    free(color);
    free(post);
    free(stack);
    return -1;
  }
  for (size_t i = 0; i < n; i++) {
    cfg->blocks[i].reachable = color[i] != 0u ? 1 : 0;
  }
  for (size_t i = 0; i < post_n; i++) {
    cfg->rpo[i] = (uint32_t)post[post_n - 1u - i];
  }
  cfg->n_rpo = post_n;
  cfg->n_unreachable = n - post_n;
  free(color);
  free(post);
  free(stack);
  return 0;
}

int lang_ssa_build_cfg(const LangIrModule *mod, size_t func_index,
                       LangSsaCfg *out, LangIrIssueList *issues) {
  if (out == NULL) {
    return 1;
  }
  memset(out, 0, sizeof(*out));
  if (issues == NULL) {
    return 1;
  }
  if (mod == NULL || func_index >= mod->n_funcs || mod->funcs == NULL) {
    ssa_issue(issues, "?", SIZE_MAX, "invalid function index %zu",
              func_index);
    return 1;
  }
  const LangIrFunction *fn = &mod->funcs[func_index];
  const char *fname = fn->name != NULL ? fn->name : "?";
  if (ssa_validate_structure(mod, func_index, fname, issues) != 0) {
    return 1;
  }
  out->func_index = func_index;
  out->entry_block = LANG_SSA_NONE;
  out->max_stack_depth = 0u;
  if (fn->is_extern || fn->n_instrs == 0u) {
    return 0;
  }
  size_t n = fn->n_instrs;
  size_t *starts = NULL;
  size_t n_starts = 0u;
  size_t cap_starts = 0u;
  if (ssa_reserve((void **)&starts, &cap_starts, 1u, sizeof(size_t)) != 0) {
    ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
    return 1;
  }
  starts[n_starts++] = 0u;
  for (size_t i = 0; i < n; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_LABEL && i > 0u && starts[n_starts - 1u] != i) {
      if (ssa_reserve((void **)&starts, &cap_starts, n_starts + 1u,
                      sizeof(size_t)) != 0) {
        free(starts);
        ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
        return 1;
      }
      starts[n_starts++] = i;
    }
    int term = in->op == LIR_JMP || in->op == LIR_JZ ||
               in->op == LIR_JNZ || in->op == LIR_RET;
    if (term && i + 1u < n && starts[n_starts - 1u] != i + 1u) {
      if (ssa_reserve((void **)&starts, &cap_starts, n_starts + 1u,
                      sizeof(size_t)) != 0) {
        free(starts);
        ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
        return 1;
      }
      starts[n_starts++] = i + 1u;
    }
  }
  out->blocks =
      (LangSsaCfgBlock *)calloc(n_starts, sizeof(LangSsaCfgBlock));
  if (out->blocks == NULL) {
    free(starts);
    ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
    return 1;
  }
  out->n_blocks = n_starts;
  out->entry_block = 0u;
  for (size_t b = 0; b < n_starts; b++) {
    LangSsaCfgBlock *blk = &out->blocks[b];
    blk->id = (uint32_t)b;
    blk->start = starts[b];
    blk->end = b + 1u < n_starts ? starts[b + 1u] : n;
    blk->reachable = 0;
    blk->entry_depth = LANG_SSA_DEPTH_UNKNOWN;
    blk->terminator = LIR_NOP;
    blk->has_terminator = 0;
    if (blk->end > blk->start) {
      const LangIrInstr *last = &fn->instrs[blk->end - 1u];
      if (last->op == LIR_JMP || last->op == LIR_JZ ||
          last->op == LIR_JNZ || last->op == LIR_RET) {
        blk->has_terminator = 1;
        blk->terminator = last->op;
      }
    }
  }
  uint32_t *label_block = NULL;
  if (fn->n_labels > 0u) {
    label_block =
        (uint32_t *)malloc((size_t)fn->n_labels * sizeof(uint32_t));
    if (label_block == NULL) {
      free(starts);
      lang_ssa_cfg_free(out);
      ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
      return 1;
    }
    for (uint32_t l = 0; l < fn->n_labels; l++) {
      label_block[l] = LANG_SSA_NONE;
    }
    for (size_t b = 0; b < n_starts; b++) {
      const LangSsaCfgBlock *blk = &out->blocks[b];
      for (size_t i = blk->start; i < blk->end; i++) {
        if (fn->instrs[i].op == LIR_LABEL &&
            fn->instrs[i].a < fn->n_labels) {
          label_block[fn->instrs[i].a] = (uint32_t)b;
        }
      }
    }
  }
  int failed = 0;
  for (size_t b = 0; b < n_starts && !failed; b++) {
    LangSsaCfgBlock *blk = &out->blocks[b];
    uint32_t *succs = NULL;
    size_t n_succs = 0u;
    size_t cap_succs = 0u;
    if (blk->end > blk->start) {
      const LangIrInstr *last = &fn->instrs[blk->end - 1u];
      if (last->op == LIR_JMP || last->op == LIR_JZ ||
          last->op == LIR_JNZ) {
        if (last->a >= fn->n_labels || label_block == NULL ||
            label_block[last->a] == LANG_SSA_NONE) {
          ssa_issue(issues, fname, blk->end - 1u,
                    "jump target label %u has no block", (unsigned)last->a);
          failed = 1;
          break;
        }
        if (cfg_add_edge_raw(&succs, &n_succs, &cap_succs,
                             label_block[last->a]) != 0) {
          failed = 1;
          break;
        }
        if (last->op != LIR_JMP && b + 1u < n_starts) {
          if (cfg_add_edge_raw(&succs, &n_succs, &cap_succs,
                               (uint32_t)(b + 1u)) != 0) {
            failed = 1;
            break;
          }
        }
      } else if (last->op != LIR_RET && b + 1u < n_starts) {
        if (cfg_add_edge_raw(&succs, &n_succs, &cap_succs,
                             (uint32_t)(b + 1u)) != 0) {
          failed = 1;
          break;
        }
      }
    } else if (b + 1u < n_starts) {
      if (cfg_add_edge_raw(&succs, &n_succs, &cap_succs,
                           (uint32_t)(b + 1u)) != 0) {
        failed = 1;
        break;
      }
    }
    sort_dedupe_u32(succs, &n_succs);
    blk->succs = succs;
    blk->n_succs = n_succs;
  }
  free(label_block);
  free(starts);
  if (failed) {
    lang_ssa_cfg_free(out);
    ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
    return 1;
  }
  /* Build predecessor lists in ascending source-block order. */
  for (size_t b = 0; b < out->n_blocks; b++) {
    for (size_t e = 0; e < out->blocks[b].n_succs; e++) {
      uint32_t s = out->blocks[b].succs[e];
      out->blocks[s].n_preds++;
    }
  }
  for (size_t s = 0; s < out->n_blocks; s++) {
    if (out->blocks[s].n_preds == 0u) {
      continue;
    }
    out->blocks[s].preds =
        (uint32_t *)malloc(out->blocks[s].n_preds * sizeof(uint32_t));
    if (out->blocks[s].preds == NULL) {
      lang_ssa_cfg_free(out);
      ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
      return 1;
    }
  }
  size_t *pred_fill = (size_t *)calloc(out->n_blocks, sizeof(size_t));
  if (pred_fill == NULL) {
    lang_ssa_cfg_free(out);
    ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
    return 1;
  }
  for (size_t b = 0; b < out->n_blocks; b++) {
    for (size_t e = 0; e < out->blocks[b].n_succs; e++) {
      uint32_t s = out->blocks[b].succs[e];
      out->blocks[s].preds[pred_fill[s]++] = (uint32_t)b;
    }
  }
  free(pred_fill);
  if (cfg_compute_rpo(out) != 0) {
    lang_ssa_cfg_free(out);
    ssa_issue(issues, fname, SIZE_MAX, "out of memory building CFG");
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Abstract stack / type / local-init validation                          */
/* ---------------------------------------------------------------------- */

typedef struct SsaValCtx {
  const LangIrModule *mod;
  const LangIrFunction *fn;
  const char *fname;
  LangIrIssueList *issues;
  LangSsaCfg *cfg;
  uint32_t *stack;
  size_t depth;
  size_t cap;
  int bad;
} SsaValCtx;

typedef struct SsaValState {
  int seen;
  int bad;
  uint32_t *types;
  size_t depth;
  unsigned char *init;
} SsaValState;

static int val_push(SsaValCtx *vc, uint32_t type, size_t at) {
  if (vc->depth >= 4096u) {
    ssa_issue(vc->issues, vc->fname, at,
              "abstract operand stack exceeds limit");
    vc->bad = 1;
    return 1;
  }
  if (ssa_reserve((void **)&vc->stack, &vc->cap, vc->depth + 1u,
                  sizeof(uint32_t)) != 0) {
    ssa_issue(vc->issues, vc->fname, at,
              "out of memory in SSA stack validation");
    vc->bad = 1;
    return 1;
  }
  vc->stack[vc->depth++] = type;
  if (vc->depth > (size_t)vc->cfg->max_stack_depth) {
    uint32_t d = vc->depth > UINT32_MAX ? UINT32_MAX : (uint32_t)vc->depth;
    vc->cfg->max_stack_depth = d;
  }
  return 0;
}

static int val_pop_any(SsaValCtx *vc, uint32_t *out, size_t at) {
  if (vc->depth == 0u) {
    ssa_issue(vc->issues, vc->fname, at, "operand stack underflow");
    vc->bad = 1;
    return 1;
  }
  vc->depth--;
  if (out != NULL) {
    *out = vc->stack[vc->depth];
  }
  return 0;
}

static int val_pop_type(SsaValCtx *vc, uint32_t want, size_t at) {
  uint32_t got = 0u;
  if (val_pop_any(vc, &got, at) != 0) {
    return 1;
  }
  if (got != want) {
    char gb[64];
    char wb[64];
    lang_ir_type_format(vc->mod, got, gb, sizeof(gb));
    lang_ir_type_format(vc->mod, want, wb, sizeof(wb));
    ssa_issue(vc->issues, vc->fname, at,
              "operand type mismatch: expected %s, found %s", wb, gb);
    vc->bad = 1;
    return 1;
  }
  return 0;
}

static int val_peek(SsaValCtx *vc, uint32_t *out, size_t at) {
  if (vc->depth == 0u) {
    ssa_issue(vc->issues, vc->fname, at, "operand stack underflow");
    vc->bad = 1;
    return 1;
  }
  *out = vc->stack[vc->depth - 1u];
  return 0;
}

static int val_require_integer(SsaValCtx *vc, uint32_t type, size_t at,
                               const char *what) {
  if (!lang_ir_type_is_integer(vc->mod, type)) {
    char tb[64];
    lang_ir_type_format(vc->mod, type, tb, sizeof(tb));
    ssa_issue(vc->issues, vc->fname, at,
              "%s requires an integer type, found %s", what, tb);
    vc->bad = 1;
    return 1;
  }
  return 0;
}

static int val_require_numeric(SsaValCtx *vc, uint32_t type, size_t at,
                               const char *what) {
  if (!lang_ir_type_is_numeric(vc->mod, type)) {
    char tb[64];
    lang_ir_type_format(vc->mod, type, tb, sizeof(tb));
    ssa_issue(vc->issues, vc->fname, at,
              "%s requires a numeric type, found %s", what, tb);
    vc->bad = 1;
    return 1;
  }
  return 0;
}

int lang_ssa_validate_cfg(const LangIrModule *mod, LangSsaCfg *cfg,
                          LangIrIssueList *issues) {
  if (mod == NULL || cfg == NULL || issues == NULL) {
    return 1;
  }
  if (cfg->func_index >= mod->n_funcs || mod->funcs == NULL) {
    ssa_issue(issues, "?", SIZE_MAX, "CFG has invalid function index %zu",
              cfg->func_index);
    return 1;
  }
  const LangIrFunction *fn = &mod->funcs[cfg->func_index];
  const char *fname = fn->name != NULL ? fn->name : "?";
  if (ssa_validate_structure(mod, cfg->func_index, fname, issues) != 0) {
    return 1;
  }
  if (cfg->n_blocks == 0u) {
    cfg->max_stack_depth = 0u;
    return 0;
  }
  if (cfg->blocks == NULL) {
    ssa_issue(issues, fname, SIZE_MAX, "CFG has null block table");
    return 1;
  }
  if (cfg->entry_block >= cfg->n_blocks) {
    ssa_issue(issues, fname, SIZE_MAX, "CFG entry block out of range");
    return 1;
  }
  for (size_t b = 0; b < cfg->n_blocks; b++) {
    const LangSsaCfgBlock *blk = &cfg->blocks[b];
    if (blk->start > blk->end || blk->end > fn->n_instrs) {
      ssa_issue(issues, fname, blk->start,
                "CFG block %zu has invalid instruction range", b);
      return 1;
    }
    if (blk->n_succs > 0u && blk->succs == NULL) {
      ssa_issue(issues, fname, blk->start,
                "CFG block %zu has null successor table", b);
      return 1;
    }
    for (size_t e = 0; e < blk->n_succs; e++) {
      if (blk->succs[e] >= cfg->n_blocks) {
        ssa_issue(issues, fname, blk->start,
                  "CFG block %zu successor out of range", b);
        return 1;
      }
    }
  }
  /* Repeated validation must be safe: release validation metadata from any
   * previous run and recompute from scratch so reruns neither leak entry
   * type arrays nor keep stale depths/types if the CFG was edited. */
  for (size_t b = 0; b < cfg->n_blocks; b++) {
    LangSsaCfgBlock *blk = &cfg->blocks[b];
    free(blk->entry_types);
    blk->entry_types = NULL;
    blk->n_entry_types = 0u;
    blk->entry_depth = LANG_SSA_DEPTH_UNKNOWN;
  }
  cfg->max_stack_depth = 0u;
  size_t before = issues->count;
  size_t n_blocks = cfg->n_blocks;
  size_t n_locals = fn->n_locals;
  size_t init_n = n_locals == 0u ? 1u : n_locals;
  SsaValState *states =
      (SsaValState *)calloc(n_blocks, sizeof(SsaValState));
  if (states == NULL) {
    ssa_issue(issues, fname, SIZE_MAX,
              "out of memory in SSA stack validation");
    return 1;
  }
  size_t *queue = NULL;
  size_t qlen = 0u;
  size_t qcap = 0u;
  size_t qhead = 0u;
  unsigned char *inq = (unsigned char *)calloc(n_blocks, 1u);
  unsigned char *work_init = (unsigned char *)calloc(init_n, 1u);
  SsaValCtx vc;
  memset(&vc, 0, sizeof(vc));
  vc.mod = mod;
  vc.fn = fn;
  vc.fname = fname;
  vc.issues = issues;
  vc.cfg = cfg;
  int oom = 0;
  if (inq == NULL || work_init == NULL) {
    oom = 1;
  }
  if (!oom) {
    /* Seed entry block with an empty stack and initialized parameters. */
    SsaValState *entry = &states[cfg->entry_block];
    entry->seen = 1;
    entry->init = (unsigned char *)calloc(init_n, 1u);
    if (entry->init == NULL) {
      oom = 1;
    } else {
      for (size_t i = 0; i < fn->n_params && i < n_locals; i++) {
        entry->init[i] = 1u;
      }
      cfg->blocks[cfg->entry_block].entry_depth = 0u;
      cfg->blocks[cfg->entry_block].entry_types = NULL;
      cfg->blocks[cfg->entry_block].n_entry_types = 0u;
      if (ssa_reserve((void **)&queue, &qcap, 1u, sizeof(size_t)) != 0) {
        oom = 1;
      } else {
        queue[qlen++] = (size_t)cfg->entry_block;
        inq[cfg->entry_block] = 1u;
      }
    }
  }
  if (oom) {
    free(inq);
    free(work_init);
    free(queue);
    for (size_t i = 0; i < n_blocks; i++) {
      free(states[i].types);
      free(states[i].init);
    }
    free(states);
    ssa_issue(issues, fname, SIZE_MAX,
              "out of memory in SSA stack validation");
    return 1;
  }
  while (qhead < qlen) {
    size_t bid = queue[qhead++];
    inq[bid] = 0u;
    SsaValState *st = &states[bid];
    if (st->bad || !st->seen) {
      continue;
    }
    const LangSsaCfgBlock *blk = &cfg->blocks[bid];
    if (blk->end == 0u || blk->end > fn->n_instrs || blk->start >= blk->end) {
      ssa_issue(issues, fname, blk->start,
                "CFG block %zu has invalid instruction range", bid);
      st->bad = 1;
      continue;
    }
    vc.depth = st->depth;
    if (ssa_reserve((void **)&vc.stack, &vc.cap, vc.depth == 0u ? 1u : vc.depth,
                    sizeof(uint32_t)) != 0) {
      ssa_issue(issues, fname, blk->start,
                "out of memory in SSA stack validation");
      vc.bad = 1;
      st->bad = 1;
      break;
    }
    for (size_t k = 0; k < st->depth; k++) {
      vc.stack[k] = st->types[k];
    }
    if (n_locals > 0u) {
      memcpy(work_init, st->init, n_locals);
    }
    vc.bad = 0;
    for (size_t i = blk->start; i < blk->end; i++) {
      const LangIrInstr *in = &fn->instrs[i];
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
        case LIR_PUSH_STR:
        case LIR_FN_ADDR:
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_LOAD_LOCAL:
          if (in->a >= n_locals || work_init[in->a] == 0u) {
            ssa_issue(issues, fname, i,
                      "local %u ('%s') read before initialization",
                      (unsigned)in->a,
                      (in->a < n_locals &&
                       fn->locals[in->a].name != NULL)
                          ? fn->locals[in->a].name
                          : "?");
            vc.bad = 1;
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_STORE_LOCAL:
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (in->a < n_locals) {
            work_init[in->a] = 1u;
          }
          break;
        case LIR_LOAD_GLOBAL:
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_STORE_GLOBAL:
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_ARRAY_NEW: {
          const LangIrType *t = &mod->types[in->type];
          for (uint32_t k = 0; k < in->a; k++) {
            if (val_pop_type(&vc, t->elem, i) != 0) {
              goto block_bad;
            }
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_ARRAY_GET: {
          const LangIrType *t = &mod->types[in->type];
          uint32_t idx_t = 0u;
          if (val_pop_any(&vc, &idx_t, i) != 0) {
            goto block_bad;
          }
          if (val_require_integer(&vc, idx_t, i, "array index") != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, t->elem, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_ARRAY_SET: {
          const LangIrType *t = &mod->types[in->type];
          uint32_t idx_t = 0u;
          if (val_pop_type(&vc, t->elem, i) != 0) {
            goto block_bad;
          }
          if (val_pop_any(&vc, &idx_t, i) != 0) {
            goto block_bad;
          }
          if (val_require_integer(&vc, idx_t, i, "array index") != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_STRUCT_NEW: {
          const LangIrType *t = &mod->types[in->type];
          for (uint32_t k = t->n_fields; k > 0u; k--) {
            if (val_pop_type(&vc, t->fields[k - 1u].type, i) != 0) {
              goto block_bad;
            }
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_STRUCT_GET: {
          const LangIrType *t = &mod->types[in->type];
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, t->fields[in->a].type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_STRUCT_SET: {
          const LangIrType *t = &mod->types[in->type];
          if (val_pop_type(&vc, t->fields[in->a].type, i) != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_ENUM_NEW: {
          const LangIrType *t = &mod->types[in->type];
          const LangIrVariant *v = &t->variants[in->a];
          for (uint32_t k = v->n_payload; k > 0u; k--) {
            if (val_pop_type(&vc, v->payload_types[k - 1u], i) != 0) {
              goto block_bad;
            }
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_ENUM_TAG: {
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, LIR_T_I32, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_ENUM_PAYLOAD: {
          const LangIrType *t = &mod->types[in->type];
          uint32_t pt = t->variants[in->a].payload_types[in->b];
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, pt, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_BOX_NEW: {
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_BOX_GET: {
          if (val_pop_type(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_BOX_SET: {
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_BOX_FREE: {
          if (val_pop_type(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_LADDR_LOCAL:
        case LIR_LADDR_GLOBAL: {
          if (val_push(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_LFIELD_ADDR: {
          if (val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_LARRAY_ADDR: {
          uint32_t idx_t = 0u;
          if (val_pop_any(&vc, &idx_t, i) != 0 ||
              val_require_integer(&vc, idx_t, i, "array index") != 0 ||
              val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_PTR_LOAD: {
          if (val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_PTR_STORE: {
          if (val_pop_type(&vc, in->type, i) != 0 ||
              val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_VIEW_NEW: {
          if (val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_VIEW_GET: {
          if (val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_VIEW_SET: {
          if (val_pop_type(&vc, in->type, i) != 0 ||
              val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_VIEW_TARGET: {
          if (val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, LIR_T_I64, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_VIEW_INDEX_ADDR:
        case LIR_VIEW_INDEX_GET:
        case LIR_VIEW_INDEX_SET: {
          uint32_t idx_t = 0u;
          uint32_t push_t = in->op == LIR_VIEW_INDEX_ADDR ? LIR_T_I64
                                                          : in->type;
          if (in->op == LIR_VIEW_INDEX_SET &&
              val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_pop_any(&vc, &idx_t, i) != 0 ||
              val_require_integer(&vc, idx_t, i, "view index") != 0 ||
              val_pop_type(&vc, LIR_T_I64, i) != 0 ||
              val_push(&vc, push_t, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_STR_LEN: {
          if (val_pop_type(&vc, LIR_T_STR, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, LIR_T_U32, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_STR_GET: {
          uint32_t idx_t = 0u;
          if (val_pop_any(&vc, &idx_t, i) != 0) {
            goto block_bad;
          }
          if (val_require_integer(&vc, idx_t, i, "string index") != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, LIR_T_STR, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, LIR_T_U32, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_CAST: {
          uint32_t src_t = 0u;
          if (val_pop_any(&vc, &src_t, i) != 0) {
            goto block_bad;
          }
          int src_ptr = src_t < mod->n_types &&
                        (mod->types[src_t].kind == LIR_T_STR ||
                         mod->types[src_t].kind == LIR_T_ARRAY ||
                         mod->types[src_t].kind == LIR_T_STRUCT ||
                         mod->types[src_t].kind == LIR_T_ENUM);
          int dst_ptr = in->type < mod->n_types &&
                        (mod->types[in->type].kind == LIR_T_STR ||
                         mod->types[in->type].kind == LIR_T_ARRAY ||
                         mod->types[in->type].kind == LIR_T_STRUCT ||
                         mod->types[in->type].kind == LIR_T_ENUM);
          int src_ok = lang_ir_type_is_numeric(mod, src_t) ||
                       src_t == LIR_T_BOOL || src_ptr ||
                       src_t == LIR_T_I64 || src_t == LIR_T_U64;
          int dst_ok = lang_ir_type_is_numeric(mod, in->type) ||
                       in->type == LIR_T_BOOL || dst_ptr;
          if (!src_ok || !dst_ok || (src_ptr && !dst_ptr &&
                                     in->type != LIR_T_I64 &&
                                     in->type != LIR_T_U64) ||
              (dst_ptr && !src_ptr && src_t != LIR_T_I64 &&
               src_t != LIR_T_U64)) {
            char sb[64];
            char db[64];
            lang_ir_type_format(mod, src_t, sb, sizeof(sb));
            lang_ir_type_format(mod, in->type, db, sizeof(db));
            ssa_issue(issues, fname, i,
                      "invalid cast from %s to %s", sb, db);
            vc.bad = 1;
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_NEG:
          if (val_require_numeric(&vc, in->type, i, "neg") != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_NOT:
          if (val_pop_type(&vc, LIR_T_BOOL, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, LIR_T_BOOL, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_BITNOT:
          if (val_require_integer(&vc, in->type, i, "bitnot") != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_ADD:
        case LIR_SUB:
        case LIR_MUL:
        case LIR_DIV: {
          int is_str_add = (in->op == LIR_ADD && in->type == LIR_T_STR);
          if (!is_str_add) {
            if (val_require_numeric(&vc, in->type, i,
                                    "arithmetic operator") != 0) {
              goto block_bad;
            }
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_MOD:
        case LIR_BITAND:
        case LIR_BITOR:
        case LIR_BITXOR:
        case LIR_SHL:
        case LIR_SHR:
          if (val_require_integer(&vc, in->type, i,
                                  "integer operator") != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_EQ:
        case LIR_NE: {
          int allowed = lang_ir_type_is_numeric(mod, in->type) ||
                        in->type == LIR_T_BOOL || in->type == LIR_T_STR;
          if (!allowed) {
            char tb[64];
            lang_ir_type_format(mod, in->type, tb, sizeof(tb));
            ssa_issue(issues, fname, i,
                      "equality comparison type is not supported: %s", tb);
            vc.bad = 1;
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, LIR_T_BOOL, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_LT:
        case LIR_LE:
        case LIR_GT:
        case LIR_GE: {
          int allowed = lang_ir_type_is_numeric(mod, in->type) ||
                        in->type == LIR_T_STR;
          if (!allowed) {
            char tb[64];
            lang_ir_type_format(mod, in->type, tb, sizeof(tb));
            ssa_issue(issues, fname, i,
                      "ordering comparison requires numeric or str operands: "
                      "%s",
                      tb);
            vc.bad = 1;
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_pop_type(&vc, in->type, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, LIR_T_BOOL, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_DUP: {
          uint32_t top = 0u;
          if (val_peek(&vc, &top, i) != 0) {
            goto block_bad;
          }
          if (val_push(&vc, top, i) != 0) {
            goto block_bad;
          }
          break;
        }
        case LIR_POP:
          if (val_pop_any(&vc, NULL, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_JMP:
          break;
        case LIR_JZ:
        case LIR_JNZ:
          if (val_pop_type(&vc, LIR_T_BOOL, i) != 0) {
            goto block_bad;
          }
          break;
        case LIR_CALL: {
          const LangIrFunction *callee = &mod->funcs[in->a];
          for (size_t k = callee->n_params; k > 0u; k--) {
            if (val_pop_type(&vc, callee->param_types[k - 1u], i) != 0) {
              goto block_bad;
            }
          }
          if (callee->ret_type != LIR_T_VOID) {
            if (val_push(&vc, callee->ret_type, i) != 0) {
              goto block_bad;
            }
          }
          break;
        }
        case LIR_CALL_INDIRECT: {
          if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
            ssa_issue(issues, fname, i,
                      "call.indirect requires a function type");
            goto block_bad;
          }
          const LangIrType *ft = &mod->types[in->a];
          for (uint32_t k = in->b; k > 0u; k--) {
            if (val_pop_type(&vc, ft->fn_params[k - 1u], i) != 0) {
              goto block_bad;
            }
          }
          if (val_pop_type(&vc, in->a, i) != 0) {
            goto block_bad;
          }
          if (ft->fn_ret != LIR_T_VOID) {
            if (val_push(&vc, ft->fn_ret, i) != 0) {
              goto block_bad;
            }
          }
          break;
        }
        case LIR_CALL_BUILTIN: {
          for (uint32_t k = in->b; k > 0u; k--) {
            uint32_t want = lang_ir_builtin_arg_type(in->a, k - 1u);
            if (val_pop_type(&vc, want, i) != 0) {
              goto block_bad;
            }
          }
          uint32_t rt = lang_ir_builtin_ret_type(in->a);
          if (rt != LIR_T_VOID) {
            if (val_push(&vc, rt, i) != 0) {
              goto block_bad;
            }
          }
          break;
        }
        case LIR_RET:
          if (in->type != LIR_T_VOID) {
            if (val_pop_type(&vc, in->type, i) != 0) {
              goto block_bad;
            }
          }
          break;
        default:
          ssa_issue(issues, fname, i, "unhandled opcode in SSA validation");
          vc.bad = 1;
          goto block_bad;
      }
    }
    if (!blk->has_terminator && blk->end == fn->n_instrs) {
      ssa_issue(issues, fname, blk->end - 1u,
                "control falls off end of function");
      vc.bad = 1;
      goto block_bad;
    }
    if (blk->has_terminator &&
        (blk->terminator == LIR_JZ || blk->terminator == LIR_JNZ) &&
        blk->end == fn->n_instrs) {
      ssa_issue(issues, fname, blk->end - 1u,
                "conditional jump falls off end of function");
      vc.bad = 1;
      goto block_bad;
    }
    /* Propagate to successors. */
    for (size_t e = 0; e < blk->n_succs; e++) {
      uint32_t sid = blk->succs[e];
      if (sid >= n_blocks) {
        ssa_issue(issues, fname, blk->end - 1u,
                  "CFG successor %u out of range", (unsigned)sid);
        goto block_bad;
      }
      SsaValState *dst = &states[sid];
      if (dst->bad) {
        continue;
      }
      if (!dst->seen) {
        dst->seen = 1;
        dst->depth = vc.depth;
        dst->init = (unsigned char *)calloc(init_n, 1u);
        if (dst->init == NULL) {
          oom = 1;
          break;
        }
        if (vc.depth > 0u) {
          dst->types =
              (uint32_t *)malloc(vc.depth * sizeof(uint32_t));
          cfg->blocks[sid].entry_types =
              (uint32_t *)malloc(vc.depth * sizeof(uint32_t));
          if (dst->types == NULL ||
              cfg->blocks[sid].entry_types == NULL) {
            oom = 1;
            break;
          }
          memcpy(dst->types, vc.stack, vc.depth * sizeof(uint32_t));
          memcpy(cfg->blocks[sid].entry_types, vc.stack,
                 vc.depth * sizeof(uint32_t));
        } else {
          dst->types = NULL;
          cfg->blocks[sid].entry_types = NULL;
        }
        cfg->blocks[sid].entry_depth = (uint32_t)vc.depth;
        cfg->blocks[sid].n_entry_types = vc.depth;
        if (n_locals > 0u) {
          memcpy(dst->init, work_init, n_locals);
        }
        if (ssa_reserve((void **)&queue, &qcap, qlen + 1u,
                        sizeof(size_t)) != 0) {
          oom = 1;
          break;
        }
        queue[qlen++] = (size_t)sid;
        inq[sid] = 1u;
        continue;
      }
      /* Merge into a previously seen block. */
      if (dst->depth != vc.depth) {
        ssa_issue(issues, fname, cfg->blocks[sid].start,
                  "stack depth mismatch at control-flow join: %zu vs %zu",
                  dst->depth, vc.depth);
        dst->bad = 1;
        vc.bad = 1;
        continue;
      }
      int mismatch = 0;
      for (size_t k = 0; k < dst->depth; k++) {
        if (dst->types[k] != vc.stack[k]) {
          char ab[64];
          char bb[64];
          lang_ir_type_format(mod, dst->types[k], ab, sizeof(ab));
          lang_ir_type_format(mod, vc.stack[k], bb, sizeof(bb));
          ssa_issue(issues, fname, cfg->blocks[sid].start,
                    "stack type mismatch at control-flow join: %s vs %s",
                    ab, bb);
          mismatch = 1;
          break;
        }
      }
      if (mismatch) {
        dst->bad = 1;
        vc.bad = 1;
        continue;
      }
      int changed = 0;
      for (size_t k = 0; k < n_locals; k++) {
        if (dst->init[k] != 0u && work_init[k] == 0u) {
          dst->init[k] = 0u;
          changed = 1;
        }
      }
      if (changed && inq[sid] == 0u) {
        if (ssa_reserve((void **)&queue, &qcap, qlen + 1u,
                        sizeof(size_t)) != 0) {
          oom = 1;
          break;
        }
        queue[qlen++] = (size_t)sid;
        inq[sid] = 1u;
      }
    }
  block_bad:
    if (vc.bad) {
      st->bad = 1;
    }
    if (oom) {
      break;
    }
  }
  if (oom) {
    ssa_issue(issues, fname, SIZE_MAX,
              "out of memory in SSA stack validation");
  }
  for (size_t i = 0; i < n_blocks; i++) {
    free(states[i].types);
    free(states[i].init);
  }
  free(states);
  free(queue);
  free(inq);
  free(work_init);
  free(vc.stack);
  return issues->count > before ? 1 : 0;
}

/* ---------------------------------------------------------------------- */
/* SSA construction (Braun-style on-demand phis, deterministic RPO order)  */
/* ---------------------------------------------------------------------- */

typedef struct SsaDefEntry {
  uint32_t var;
  uint32_t val;
} SsaDefEntry;

typedef struct SsaDefMap {
  SsaDefEntry *items;
  size_t count;
  size_t cap;
} SsaDefMap;

typedef struct SsaPendingPhi {
  uint32_t var;
  uint32_t phi;
} SsaPendingPhi;

typedef struct SsaPendingList {
  SsaPendingPhi *items;
  size_t count;
  size_t cap;
} SsaPendingList;

typedef struct SsaBuilder {
  const LangIrModule *mod;
  const LangIrFunction *fn;
  LangSsaFunction *out;
  const char *fname;
  LangIrIssueList *issues;
  size_t n_vars;
  SsaDefMap *defs;
  unsigned char *sealed;
  unsigned char *processed;
  size_t *remaining_preds;
  SsaPendingList *pending;
  size_t *block_phi_cap;
  uint32_t *param_vregs;
  uint32_t *stack;
  size_t stack_cap;
  size_t vreg_cap;
  size_t phi_cap;
  size_t instr_cap;
  uint32_t cur_instr;
  int read_depth;
  int failed;
} SsaBuilder;

static int defmap_get(const SsaDefMap *m, uint32_t var, uint32_t *out) {
  for (size_t i = 0; i < m->count; i++) {
    if (m->items[i].var == var) {
      *out = m->items[i].val;
      return 1;
    }
  }
  return 0;
}

static int defmap_set(SsaDefMap *m, uint32_t var, uint32_t val) {
  for (size_t i = 0; i < m->count; i++) {
    if (m->items[i].var == var) {
      m->items[i].val = val;
      return 0;
    }
  }
  if (ssa_reserve((void **)&m->items, &m->cap, m->count + 1u,
                  sizeof(SsaDefEntry)) != 0) {
    return -1;
  }
  m->items[m->count].var = var;
  m->items[m->count].val = val;
  m->count++;
  return 0;
}

static void builder_oom(SsaBuilder *b) {
  if (!b->failed) {
    b->failed = 1;
    ssa_issue(b->issues, b->fname,
              b->cur_instr == UINT32_MAX ? SIZE_MAX : (size_t)b->cur_instr,
              "out of memory during SSA extraction");
  }
}

static void builder_fail(SsaBuilder *b, const char *msg) {
  if (!b->failed) {
    b->failed = 1;
    ssa_issue(b->issues, b->fname,
              b->cur_instr == UINT32_MAX ? SIZE_MAX : (size_t)b->cur_instr,
              "%s", msg);
  }
}

static uint32_t builder_new_vreg(SsaBuilder *b, uint32_t type,
                                 LangSsaValueKind kind, uint32_t local,
                                 uint32_t def_block, uint32_t def_instr,
                                 uint32_t def_phi, uint32_t line,
                                 uint32_t col) {
  if (b->failed) {
    return LANG_SSA_NONE;
  }
  if (b->out->n_vregs >= (size_t)UINT32_MAX) {
    builder_fail(b, "too many virtual registers");
    return LANG_SSA_NONE;
  }
  if (ssa_reserve((void **)&b->out->vregs, &b->vreg_cap,
                  b->out->n_vregs + 1u, sizeof(LangSsaVReg)) != 0) {
    builder_oom(b);
    return LANG_SSA_NONE;
  }
  uint32_t id = (uint32_t)b->out->n_vregs;
  LangSsaVReg *v = &b->out->vregs[b->out->n_vregs];
  memset(v, 0, sizeof(*v));
  v->id = id;
  v->type = type;
  v->kind = kind;
  v->local = local;
  v->def_block = def_block;
  v->def_instr = def_instr;
  v->def_phi = def_phi;
  v->line = line;
  v->col = col;
  v->size_bytes = lang_ssa_type_size_bytes(b->mod, type);
  b->out->n_vregs++;
  return id;
}

static uint32_t builder_new_phi(SsaBuilder *b, uint32_t block, uint32_t var,
                                uint32_t type, uint32_t line, uint32_t col) {
  (void)var;
  if (b->failed) {
    return LANG_SSA_NONE;
  }
  if (b->out->n_phis >= (size_t)UINT32_MAX) {
    builder_fail(b, "too many phi nodes");
    return LANG_SSA_NONE;
  }
  uint32_t phi_idx = (uint32_t)b->out->n_phis;
  uint32_t dest = builder_new_vreg(b, type, LANG_SSA_VALUE_PHI, LANG_SSA_NONE,
                                   block, LANG_SSA_NONE, phi_idx, line, col);
  if (b->failed) {
    return LANG_SSA_NONE;
  }
  if (ssa_reserve((void **)&b->out->phis, &b->phi_cap,
                  b->out->n_phis + 1u, sizeof(LangSsaPhi)) != 0) {
    builder_oom(b);
    return LANG_SSA_NONE;
  }
  size_t npreds = b->out->blocks[block].n_preds;
  uint32_t *preds = NULL;
  uint32_t *operands = NULL;
  if (npreds > 0u) {
    preds = (uint32_t *)malloc(npreds * sizeof(uint32_t));
    operands = (uint32_t *)malloc(npreds * sizeof(uint32_t));
    if (preds == NULL || operands == NULL) {
      free(preds);
      free(operands);
      builder_oom(b);
      return LANG_SSA_NONE;
    }
    memcpy(preds, b->out->blocks[block].preds, npreds * sizeof(uint32_t));
    for (size_t k = 0; k < npreds; k++) {
      operands[k] = LANG_SSA_NONE;
    }
  }
  LangSsaPhi *phi = &b->out->phis[phi_idx];
  memset(phi, 0, sizeof(*phi));
  phi->dest = dest;
  phi->type = type;
  phi->block = block;
  phi->preds = preds;
  phi->operands = operands;
  phi->n_args = npreds;
  phi->line = line;
  phi->col = col;
  b->out->n_phis++;
  LangSsaBlock *blk = &b->out->blocks[block];
  if (ssa_reserve((void **)&blk->phis, &b->block_phi_cap[block],
                  blk->n_phis + 1u, sizeof(uint32_t)) != 0) {
    builder_oom(b);
    return LANG_SSA_NONE;
  }
  blk->phis[blk->n_phis++] = phi_idx;
  return phi_idx;
}

static uint32_t read_var(SsaBuilder *b, uint32_t block, uint32_t var,
                         uint32_t type, uint32_t line, uint32_t col);

static void fill_phi(SsaBuilder *b, uint32_t phi_idx, uint32_t var,
                     uint32_t type, uint32_t line, uint32_t col) {
  if (b->failed) {
    return;
  }
  size_t n_args = b->out->phis[phi_idx].n_args;
  for (size_t k = 0; k < n_args; k++) {
    if (b->failed) {
      return;
    }
    uint32_t pred = b->out->phis[phi_idx].preds[k];
    uint32_t val = read_var(b, pred, var, type, line, col);
    if (b->failed) {
      return;
    }
    b->out->phis[phi_idx].operands[k] = val;
  }
}

static uint32_t read_var(SsaBuilder *b, uint32_t block, uint32_t var,
                         uint32_t type, uint32_t line, uint32_t col) {
  if (b->failed) {
    return LANG_SSA_NONE;
  }
  uint32_t val = LANG_SSA_NONE;
  if (defmap_get(&b->defs[block], var, &val)) {
    return val;
  }
  if (b->read_depth > 4096) {
    builder_fail(b, "SSA variable resolution recursion limit exceeded");
    return LANG_SSA_NONE;
  }
  b->read_depth++;
  uint32_t result = LANG_SSA_NONE;
  if (!b->sealed[block]) {
    uint32_t phi_idx = builder_new_phi(b, block, var, type, line, col);
    if (!b->failed) {
      uint32_t phi = b->out->phis[phi_idx].dest;
      if (defmap_set(&b->defs[block], var, phi) != 0) {
        builder_oom(b);
      } else {
        SsaPendingList *pl = &b->pending[block];
        if (ssa_reserve((void **)&pl->items, &pl->cap, pl->count + 1u,
                        sizeof(SsaPendingPhi)) != 0) {
          builder_oom(b);
        } else {
          pl->items[pl->count].var = var;
          pl->items[pl->count].phi = phi_idx;
          pl->count++;
          result = phi;
        }
      }
    }
  } else {
    size_t np = b->out->blocks[block].n_preds;
    if (np == 0u) {
      builder_fail(b, "SSA value has no reaching definition");
    } else if (np == 1u) {
      uint32_t pred = b->out->blocks[block].preds[0];
      uint32_t pv = read_var(b, pred, var, type, line, col);
      if (!b->failed && pv != LANG_SSA_NONE) {
        if (defmap_set(&b->defs[block], var, pv) != 0) {
          builder_oom(b);
        } else {
          result = pv;
        }
      }
    } else {
      uint32_t phi_idx = builder_new_phi(b, block, var, type, line, col);
      if (!b->failed) {
        uint32_t phi = b->out->phis[phi_idx].dest;
        if (defmap_set(&b->defs[block], var, phi) != 0) {
          builder_oom(b);
        } else {
          fill_phi(b, phi_idx, var, type, line, col);
          if (!b->failed) {
            result = phi;
          }
        }
      }
    }
  }
  b->read_depth--;
  return b->failed ? LANG_SSA_NONE : result;
}

static void seal_block(SsaBuilder *b, uint32_t block) {
  if (b->failed || b->sealed[block]) {
    return;
  }
  b->sealed[block] = 1u;
  SsaPendingList *pl = &b->pending[block];
  for (size_t i = 0; i < pl->count; i++) {
    if (b->failed) {
      return;
    }
    uint32_t phi_idx = pl->items[i].phi;
    uint32_t var = pl->items[i].var;
    uint32_t type = b->out->phis[phi_idx].type;
    uint32_t line = b->out->phis[phi_idx].line;
    uint32_t col = b->out->phis[phi_idx].col;
    /* Avoid refilling if a recursive path already filled this phi. */
    if (b->out->phis[phi_idx].operands != NULL &&
        b->out->phis[phi_idx].operands[0] != LANG_SSA_NONE) {
      continue;
    }
    fill_phi(b, phi_idx, var, type, line, col);
  }
}

static uint32_t trap_flags_for(const LangIrModule *mod,
                               const LangIrInstr *in) {
  uint32_t flags = 0u;
  switch (in->op) {
    case LIR_ARRAY_GET:
    case LIR_ARRAY_SET:
    case LIR_STR_GET:
      flags |= LANG_SSA_TRAP_BOUNDS;
      break;
    case LIR_ADD:
    case LIR_SUB:
    case LIR_MUL:
    case LIR_NEG:
      if (lang_ir_type_is_integer(mod, in->type)) {
        flags |= LANG_SSA_TRAP_OVERFLOW;
      }
      break;
    case LIR_DIV:
    case LIR_MOD:
      if (lang_ir_type_is_integer(mod, in->type)) {
        flags |= LANG_SSA_TRAP_DIVZERO;
        if (lang_ir_type_is_signed(mod, in->type)) {
          flags |= LANG_SSA_TRAP_OVERFLOW;
        }
      }
      break;
    case LIR_CAST:
      flags |= LANG_SSA_TRAP_OVERFLOW;
      break;
    case LIR_CALL_BUILTIN:
      if (in->a == (uint32_t)LIR_B_ASSERT) {
        flags |= LANG_SSA_TRAP_ASSERT;
      } else if (in->a == (uint32_t)LIR_B_CONTRACT) {
        flags |= LANG_SSA_TRAP_CONTRACT;
      }
      break;
    default:
      break;
  }
  return flags;
}

static int builder_append_instr(SsaBuilder *b, uint32_t block, size_t src,
                                const LangIrInstr *in, uint32_t result_type,
                                int has_result, const uint32_t *uses,
                                size_t n_uses) {
  if (b->failed) {
    return -1;
  }
  if (b->out->n_instrs >= (size_t)UINT32_MAX) {
    builder_fail(b, "too many register instructions");
    return -1;
  }
  if (ssa_reserve((void **)&b->out->instrs, &b->instr_cap,
                  b->out->n_instrs + 1u, sizeof(LangSsaInstr)) != 0) {
    builder_oom(b);
    return -1;
  }
  uint32_t idx = (uint32_t)b->out->n_instrs;
  uint32_t dest = LANG_SSA_NONE;
  if (has_result) {
    dest = builder_new_vreg(b, result_type, LANG_SSA_VALUE_TEMP,
                            LANG_SSA_NONE, block, idx, LANG_SSA_NONE,
                            in->line, in->col);
    if (b->failed) {
      return -1;
    }
  }
  uint32_t *use_copy = NULL;
  if (n_uses > 0u) {
    use_copy = (uint32_t *)malloc(n_uses * sizeof(uint32_t));
    if (use_copy == NULL) {
      builder_oom(b);
      return -1;
    }
    memcpy(use_copy, uses, n_uses * sizeof(uint32_t));
  }
  LangSsaInstr *dst = &b->out->instrs[idx];
  memset(dst, 0, sizeof(*dst));
  dst->op = in->op;
  dst->type = in->type;
  dst->a = in->a;
  dst->b = in->b;
  dst->i64 = in->i64;
  dst->u64 = in->u64;
  dst->f64 = in->f64;
  dst->line = in->line;
  dst->col = in->col;
  dst->dest = dest;
  dst->uses = use_copy;
  dst->n_uses = n_uses;
  dst->block = block;
  dst->src_instr = (uint32_t)src;
  dst->trap_flags = trap_flags_for(b->mod, in);
  b->out->n_instrs++;
  return (int)idx;
}

static int builder_stack_push(SsaBuilder *b, uint32_t block, uint32_t vreg,
                              uint32_t *depth) {
  if (b->failed) {
    return -1;
  }
  if ((size_t)*depth >= b->stack_cap) {
    builder_fail(b, "SSA operand stack overflow");
    return -1;
  }
  uint32_t slot = *depth;
  b->stack[slot] = vreg;
  *depth = slot + 1u;
  uint32_t var = (uint32_t)(b->fn->n_locals + (size_t)slot);
  if (defmap_set(&b->defs[block], var, vreg) != 0) {
    builder_oom(b);
    return -1;
  }
  return 0;
}

static int translate_block(SsaBuilder *b, uint32_t sb) {
  const LangIrModule *mod = b->mod;
  const LangIrFunction *fn = b->fn;
  LangSsaFunction *out = b->out;
  uint32_t cfg_id = out->cfg.rpo[sb];
  const LangSsaCfgBlock *cb = &out->cfg.blocks[cfg_id];
  uint32_t line0 = 0u;
  uint32_t col0 = 0u;
  if (cb->start < fn->n_instrs) {
    line0 = fn->instrs[cb->start].line;
    col0 = fn->instrs[cb->start].col;
  }
  uint32_t depth = (uint32_t)cb->entry_depth;
  if ((size_t)depth > b->stack_cap) {
    builder_fail(b, "SSA entry stack depth exceeds validated maximum");
    return -1;
  }
  for (uint32_t slot = 0; slot < depth; slot++) {
    uint32_t type = cb->entry_types[slot];
    uint32_t var = (uint32_t)(fn->n_locals + (size_t)slot);
    b->cur_instr = cb->start < fn->n_instrs ? (uint32_t)cb->start : 0u;
    uint32_t vreg = read_var(b, sb, var, type, line0, col0);
    if (b->failed) {
      return -1;
    }
    b->stack[slot] = vreg;
  }
  for (size_t i = cb->start; i < cb->end; i++) {
    if (b->failed) {
      return -1;
    }
    const LangIrInstr *in = &fn->instrs[i];
    b->cur_instr = (uint32_t)i;
    switch (in->op) {
      case LIR_NOP:
      case LIR_LABEL:
        break;
      case LIR_LOAD_LOCAL: {
        uint32_t type = in->type;
        uint32_t v =
            read_var(b, sb, in->a, type, in->line, in->col);
        if (b->failed) {
          return -1;
        }
        if (builder_stack_push(b, sb, v, &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_STORE_LOCAL: {
        if (depth == 0u) {
          builder_fail(b, "SSA local store operand stack underflow");
          return -1;
        }
        depth--;
        uint32_t v = b->stack[depth];
        if (defmap_set(&b->defs[sb], in->a, v) != 0) {
          builder_oom(b);
          return -1;
        }
        break;
      }
      case LIR_DUP: {
        if (depth == 0u) {
          builder_fail(b, "SSA dup operand stack underflow");
          return -1;
        }
        uint32_t top = b->stack[depth - 1u];
        if (builder_stack_push(b, sb, top, &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_POP:
        if (depth == 0u) {
          builder_fail(b, "SSA pop operand stack underflow");
          return -1;
        }
        depth--;
        break;
      case LIR_PUSH_I32:
      case LIR_PUSH_I64:
      case LIR_PUSH_U32:
      case LIR_PUSH_U64:
      case LIR_PUSH_BOOL:
      case LIR_PUSH_F64:
      case LIR_PUSH_STR:
      case LIR_FN_ADDR: {
        int ridx = builder_append_instr(b, sb, i, in, in->type, 1, NULL, 0u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_LOAD_GLOBAL: {
        int ridx = builder_append_instr(b, sb, i, in, in->type, 1, NULL, 0u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_STORE_GLOBAL: {
        if (depth < 1u) {
          builder_fail(b, "SSA store.global operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        if (builder_append_instr(b, sb, i, in, in->type, 0, &use, 1u) < 0) {
          return -1;
        }
        break;
      }
      case LIR_ARRAY_NEW: {
        uint32_t n = in->a;
        if (depth < n) {
          builder_fail(b, "SSA array.new operand stack underflow");
          return -1;
        }
        uint32_t base = depth - n;
        int ridx = builder_append_instr(b, sb, i, in, in->type, 1,
                                        b->stack + base, n);
        if (ridx < 0) {
          return -1;
        }
        depth = base;
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_ARRAY_GET: {
        if (depth < 2u) {
          builder_fail(b, "SSA array.get operand stack underflow");
          return -1;
        }
        uint32_t uses[2];
        uses[0] = b->stack[depth - 2u];
        uses[1] = b->stack[depth - 1u];
        depth -= 2u;
        uint32_t elem = mod->types[in->type].elem;
        int ridx = builder_append_instr(b, sb, i, in, elem, 1, uses, 2u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_ARRAY_SET: {
        if (depth < 3u) {
          builder_fail(b, "SSA array.set operand stack underflow");
          return -1;
        }
        uint32_t uses[3];
        uses[0] = b->stack[depth - 3u];
        uses[1] = b->stack[depth - 2u];
        uses[2] = b->stack[depth - 1u];
        depth -= 3u;
        int ridx = builder_append_instr(b, sb, i, in, in->type, 1, uses, 3u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_STRUCT_NEW: {
        uint32_t n = in->a;
        if (depth < n) {
          builder_fail(b, "SSA struct.new operand stack underflow");
          return -1;
        }
        uint32_t base = depth - n;
        int ridx = builder_append_instr(b, sb, i, in, in->type, 1,
                                        b->stack + base, n);
        if (ridx < 0) {
          return -1;
        }
        depth = base;
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_STRUCT_GET: {
        if (depth < 1u) {
          builder_fail(b, "SSA struct.get operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        uint32_t ft = mod->types[in->type].fields[in->a].type;
        int ridx = builder_append_instr(b, sb, i, in, ft, 1, &use, 1u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_STRUCT_SET: {
        if (depth < 2u) {
          builder_fail(b, "SSA struct.set operand stack underflow");
          return -1;
        }
        uint32_t uses[2];
        uses[0] = b->stack[depth - 2u];
        uses[1] = b->stack[depth - 1u];
        depth -= 2u;
        int ridx = builder_append_instr(b, sb, i, in, in->type, 1, uses, 2u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_ENUM_NEW: {
        uint32_t n = in->b;
        if (depth < n) {
          builder_fail(b, "SSA enum.new operand stack underflow");
          return -1;
        }
        uint32_t base = depth - n;
        int ridx = builder_append_instr(b, sb, i, in, in->type, 1,
                                        b->stack + base, n);
        if (ridx < 0) {
          return -1;
        }
        depth = base;
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_ENUM_TAG: {
        if (depth < 1u) {
          builder_fail(b, "SSA enum.tag operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        int ridx =
            builder_append_instr(b, sb, i, in, LIR_T_I32, 1, &use, 1u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_ENUM_PAYLOAD: {
        if (depth < 1u) {
          builder_fail(b, "SSA enum.payload operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        uint32_t pt =
            mod->types[in->type].variants[in->a].payload_types[in->b];
        int ridx = builder_append_instr(b, sb, i, in, pt, 1, &use, 1u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_BOX_NEW: {
        if (depth < 1u) {
          builder_fail(b, "SSA box.new operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        int ridx = builder_append_instr(b, sb, i, in, LIR_T_I64, 1, &use, 1u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_BOX_GET: {
        if (depth < 1u) {
          builder_fail(b, "SSA box.get operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        int ridx =
            builder_append_instr(b, sb, i, in, in->type, 1, &use, 1u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_BOX_SET: {
        if (depth < 2u) {
          builder_fail(b, "SSA box.set operand stack underflow");
          return -1;
        }
        uint32_t uses[2];
        uses[0] = b->stack[depth - 2u];
        uses[1] = b->stack[depth - 1u];
        depth -= 2u;
        int ridx = builder_append_instr(b, sb, i, in, LIR_T_I64, 1, uses, 2u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_BOX_FREE: {
        if (depth < 1u) {
          builder_fail(b, "SSA box.free operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        if (builder_append_instr(b, sb, i, in, LIR_T_I64, 0, &use, 1u) < 0) {
          return -1;
        }
        break;
      }
      case LIR_STR_LEN: {
        if (depth < 1u) {
          builder_fail(b, "SSA str.len operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        int ridx =
            builder_append_instr(b, sb, i, in, LIR_T_U32, 1, &use, 1u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_STR_GET: {
        if (depth < 2u) {
          builder_fail(b, "SSA str.get operand stack underflow");
          return -1;
        }
        uint32_t uses[2];
        uses[0] = b->stack[depth - 2u];
        uses[1] = b->stack[depth - 1u];
        depth -= 2u;
        int ridx =
            builder_append_instr(b, sb, i, in, LIR_T_U32, 1, uses, 2u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_CAST:
      case LIR_NEG:
      case LIR_NOT:
      case LIR_BITNOT: {
        if (depth < 1u) {
          builder_fail(b, "SSA unary operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        int ridx =
            builder_append_instr(b, sb, i, in, in->type, 1, &use, 1u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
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
      case LIR_GE: {
        if (depth < 2u) {
          builder_fail(b, "SSA binary operand stack underflow");
          return -1;
        }
        uint32_t uses[2];
        uses[0] = b->stack[depth - 2u];
        uses[1] = b->stack[depth - 1u];
        depth -= 2u;
        int is_cmp = in->op == LIR_EQ || in->op == LIR_NE ||
                     in->op == LIR_LT || in->op == LIR_LE ||
                     in->op == LIR_GT || in->op == LIR_GE;
        uint32_t rt = is_cmp ? LIR_T_BOOL : in->type;
        int ridx = builder_append_instr(b, sb, i, in, rt, 1, uses, 2u);
        if (ridx < 0) {
          return -1;
        }
        if (builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_JMP:
        if (builder_append_instr(b, sb, i, in, LIR_T_VOID, 0, NULL, 0u) < 0) {
          return -1;
        }
        break;
      case LIR_JZ:
      case LIR_JNZ: {
        if (depth < 1u) {
          builder_fail(b, "SSA branch operand stack underflow");
          return -1;
        }
        uint32_t use = b->stack[depth - 1u];
        depth--;
        if (builder_append_instr(b, sb, i, in, LIR_T_VOID, 0, &use, 1u) < 0) {
          return -1;
        }
        break;
      }
      case LIR_CALL: {
        const LangIrFunction *callee = &mod->funcs[in->a];
        size_t n = callee->n_params;
        if ((size_t)depth < n) {
          builder_fail(b, "SSA call operand stack underflow");
          return -1;
        }
        uint32_t base = (uint32_t)((size_t)depth - n);
        int has_result = callee->ret_type != LIR_T_VOID;
        int ridx = builder_append_instr(b, sb, i, in, callee->ret_type,
                                        has_result, b->stack + base, n);
        if (ridx < 0) {
          return -1;
        }
        depth = base;
        if (has_result &&
            builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_CALL_INDIRECT: {
        if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
          builder_fail(b, "SSA call.indirect requires a function type");
          return -1;
        }
        const LangIrType *ft = &mod->types[in->a];
        size_t n = (size_t)in->b + 1u;
        if ((size_t)depth < n || in->b != ft->n_fn_params) {
          builder_fail(b, "SSA indirect call operand stack underflow");
          return -1;
        }
        uint32_t base = (uint32_t)((size_t)depth - n);
        int has_result = ft->fn_ret != LIR_T_VOID;
        int ridx = builder_append_instr(b, sb, i, in, ft->fn_ret,
                                        has_result, b->stack + base, n);
        if (ridx < 0) {
          return -1;
        }
        depth = base;
        if (has_result &&
            builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        size_t n = (size_t)in->b;
        if ((size_t)depth < n) {
          builder_fail(b, "SSA builtin call operand stack underflow");
          return -1;
        }
        uint32_t base = (uint32_t)((size_t)depth - n);
        uint32_t rt = lang_ir_builtin_ret_type(in->a);
        int has_result = rt != LIR_T_VOID;
        int ridx = builder_append_instr(b, sb, i, in, rt, has_result,
                                        b->stack + base, n);
        if (ridx < 0) {
          return -1;
        }
        depth = base;
        if (has_result &&
            builder_stack_push(b, sb, out->instrs[(size_t)ridx].dest,
                               &depth) != 0) {
          return -1;
        }
        break;
      }
      case LIR_RET: {
        uint32_t uses[1];
        size_t n_uses = 0u;
        if (in->type != LIR_T_VOID) {
          if (depth < 1u) {
            builder_fail(b, "SSA ret operand stack underflow");
            return -1;
          }
          uses[0] = b->stack[depth - 1u];
          depth--;
          n_uses = 1u;
        }
        if (builder_append_instr(b, sb, i, in, in->type, 0, uses,
                                 n_uses) < 0) {
          return -1;
        }
        break;
      }
      default:
        builder_fail(b, "unsupported opcode in SSA extraction");
        return -1;
    }
  }
  return 0;
}

static void builder_cleanup(SsaBuilder *b) {
  if (b == NULL) {
    return;
  }
  if (b->defs != NULL) {
    for (size_t i = 0; i < b->out->n_blocks; i++) {
      free(b->defs[i].items);
    }
    free(b->defs);
  }
  if (b->pending != NULL) {
    for (size_t i = 0; i < b->out->n_blocks; i++) {
      free(b->pending[i].items);
    }
    free(b->pending);
  }
  free(b->sealed);
  free(b->processed);
  free(b->remaining_preds);
  free(b->block_phi_cap);
  free(b->param_vregs);
  free(b->stack);
  memset(b, 0, sizeof(*b));
}

void lang_ssa_function_free(LangSsaFunction *fn) {
  if (fn == NULL) {
    return;
  }
  lang_ssa_cfg_free(&fn->cfg);
  for (size_t i = 0; i < fn->n_blocks; i++) {
    free(fn->blocks[i].phis);
    free(fn->blocks[i].succs);
    free(fn->blocks[i].preds);
  }
  free(fn->blocks);
  for (size_t i = 0; i < fn->n_instrs; i++) {
    free(fn->instrs[i].uses);
  }
  free(fn->instrs);
  for (size_t i = 0; i < fn->n_phis; i++) {
    free(fn->phis[i].preds);
    free(fn->phis[i].operands);
  }
  free(fn->phis);
  free(fn->vregs);
  memset(fn, 0, sizeof(*fn));
}

static int build_ssa_blocks_from_cfg(LangSsaFunction *out) {
  const LangSsaCfg *cfg = &out->cfg;
  size_t n = cfg->n_rpo;
  if (n == 0u) {
    out->blocks = NULL;
    out->n_blocks = 0u;
    out->entry_block = LANG_SSA_NONE;
    return 0;
  }
  if (n > (size_t)UINT32_MAX) {
    return -1;
  }
  uint32_t *map =
      (uint32_t *)malloc(cfg->n_blocks * sizeof(uint32_t));
  out->blocks = (LangSsaBlock *)calloc(n, sizeof(LangSsaBlock));
  if (map == NULL || out->blocks == NULL) {
    free(map);
    free(out->blocks);
    out->blocks = NULL;
    return -1;
  }
  out->n_blocks = n;
  for (size_t i = 0; i < cfg->n_blocks; i++) {
    map[i] = LANG_SSA_NONE;
  }
  for (size_t i = 0; i < n; i++) {
    uint32_t cfgid = cfg->rpo[i];
    if (cfgid >= cfg->n_blocks) {
      free(map);
      return -1;
    }
    map[cfgid] = (uint32_t)i;
    LangSsaBlock *blk = &out->blocks[i];
    blk->id = (uint32_t)i;
    blk->cfg_block = cfgid;
    blk->entry_depth = cfg->blocks[cfgid].entry_depth;
  }
  out->entry_block = map[cfg->entry_block];
  /* Successor lists mapped to SSA indices and sorted. */
  for (size_t i = 0; i < n; i++) {
    const LangSsaCfgBlock *cb = &cfg->blocks[out->blocks[i].cfg_block];
    size_t count = 0u;
    for (size_t e = 0; e < cb->n_succs; e++) {
      if (cb->succs[e] < cfg->n_blocks &&
          map[cb->succs[e]] != LANG_SSA_NONE) {
        count++;
      }
    }
    if (count == 0u) {
      continue;
    }
    out->blocks[i].succs = (uint32_t *)malloc(count * sizeof(uint32_t));
    if (out->blocks[i].succs == NULL) {
      free(map);
      return -1;
    }
    size_t w = 0u;
    for (size_t e = 0; e < cb->n_succs; e++) {
      if (cb->succs[e] < cfg->n_blocks &&
          map[cb->succs[e]] != LANG_SSA_NONE) {
        out->blocks[i].succs[w++] = map[cb->succs[e]];
      }
    }
    sort_dedupe_u32(out->blocks[i].succs, &w);
    out->blocks[i].n_succs = w;
  }
  for (size_t i = 0; i < n; i++) {
    for (size_t e = 0; e < out->blocks[i].n_succs; e++) {
      out->blocks[out->blocks[i].succs[e]].n_preds++;
    }
  }
  for (size_t i = 0; i < n; i++) {
    if (out->blocks[i].n_preds == 0u) {
      continue;
    }
    out->blocks[i].preds =
        (uint32_t *)malloc(out->blocks[i].n_preds * sizeof(uint32_t));
    if (out->blocks[i].preds == NULL) {
      free(map);
      return -1;
    }
  }
  uint32_t *fill = (uint32_t *)calloc(n, sizeof(uint32_t));
  if (fill == NULL) {
    free(map);
    return -1;
  }
  for (size_t i = 0; i < n; i++) {
    for (size_t e = 0; e < out->blocks[i].n_succs; e++) {
      uint32_t s = out->blocks[i].succs[e];
      out->blocks[s].preds[fill[s]++] = (uint32_t)i;
    }
  }
  free(fill);
  free(map);
  return 0;
}

int lang_ssa_convert_function(const LangIrModule *mod, size_t func_index,
                              LangSsaFunction *out, LangIrIssueList *issues) {
  if (out == NULL) {
    return 1;
  }
  memset(out, 0, sizeof(*out));
  if (issues == NULL) {
    return 1;
  }
  if (mod == NULL || func_index >= mod->n_funcs || mod->funcs == NULL) {
    ssa_issue(issues, "?", SIZE_MAX, "invalid function index %zu",
              func_index);
    return 1;
  }
  const LangIrFunction *fn = &mod->funcs[func_index];
  const char *fname = fn->name != NULL ? fn->name : "?";
  if (lang_ssa_build_cfg(mod, func_index, &out->cfg, issues) != 0) {
    lang_ssa_cfg_free(&out->cfg);
    memset(out, 0, sizeof(*out));
    return 1;
  }
  if (lang_ssa_validate_cfg(mod, &out->cfg, issues) != 0) {
    lang_ssa_cfg_free(&out->cfg);
    memset(out, 0, sizeof(*out));
    return 1;
  }
  out->func_index = func_index;
  out->return_type = fn->ret_type;
  if (out->cfg.n_blocks == 0u) {
    return 0;
  }
  if (build_ssa_blocks_from_cfg(out) != 0) {
    ssa_issue(issues, fname, SIZE_MAX,
              "out of memory constructing SSA blocks");
    lang_ssa_function_free(out);
    return 1;
  }
  size_t n_blocks = out->n_blocks;
  size_t max_depth = (size_t)out->cfg.max_stack_depth;
  if (max_depth > (size_t)UINT32_MAX ||
      max_depth > (size_t)UINT32_MAX - fn->n_locals) {
    ssa_issue(issues, fname, SIZE_MAX, "stack/locals too deep for SSA");
    lang_ssa_function_free(out);
    return 1;
  }
  SsaBuilder b;
  memset(&b, 0, sizeof(b));
  b.mod = mod;
  b.fn = fn;
  b.out = out;
  b.fname = fname;
  b.issues = issues;
  b.n_vars = fn->n_locals + max_depth;
  b.cur_instr = UINT32_MAX;
  b.defs = (SsaDefMap *)calloc(n_blocks, sizeof(SsaDefMap));
  b.sealed = (unsigned char *)calloc(n_blocks, 1u);
  b.processed = (unsigned char *)calloc(n_blocks, 1u);
  b.remaining_preds = (size_t *)calloc(n_blocks, sizeof(size_t));
  b.pending = (SsaPendingList *)calloc(n_blocks, sizeof(SsaPendingList));
  b.block_phi_cap = (size_t *)calloc(n_blocks, sizeof(size_t));
  if (fn->n_params > 0u) {
    b.param_vregs =
        (uint32_t *)calloc(fn->n_params, sizeof(uint32_t));
  }
  size_t stack_slots = max_depth + 2u;
  b.stack = (uint32_t *)calloc(stack_slots, sizeof(uint32_t));
  if (b.defs == NULL || b.sealed == NULL || b.processed == NULL ||
      b.remaining_preds == NULL || b.pending == NULL ||
      b.block_phi_cap == NULL ||
      (fn->n_params > 0u && b.param_vregs == NULL) ||
      b.stack == NULL) {
    builder_oom(&b);
    builder_cleanup(&b);
    lang_ssa_function_free(out);
    return 1;
  }
  b.stack_cap = stack_slots;
  for (size_t i = 0; i < n_blocks; i++) {
    b.remaining_preds[i] = out->blocks[i].n_preds;
  }
  /* Create parameter virtual registers and seed entry local definitions. */
  for (size_t i = 0; i < fn->n_params; i++) {
    uint32_t type = fn->locals != NULL && i < fn->n_locals
                        ? fn->locals[i].type
                        : fn->param_types[i];
    uint32_t v = builder_new_vreg(&b, type, LANG_SSA_VALUE_PARAM,
                                  (uint32_t)i, out->entry_block,
                                  LANG_SSA_NONE, LANG_SSA_NONE, 0u, 0u);
    if (b.failed) {
      break;
    }
    b.param_vregs[i] = v;
    if (defmap_set(&b.defs[out->entry_block], (uint32_t)i, v) != 0) {
      builder_oom(&b);
      break;
    }
  }
  if (!b.failed) {
    for (size_t i = 0; i < n_blocks; i++) {
      if (out->blocks[i].n_preds == 0u) {
        seal_block(&b, (uint32_t)i);
      }
    }
  }
  for (size_t i = 0; i < n_blocks && !b.failed; i++) {
    uint32_t cfgid = out->blocks[i].cfg_block;
    const LangSsaCfgBlock *cb = &out->cfg.blocks[cfgid];
    b.cur_instr =
        cb->start < fn->n_instrs ? (uint32_t)cb->start : UINT32_MAX;
    out->blocks[i].first_instr = (uint32_t)out->n_instrs;
    out->blocks[i].n_instrs = 0u;
    if (translate_block(&b, (uint32_t)i) != 0) {
      break;
    }
    out->blocks[i].n_instrs =
        out->n_instrs - (size_t)out->blocks[i].first_instr;
    b.processed[i] = 1u;
    for (size_t e = 0; e < out->blocks[i].n_succs && !b.failed; e++) {
      uint32_t s = out->blocks[i].succs[e];
      if (b.remaining_preds[s] > 0u) {
        b.remaining_preds[s]--;
      }
      if (b.remaining_preds[s] == 0u && b.sealed[s] == 0u) {
        seal_block(&b, s);
      }
    }
  }
  if (!b.failed) {
    for (size_t i = 0; i < n_blocks && !b.failed; i++) {
      if (b.sealed[i] == 0u) {
        seal_block(&b, (uint32_t)i);
      }
    }
  }
  if (!b.failed) {
    for (size_t p = 0; p < out->n_phis && !b.failed; p++) {
      for (size_t a = 0; a < out->phis[p].n_args; a++) {
        if (out->phis[p].operands[a] == LANG_SSA_NONE) {
          b.cur_instr = out->phis[p].line;
          builder_fail(&b, "phi operand unresolved during SSA extraction");
          break;
        }
      }
    }
  }
  int failed = b.failed;
  builder_cleanup(&b);
  if (failed) {
    lang_ssa_function_free(out);
    return 1;
  }
  return 0;
}

int lang_ssa_build_module(const LangIrModule *mod, LangSsaModule *out,
                          LangIrIssueList *issues) {
  if (out == NULL) {
    return 1;
  }
  memset(out, 0, sizeof(*out));
  if (mod == NULL || issues == NULL) {
    return 1;
  }
  if (mod->n_funcs == 0u) {
    return 0;
  }
  out->funcs =
      (LangSsaFunction *)calloc(mod->n_funcs, sizeof(LangSsaFunction));
  if (out->funcs == NULL) {
    ssa_issue(issues, "?", SIZE_MAX,
              "out of memory building SSA module");
    return 1;
  }
  out->n_funcs = mod->n_funcs;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (lang_ssa_convert_function(mod, i, &out->funcs[i], issues) != 0) {
      lang_ssa_module_free(out);
      return 1;
    }
  }
  return 0;
}

void lang_ssa_module_free(LangSsaModule *mod) {
  if (mod == NULL) {
    return;
  }
  for (size_t i = 0; i < mod->n_funcs; i++) {
    lang_ssa_function_free(&mod->funcs[i]);
  }
  free(mod->funcs);
  memset(mod, 0, sizeof(*mod));
}

/* ---------------------------------------------------------------------- */
/* Liveness and interference                                              */
/* ---------------------------------------------------------------------- */

static void bitset_set(uint64_t *bits, size_t idx) {
  bits[idx >> 6] |= (uint64_t)1u << (idx & 63u);
}

static void bitset_clear(uint64_t *bits, size_t idx) {
  bits[idx >> 6] &= ~((uint64_t)1u << (idx & 63u));
}

static int bitset_test(const uint64_t *bits, size_t idx) {
  return (bits[idx >> 6] & ((uint64_t)1u << (idx & 63u))) != 0u;
}

static int regset_from_bits(const uint64_t *bits, size_t words,
                            uint32_t n_vregs, LangSsaRegSet *out) {
  out->items = NULL;
  out->count = 0u;
  size_t count = 0u;
  for (uint32_t v = 0; v < n_vregs; v++) {
    if (bitset_test(bits, (size_t)v)) {
      count++;
    }
  }
  if (count == 0u) {
    return 0;
  }
  out->items = (uint32_t *)malloc(count * sizeof(uint32_t));
  if (out->items == NULL) {
    return -1;
  }
  size_t w = 0u;
  for (uint32_t v = 0; v < n_vregs; v++) {
    if (bitset_test(bits, (size_t)v)) {
      out->items[w++] = v;
    }
  }
  out->count = w;
  (void)words;
  return 0;
}

void lang_ssa_liveness_free(LangSsaLiveness *lv) {
  if (lv == NULL) {
    return;
  }
  for (uint32_t i = 0; i < lv->n_blocks; i++) {
    free(lv->block_use != NULL ? lv->block_use[i].items : NULL);
    free(lv->block_def != NULL ? lv->block_def[i].items : NULL);
    free(lv->live_in != NULL ? lv->live_in[i].items : NULL);
    free(lv->live_out != NULL ? lv->live_out[i].items : NULL);
  }
  for (uint32_t i = 0; i < lv->n_instrs; i++) {
    free(lv->instr_live_in != NULL ? lv->instr_live_in[i].items : NULL);
    free(lv->instr_live_out != NULL ? lv->instr_live_out[i].items : NULL);
  }
  free(lv->block_use);
  free(lv->block_def);
  free(lv->live_in);
  free(lv->live_out);
  free(lv->instr_live_in);
  free(lv->instr_live_out);
  free(lv->interference);
  free(lv->interference_degree);
  memset(lv, 0, sizeof(*lv));
}

int lang_ssa_regset_contains(const LangSsaRegSet *set, uint32_t vreg) {
  if (set == NULL || set->items == NULL || set->count == 0u) {
    return 0;
  }
  size_t lo = 0u;
  size_t hi = set->count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2u;
    if (set->items[mid] == vreg) {
      return 1;
    }
    if (set->items[mid] < vreg) {
      lo = mid + 1u;
    } else {
      hi = mid;
    }
  }
  return 0;
}

int lang_ssa_interferes(const LangSsaLiveness *lv, uint32_t a, uint32_t b) {
  if (lv == NULL || lv->interference == NULL || a >= lv->n_vregs ||
      b >= lv->n_vregs || a == b || lv->interference_words == 0u) {
    return 0;
  }
  size_t w = (size_t)lv->interference_words;
  const uint64_t *row = &lv->interference[(size_t)a * w];
  return bitset_test(row, (size_t)b);
}

static void liveness_add_interference(LangSsaLiveness *lv, uint32_t a,
                                      uint32_t b) {
  if (a == b || a >= lv->n_vregs || b >= lv->n_vregs ||
      lv->interference == NULL || lv->interference_words == 0u) {
    return;
  }
  size_t w = (size_t)lv->interference_words;
  bitset_set(&lv->interference[(size_t)a * w], (size_t)b);
  bitset_set(&lv->interference[(size_t)b * w], (size_t)a);
}

int lang_ssa_liveness_compute(const LangSsaFunction *fn, LangSsaLiveness *out,
                              LangIrIssueList *issues) {
  if (out == NULL) {
    return 1;
  }
  memset(out, 0, sizeof(*out));
  if (fn == NULL || issues == NULL) {
    return 1;
  }
  if (fn->n_blocks > (size_t)UINT32_MAX ||
      fn->n_instrs > (size_t)UINT32_MAX ||
      fn->n_vregs > (size_t)UINT32_MAX) {
    ssa_issue(issues, "?", SIZE_MAX, "SSA function too large for liveness");
    return 1;
  }
  uint32_t n_blocks = (uint32_t)fn->n_blocks;
  uint32_t n_instrs = (uint32_t)fn->n_instrs;
  uint32_t n_vregs = (uint32_t)fn->n_vregs;
  if ((n_blocks > 0u && fn->blocks == NULL) ||
      (n_instrs > 0u && fn->instrs == NULL) ||
      (fn->n_phis > 0u && fn->phis == NULL) ||
      (n_vregs > 0u && fn->vregs == NULL)) {
    ssa_issue(issues, "?", SIZE_MAX, "SSA function has null tables");
    return 1;
  }
  out->n_blocks = n_blocks;
  out->n_instrs = n_instrs;
  out->n_vregs = n_vregs;
  size_t W = ((size_t)n_vregs + 63u) / 64u;
  if (W == 0u) {
    W = 1u;
  }
  out->interference_words = n_vregs == 0u ? 0u : (uint32_t)W;
  if (n_blocks == 0u) {
    return 0;
  }
  size_t total_words = (size_t)n_blocks * W;
  uint64_t *buse = (uint64_t *)calloc(total_words, sizeof(uint64_t));
  uint64_t *bdef = (uint64_t *)calloc(total_words, sizeof(uint64_t));
  uint64_t *lin = (uint64_t *)calloc(total_words, sizeof(uint64_t));
  uint64_t *lout = (uint64_t *)calloc(total_words, sizeof(uint64_t));
  uint64_t *edge = (uint64_t *)calloc(total_words, sizeof(uint64_t));
  uint64_t *defined = (uint64_t *)calloc(W, sizeof(uint64_t));
  uint64_t *tmp = (uint64_t *)calloc(W, sizeof(uint64_t));
  uint64_t *cur = (uint64_t *)calloc(W, sizeof(uint64_t));
  out->block_use =
      (LangSsaRegSet *)calloc(n_blocks, sizeof(LangSsaRegSet));
  out->block_def =
      (LangSsaRegSet *)calloc(n_blocks, sizeof(LangSsaRegSet));
  out->live_in = (LangSsaRegSet *)calloc(n_blocks, sizeof(LangSsaRegSet));
  out->live_out = (LangSsaRegSet *)calloc(n_blocks, sizeof(LangSsaRegSet));
  if (n_instrs > 0u) {
    out->instr_live_in =
        (LangSsaRegSet *)calloc(n_instrs, sizeof(LangSsaRegSet));
    out->instr_live_out =
        (LangSsaRegSet *)calloc(n_instrs, sizeof(LangSsaRegSet));
  }
  int oom = (buse == NULL || bdef == NULL || lin == NULL || lout == NULL ||
             edge == NULL || defined == NULL || tmp == NULL || cur == NULL ||
             out->block_use == NULL || out->block_def == NULL ||
             out->live_in == NULL || out->live_out == NULL ||
             (n_instrs > 0u &&
              (out->instr_live_in == NULL || out->instr_live_out == NULL)));
  if (!oom) {
    /* Block defs: phi results, instruction results, entry params. */
    for (uint32_t b = 0; b < n_blocks; b++) {
      const LangSsaBlock *blk = &fn->blocks[b];
      uint64_t *bd = &bdef[(size_t)b * W];
      for (size_t p = 0; p < blk->n_phis; p++) {
        uint32_t pidx = blk->phis[p];
        if (pidx < fn->n_phis && fn->phis[pidx].dest < n_vregs) {
          bitset_set(bd, (size_t)fn->phis[pidx].dest);
        }
      }
      for (size_t k = 0; k < blk->n_instrs; k++) {
        size_t ii = (size_t)blk->first_instr + k;
        if (ii < fn->n_instrs && fn->instrs[ii].dest < n_vregs) {
          bitset_set(bd, (size_t)fn->instrs[ii].dest);
        }
      }
    }
    for (uint32_t v = 0; v < n_vregs; v++) {
      if (fn->vregs[v].kind == LANG_SSA_VALUE_PARAM &&
          fn->vregs[v].def_block < n_blocks) {
        bitset_set(&bdef[(size_t)fn->vregs[v].def_block * W], (size_t)v);
      }
    }
    /* Upward-exposed uses per block. */
    for (uint32_t b = 0; b < n_blocks; b++) {
      const LangSsaBlock *blk = &fn->blocks[b];
      memset(defined, 0, W * sizeof(uint64_t));
      for (size_t p = 0; p < blk->n_phis; p++) {
        uint32_t pidx = blk->phis[p];
        if (pidx < fn->n_phis && fn->phis[pidx].dest < n_vregs) {
          bitset_set(defined, (size_t)fn->phis[pidx].dest);
        }
      }
      for (uint32_t v = 0; v < n_vregs; v++) {
        if (fn->vregs[v].kind == LANG_SSA_VALUE_PARAM &&
            fn->vregs[v].def_block == b) {
          bitset_set(defined, (size_t)v);
        }
      }
      for (size_t k = 0; k < blk->n_instrs; k++) {
        size_t ii = (size_t)blk->first_instr + k;
        if (ii >= fn->n_instrs) {
          oom = 1;
          break;
        }
        const LangSsaInstr *in = &fn->instrs[ii];
        for (size_t u = 0; u < in->n_uses; u++) {
          uint32_t uv = in->uses[u];
          if (uv < n_vregs && !bitset_test(defined, (size_t)uv)) {
            bitset_set(&buse[(size_t)b * W], (size_t)uv);
          }
        }
        if (in->dest < n_vregs) {
          bitset_set(defined, (size_t)in->dest);
        }
      }
      if (oom) {
        break;
      }
    }
    /* Phi operands are edge uses from the corresponding predecessor. */
    if (!oom) {
      for (uint32_t b = 0; b < n_blocks && !oom; b++) {
        const LangSsaBlock *blk = &fn->blocks[b];
        for (size_t p = 0; p < blk->n_phis; p++) {
          uint32_t pidx = blk->phis[p];
          if (pidx >= fn->n_phis) {
            oom = 1;
            break;
          }
          const LangSsaPhi *phi = &fn->phis[pidx];
          if (phi->n_args > 0u &&
              (phi->preds == NULL || phi->operands == NULL)) {
            oom = 1;
            break;
          }
          for (size_t a = 0; a < phi->n_args; a++) {
            uint32_t pred = phi->preds[a];
            uint32_t operand = phi->operands[a];
            if (pred < n_blocks && operand < n_vregs) {
              bitset_set(&edge[(size_t)pred * W], (size_t)operand);
            }
          }
        }
      }
    }
  }
  if (!oom) {
    int changed = 1;
    while (changed) {
      changed = 0;
      for (uint32_t b = 0; b < n_blocks; b++) {
        const LangSsaBlock *blk = &fn->blocks[b];
        memset(tmp, 0, W * sizeof(uint64_t));
        for (size_t w = 0; w < W; w++) {
          tmp[w] = edge[(size_t)b * W + w];
        }
        for (size_t e = 0; e < blk->n_succs; e++) {
          uint32_t s = blk->succs[e];
          if (s >= n_blocks) {
            oom = 1;
            break;
          }
          for (size_t w = 0; w < W; w++) {
            tmp[w] |= lin[(size_t)s * W + w];
          }
        }
        if (oom) {
          break;
        }
        uint64_t *lo = &lout[(size_t)b * W];
        if (memcmp(lo, tmp, W * sizeof(uint64_t)) != 0) {
          memcpy(lo, tmp, W * sizeof(uint64_t));
          changed = 1;
        }
        const uint64_t *bu = &buse[(size_t)b * W];
        const uint64_t *bd = &bdef[(size_t)b * W];
        for (size_t w = 0; w < W; w++) {
          tmp[w] = bu[w] | (lo[w] & ~bd[w]);
        }
        uint64_t *li = &lin[(size_t)b * W];
        if (memcmp(li, tmp, W * sizeof(uint64_t)) != 0) {
          memcpy(li, tmp, W * sizeof(uint64_t));
          changed = 1;
        }
      }
      if (oom) {
        break;
      }
    }
  }
  if (!oom) {
    for (uint32_t b = 0; b < n_blocks && !oom; b++) {
      if (regset_from_bits(&buse[(size_t)b * W], W, n_vregs,
                           &out->block_use[b]) != 0 ||
          regset_from_bits(&bdef[(size_t)b * W], W, n_vregs,
                           &out->block_def[b]) != 0 ||
          regset_from_bits(&lin[(size_t)b * W], W, n_vregs,
                           &out->live_in[b]) != 0 ||
          regset_from_bits(&lout[(size_t)b * W], W, n_vregs,
                           &out->live_out[b]) != 0) {
        oom = 1;
      }
    }
  }
  if (!oom && n_instrs > 0u) {
    for (uint32_t b = 0; b < n_blocks && !oom; b++) {
      const LangSsaBlock *blk = &fn->blocks[b];
      memcpy(cur, &lout[(size_t)b * W], W * sizeof(uint64_t));
      for (size_t k = blk->n_instrs; k > 0u; k--) {
        size_t ii = (size_t)blk->first_instr + k - 1u;
        if (ii >= fn->n_instrs) {
          oom = 1;
          break;
        }
        if (regset_from_bits(cur, W, n_vregs,
                             &out->instr_live_out[ii]) != 0) {
          oom = 1;
          break;
        }
        const LangSsaInstr *in = &fn->instrs[ii];
        if (in->dest < n_vregs) {
          bitset_clear(cur, (size_t)in->dest);
        }
        for (size_t u = 0; u < in->n_uses; u++) {
          if (in->uses[u] < n_vregs) {
            bitset_set(cur, (size_t)in->uses[u]);
          }
        }
        if (regset_from_bits(cur, W, n_vregs,
                             &out->instr_live_in[ii]) != 0) {
          oom = 1;
          break;
        }
      }
    }
  }
  if (!oom && n_vregs > 0u) {
    out->interference =
        (uint64_t *)calloc((size_t)n_vregs * W, sizeof(uint64_t));
    out->interference_degree =
        (uint32_t *)calloc(n_vregs, sizeof(uint32_t));
    if (out->interference == NULL || out->interference_degree == NULL) {
      oom = 1;
    } else {
      for (uint32_t i = 0; i < n_instrs; i++) {
        uint32_t d = fn->instrs[i].dest;
        if (d >= n_vregs) {
          continue;
        }
        const LangSsaRegSet *lo = &out->instr_live_out[i];
        for (size_t k = 0; k < lo->count; k++) {
          liveness_add_interference(out, d, lo->items[k]);
        }
      }
      for (uint32_t b = 0; b < n_blocks; b++) {
        const LangSsaBlock *blk = &fn->blocks[b];
        for (size_t p = 0; p < blk->n_phis; p++) {
          uint32_t pidx = blk->phis[p];
          if (pidx >= fn->n_phis) {
            continue;
          }
          uint32_t d = fn->phis[pidx].dest;
          if (d >= n_vregs) {
            continue;
          }
          for (size_t q = p + 1u; q < blk->n_phis; q++) {
            uint32_t qidx = blk->phis[q];
            if (qidx < fn->n_phis) {
              liveness_add_interference(out, d, fn->phis[qidx].dest);
            }
          }
          const LangSsaRegSet *li = &out->live_in[b];
          for (size_t k = 0; k < li->count; k++) {
            liveness_add_interference(out, d, li->items[k]);
          }
        }
      }
      for (uint32_t v = 0; v < n_vregs; v++) {
        const uint64_t *row = &out->interference[(size_t)v * W];
        uint32_t deg = 0u;
        for (size_t w = 0; w < W; w++) {
          deg += (uint32_t)__builtin_popcountll(row[w]);
        }
        out->interference_degree[v] = deg;
      }
    }
  }
  free(buse);
  free(bdef);
  free(lin);
  free(lout);
  free(edge);
  free(defined);
  free(tmp);
  free(cur);
  if (oom) {
    lang_ssa_liveness_free(out);
    ssa_issue(issues, "?", SIZE_MAX,
              "out of memory or malformed tables in SSA liveness");
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* x86-64 SysV register metadata                                          */
/* ---------------------------------------------------------------------- */

const char *lang_ssa_x64_reg_name(uint32_t reg) {
  static const char *const names[LANG_SSA_X64_REG_COUNT] = {
      "rax",  "rcx",  "rdx",  "rbx",  "rsp",  "rbp",  "rsi",  "rdi",
      "r8",   "r9",   "r10",  "r11",  "r12",  "r13",  "r14",  "r15",
      "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
      "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
      "xmm15"};
  if (reg >= (uint32_t)LANG_SSA_X64_REG_COUNT) {
    return "?";
  }
  return names[reg];
}

int lang_ssa_x64_reg_class(uint32_t reg) {
  if (reg <= (uint32_t)LANG_SSA_X64_R15) {
    return (int)LANG_SSA_REGCLASS_GPR;
  }
  if (reg <= (uint32_t)LANG_SSA_X64_XMM15) {
    return (int)LANG_SSA_REGCLASS_XMM;
  }
  return -1;
}

int lang_ssa_x64_reg_is_callee_saved(uint32_t reg) {
  switch (reg) {
    case LANG_SSA_X64_RBX:
    case LANG_SSA_X64_RBP:
    case LANG_SSA_X64_R12:
    case LANG_SSA_X64_R13:
    case LANG_SSA_X64_R14:
    case LANG_SSA_X64_R15:
      return 1;
    default:
      return 0;
  }
}

int lang_ssa_x64_reg_is_allocatable(uint32_t reg) {
  if (reg == (uint32_t)LANG_SSA_X64_RSP ||
      reg == (uint32_t)LANG_SSA_X64_RBP) {
    return 0;
  }
  if (reg <= (uint32_t)LANG_SSA_X64_R15) {
    return 1;
  }
  if (reg <= (uint32_t)LANG_SSA_X64_XMM15) {
    return 1;
  }
  return 0;
}

uint32_t lang_ssa_x64_arg_reg(LangSsaRegClass cls, size_t arg_index) {
  static const uint32_t int_args[6] = {
      LANG_SSA_X64_RDI, LANG_SSA_X64_RSI, LANG_SSA_X64_RDX,
      LANG_SSA_X64_RCX, LANG_SSA_X64_R8,  LANG_SSA_X64_R9};
  if (cls == LANG_SSA_REGCLASS_GPR) {
    if (arg_index >= 6u) {
      return LANG_SSA_NONE;
    }
    return int_args[arg_index];
  }
  if (cls == LANG_SSA_REGCLASS_XMM) {
    if (arg_index >= 8u) {
      return LANG_SSA_NONE;
    }
    return (uint32_t)LANG_SSA_X64_XMM0 + (uint32_t)arg_index;
  }
  return LANG_SSA_NONE;
}

uint32_t lang_ssa_x64_return_reg(LangSsaRegClass cls) {
  if (cls == LANG_SSA_REGCLASS_GPR) {
    return LANG_SSA_X64_RAX;
  }
  if (cls == LANG_SSA_REGCLASS_XMM) {
    return LANG_SSA_X64_XMM0;
  }
  return LANG_SSA_NONE;
}

/* ---------------------------------------------------------------------- */
/* Linear-scan register allocation                                        */
/* ---------------------------------------------------------------------- */

static void interval_touch(LangSsaLiveInterval *iv, uint32_t pos) {
  if (iv->start == UINT32_MAX || pos < iv->start) {
    iv->start = pos;
  }
  if (pos > iv->end) {
    iv->end = pos;
  }
}

static int cmp_interval(const void *pa, const void *pb) {
  const LangSsaLiveInterval *a = (const LangSsaLiveInterval *)pa;
  const LangSsaLiveInterval *b = (const LangSsaLiveInterval *)pb;
  if (a->start < b->start) {
    return -1;
  }
  if (a->start > b->start) {
    return 1;
  }
  if (a->vreg < b->vreg) {
    return -1;
  }
  if (a->vreg > b->vreg) {
    return 1;
  }
  return 0;
}

/* Reserve one 64-bit spill slot. Runtime SSA values are always a single
 * 64-bit word, so aggregate nominal type sizes must not inflate the frame;
 * they are recorded in `type_size_bytes` for diagnostics only. */
static int regalloc_add_spill(LangSsaRegAlloc *out, size_t *cap,
                              uint32_t vreg, uint32_t type,
                              uint32_t nominal_size_bytes) {
  const size_t slot_size = (size_t)LANG_SSA_SPILL_SLOT_BYTES;
  if (out->n_spills >= (size_t)UINT32_MAX) {
    return -1;
  }
  if (out->spill_frame_bytes > SIZE_MAX - slot_size) {
    return -1;
  }
  size_t offset = out->spill_frame_bytes;
  if ((offset % slot_size) != 0u) {
    return -1;
  }
  if (ssa_reserve((void **)&out->spills, cap, out->n_spills + 1u,
                  sizeof(LangSsaSpillSlot)) != 0) {
    return -1;
  }
  uint32_t slot = (uint32_t)out->n_spills;
  LangSsaSpillSlot *sp = &out->spills[out->n_spills];
  sp->vreg = vreg;
  sp->slot = slot;
  sp->offset = offset;
  sp->size = slot_size;
  sp->type = type;
  sp->type_size_bytes = nominal_size_bytes;
  out->n_spills++;
  out->spill_frame_bytes = offset + slot_size;
  return 0;
}

void lang_ssa_regalloc_free(LangSsaRegAlloc *ra) {
  if (ra == NULL) {
    return;
  }
  free(ra->vreg_reg);
  free(ra->vreg_spill);
  free(ra->spills);
  free(ra->callee_saved);
  free(ra->intervals);
  memset(ra, 0, sizeof(*ra));
}

int lang_ssa_allocate_registers(const LangSsaFunction *fn,
                                const LangSsaLiveness *lv,
                                const LangSsaRegAllocOptions *opts,
                                LangSsaRegAlloc *out,
                                LangIrIssueList *issues) {
  if (out == NULL) {
    return 1;
  }
  memset(out, 0, sizeof(*out));
  if (fn == NULL || lv == NULL || issues == NULL) {
    return 1;
  }
  if (fn->n_blocks > (size_t)UINT32_MAX ||
      fn->n_instrs > (size_t)UINT32_MAX ||
      fn->n_vregs > (size_t)UINT32_MAX ||
      lv->n_blocks != (uint32_t)fn->n_blocks ||
      lv->n_instrs != (uint32_t)fn->n_instrs ||
      lv->n_vregs != (uint32_t)fn->n_vregs) {
    ssa_issue(issues, "?", SIZE_MAX,
              "liveness does not match SSA function for register allocation");
    return 1;
  }
  uint32_t n_blocks = (uint32_t)fn->n_blocks;
  uint32_t n_instrs = (uint32_t)fn->n_instrs;
  uint32_t n_vregs = (uint32_t)fn->n_vregs;
  if (n_blocks > 0u &&
      (fn->blocks == NULL || lv->live_in == NULL ||
       lv->live_out == NULL)) {
    ssa_issue(issues, "?", SIZE_MAX,
              "missing SSA/liveness tables for register allocation");
    return 1;
  }
  if ((n_instrs > 0u && fn->instrs == NULL) ||
      (n_vregs > 0u && fn->vregs == NULL)) {
    ssa_issue(issues, "?", SIZE_MAX,
              "missing SSA tables for register allocation");
    return 1;
  }
  if (n_blocks == 0u || n_vregs == 0u) {
    return 0;
  }
  uint32_t *entry_pos =
      (uint32_t *)malloc((size_t)n_blocks * sizeof(uint32_t));
  uint32_t *exit_pos =
      (uint32_t *)malloc((size_t)n_blocks * sizeof(uint32_t));
  uint32_t *instr_pos =
      n_instrs > 0u
          ? (uint32_t *)malloc((size_t)n_instrs * sizeof(uint32_t))
          : NULL;
  out->intervals =
      (LangSsaLiveInterval *)calloc(n_vregs, sizeof(LangSsaLiveInterval));
  out->vreg_reg = (uint32_t *)malloc((size_t)n_vregs * sizeof(uint32_t));
  out->vreg_spill = (uint32_t *)malloc((size_t)n_vregs * sizeof(uint32_t));
  int failed = 0;
  if (entry_pos == NULL || exit_pos == NULL ||
      (n_instrs > 0u && instr_pos == NULL) || out->intervals == NULL ||
      out->vreg_reg == NULL || out->vreg_spill == NULL) {
    ssa_issue(issues, "?", SIZE_MAX,
              "out of memory in register allocation");
    failed = 1;
    goto cleanup;
  }
  out->n_vregs = n_vregs;
  out->n_intervals = n_vregs;
  for (uint32_t v = 0; v < n_vregs; v++) {
    out->vreg_reg[v] = LANG_SSA_NONE;
    out->vreg_spill[v] = LANG_SSA_NONE;
    LangSsaLiveInterval *iv = &out->intervals[v];
    iv->vreg = v;
    iv->start = UINT32_MAX;
    iv->end = 0u;
    iv->def_pos = UINT32_MAX;
    iv->reg_class = fn->vregs[v].type == LIR_T_F64
                        ? LANG_SSA_REGCLASS_XMM
                        : LANG_SSA_REGCLASS_GPR;
    iv->reg = LANG_SSA_NONE;
  }
  uint64_t pos = 0u;
  int pos_overflow = 0;
  for (uint32_t b = 0; b < n_blocks; b++) {
    if (pos > (uint64_t)UINT32_MAX) {
      pos_overflow = 1;
      break;
    }
    entry_pos[b] = (uint32_t)pos++;
    const LangSsaBlock *blk = &fn->blocks[b];
    for (size_t k = 0; k < blk->n_instrs; k++) {
      size_t ii = (size_t)blk->first_instr + k;
      if (ii >= (size_t)n_instrs || pos > (uint64_t)UINT32_MAX) {
        pos_overflow = 1;
        break;
      }
      instr_pos[ii] = (uint32_t)pos++;
    }
    if (pos_overflow) {
      break;
    }
    if (pos > (uint64_t)UINT32_MAX) {
      pos_overflow = 1;
      break;
    }
    exit_pos[b] = (uint32_t)pos++;
  }
  if (pos_overflow) {
    ssa_issue(issues, "?", SIZE_MAX,
              "SSA function too large for linear-scan positions");
    failed = 1;
    goto cleanup;
  }
  /* Definition points and def positions. */
  for (uint32_t v = 0; v < n_vregs; v++) {
    const LangSsaVReg *vr = &fn->vregs[v];
    LangSsaLiveInterval *iv = &out->intervals[v];
    uint32_t dp = LANG_SSA_NONE;
    switch (vr->kind) {
      case LANG_SSA_VALUE_PARAM:
      case LANG_SSA_VALUE_PHI:
        if (vr->def_block < n_blocks) {
          dp = entry_pos[vr->def_block];
        }
        break;
      case LANG_SSA_VALUE_TEMP:
        if (vr->def_instr < n_instrs) {
          dp = instr_pos[vr->def_instr];
        }
        break;
      default:
        break;
    }
    if (dp == LANG_SSA_NONE) {
      ssa_issue(issues, "?", SIZE_MAX,
                "virtual register %u has no valid definition point",
                (unsigned)v);
      failed = 1;
      goto cleanup;
    }
    iv->def_pos = dp;
    interval_touch(iv, dp);
  }
  /* Uses, block live-in/out boundaries, and phi edge uses. */
  for (uint32_t b = 0; b < n_blocks; b++) {
    const LangSsaRegSet *li = &lv->live_in[b];
    const LangSsaRegSet *lo = &lv->live_out[b];
    for (size_t k = 0; k < li->count; k++) {
      if (li->items[k] < n_vregs) {
        interval_touch(&out->intervals[li->items[k]], entry_pos[b]);
      }
    }
    for (size_t k = 0; k < lo->count; k++) {
      if (lo->items[k] < n_vregs) {
        interval_touch(&out->intervals[lo->items[k]], exit_pos[b]);
      }
    }
  }
  for (uint32_t i = 0; i < n_instrs; i++) {
    const LangSsaInstr *in = &fn->instrs[i];
    if (in->n_uses > 0u && in->uses == NULL) {
      ssa_issue(issues, "?", SIZE_MAX,
                "instruction %u has null use array", (unsigned)i);
      failed = 1;
      goto cleanup;
    }
    for (size_t u = 0; u < in->n_uses; u++) {
      if (in->uses[u] < n_vregs) {
        interval_touch(&out->intervals[in->uses[u]], instr_pos[i]);
      }
    }
  }
  for (uint32_t b = 0; b < n_blocks; b++) {
    const LangSsaBlock *blk = &fn->blocks[b];
    for (size_t p = 0; p < blk->n_phis; p++) {
      uint32_t pidx = blk->phis[p];
      if (pidx >= fn->n_phis) {
        continue;
      }
      const LangSsaPhi *phi = &fn->phis[pidx];
      if (phi->n_args > 0u &&
          (phi->preds == NULL || phi->operands == NULL)) {
        ssa_issue(issues, "?", SIZE_MAX,
                  "phi %u has missing operand arrays", (unsigned)pidx);
        failed = 1;
        goto cleanup;
      }
      for (size_t a = 0; a < phi->n_args; a++) {
        uint32_t pred = phi->preds[a];
        uint32_t opnd = phi->operands[a];
        if (pred < n_blocks && opnd < n_vregs) {
          interval_touch(&out->intervals[opnd], exit_pos[pred]);
        }
      }
    }
  }
  for (uint32_t v = 0; v < n_vregs; v++) {
    if (out->intervals[v].start == UINT32_MAX) {
      out->intervals[v].start = 0u;
      out->intervals[v].end = 0u;
      out->intervals[v].def_pos = 0u;
    }
  }
  qsort(out->intervals, n_vregs, sizeof(LangSsaLiveInterval),
        cmp_interval);
  uint32_t max_gpr = opts != NULL ? opts->max_gpr : 0u;
  uint32_t max_xmm = opts != NULL ? opts->max_xmm : 0u;
  int forbid_spills = opts != NULL ? opts->forbid_spills : 0;
  if (max_gpr == 0u || max_gpr > 14u) {
    max_gpr = 14u;
  }
  if (max_xmm == 0u || max_xmm > 16u) {
    max_xmm = 16u;
  }
  static const uint32_t k_gpr_order[14] = {
      LANG_SSA_X64_RAX, LANG_SSA_X64_RCX, LANG_SSA_X64_RDX,
      LANG_SSA_X64_RSI, LANG_SSA_X64_RDI, LANG_SSA_X64_R8,
      LANG_SSA_X64_R9,  LANG_SSA_X64_R10, LANG_SSA_X64_R11,
      LANG_SSA_X64_RBX, LANG_SSA_X64_R12, LANG_SSA_X64_R13,
      LANG_SSA_X64_R14, LANG_SSA_X64_R15};
  static const uint32_t k_xmm_order[16] = {
      LANG_SSA_X64_XMM0,  LANG_SSA_X64_XMM1,  LANG_SSA_X64_XMM2,
      LANG_SSA_X64_XMM3,  LANG_SSA_X64_XMM4,  LANG_SSA_X64_XMM5,
      LANG_SSA_X64_XMM6,  LANG_SSA_X64_XMM7,  LANG_SSA_X64_XMM8,
      LANG_SSA_X64_XMM9,  LANG_SSA_X64_XMM10, LANG_SSA_X64_XMM11,
      LANG_SSA_X64_XMM12, LANG_SSA_X64_XMM13, LANG_SSA_X64_XMM14,
      LANG_SSA_X64_XMM15};
  unsigned char used[LANG_SSA_X64_REG_COUNT];
  memset(used, 0, sizeof(used));
  size_t active_gpr[32];
  size_t active_xmm[32];
  size_t n_active_gpr = 0u;
  size_t n_active_xmm = 0u;
  size_t spill_cap = 0u;
  for (size_t idx = 0; idx < out->n_intervals; idx++) {
    LangSsaLiveInterval *iv = &out->intervals[idx];
    const uint32_t *pool = k_gpr_order;
    uint32_t limit = max_gpr;
    size_t *active = active_gpr;
    size_t *n_active = &n_active_gpr;
    if (iv->reg_class == LANG_SSA_REGCLASS_XMM) {
      pool = k_xmm_order;
      limit = max_xmm;
      active = active_xmm;
      n_active = &n_active_xmm;
    }
    size_t keep = 0u;
    for (size_t j = 0; j < *n_active; j++) {
      size_t ai = active[j];
      if (out->intervals[ai].end < iv->start) {
        uint32_t reg = out->intervals[ai].reg;
        if (reg < (uint32_t)LANG_SSA_X64_REG_COUNT) {
          used[reg] = 0u;
        }
      } else {
        active[keep++] = ai;
      }
    }
    *n_active = keep;
    uint32_t chosen = LANG_SSA_NONE;
    for (uint32_t k = 0; k < limit; k++) {
      if (!used[pool[k]]) {
        chosen = pool[k];
        break;
      }
    }
    if (chosen != LANG_SSA_NONE) {
      iv->reg = chosen;
      out->vreg_reg[iv->vreg] = chosen;
      used[chosen] = 1u;
      active[(*n_active)++] = idx;
      continue;
    }
    /* No free register. `forbid_spills` must reject *before* considering
     * victim eviction/spilling; otherwise the eviction branch would silently
     * spill a victim and bypass the option. */
    if (forbid_spills) {
      ssa_issue(issues, "?", SIZE_MAX,
                "register allocation failed: out of %s registers and "
                "spilling is forbidden",
                iv->reg_class == LANG_SSA_REGCLASS_XMM ? "XMM" : "GPR");
      failed = 1;
      goto cleanup;
    }
    /* Pick furthest-ending active interval as victim. */
    size_t vpos = SIZE_MAX;
    uint32_t victim_end = 0u;
    uint32_t victim_vreg = 0u;
    for (size_t j = 0; j < *n_active; j++) {
      size_t ai = active[j];
      uint32_t e = out->intervals[ai].end;
      uint32_t vr = out->intervals[ai].vreg;
      if (vpos == SIZE_MAX || e > victim_end ||
          (e == victim_end && vr > victim_vreg)) {
        vpos = j;
        victim_end = e;
        victim_vreg = vr;
      }
    }
    if (vpos != SIZE_MAX && victim_end > iv->end) {
      size_t ai = active[vpos];
      uint32_t vreg = out->intervals[ai].vreg;
      uint32_t victim_reg = out->intervals[ai].reg;
      if (regalloc_add_spill(out, &spill_cap, vreg,
                             fn->vregs[vreg].type,
                             fn->vregs[vreg].size_bytes) != 0) {
        ssa_issue(issues, "?", SIZE_MAX,
                  "out of memory assigning spill slot");
        failed = 1;
        goto cleanup;
      }
      out->vreg_spill[vreg] = (uint32_t)(out->n_spills - 1u);
      out->vreg_reg[vreg] = LANG_SSA_NONE;
      out->intervals[ai].reg = LANG_SSA_NONE;
      if (victim_reg < (uint32_t)LANG_SSA_X64_REG_COUNT) {
        used[victim_reg] = 0u;
      }
      for (size_t j = vpos; j + 1u < *n_active; j++) {
        active[j] = active[j + 1u];
      }
      (*n_active)--;
      iv->reg = victim_reg;
      out->vreg_reg[iv->vreg] = victim_reg;
      used[victim_reg] = 1u;
      active[(*n_active)++] = idx;
    } else {
      if (regalloc_add_spill(out, &spill_cap, iv->vreg,
                             fn->vregs[iv->vreg].type,
                             fn->vregs[iv->vreg].size_bytes) != 0) {
        ssa_issue(issues, "?", SIZE_MAX,
                  "out of memory assigning spill slot");
        failed = 1;
        goto cleanup;
      }
      out->vreg_spill[iv->vreg] = (uint32_t)(out->n_spills - 1u);
      out->vreg_reg[iv->vreg] = LANG_SSA_NONE;
      iv->reg = LANG_SSA_NONE;
    }
  }
  /* Record final register usage metadata. */
  unsigned char final_used[LANG_SSA_X64_REG_COUNT];
  memset(final_used, 0, sizeof(final_used));
  for (uint32_t v = 0; v < n_vregs; v++) {
    uint32_t reg = out->vreg_reg[v];
    if (reg < (uint32_t)LANG_SSA_X64_REG_COUNT) {
      final_used[reg] = 1u;
    }
  }
  uint32_t gpr_used = 0u;
  uint32_t xmm_used = 0u;
  size_t n_callee = 0u;
  for (uint32_t reg = 0; reg < (uint32_t)LANG_SSA_X64_REG_COUNT; reg++) {
    if (!final_used[reg]) {
      continue;
    }
    if (lang_ssa_x64_reg_class(reg) == (int)LANG_SSA_REGCLASS_GPR) {
      gpr_used++;
    } else if (lang_ssa_x64_reg_class(reg) ==
               (int)LANG_SSA_REGCLASS_XMM) {
      xmm_used++;
    }
    if (lang_ssa_x64_reg_is_callee_saved(reg)) {
      n_callee++;
    }
  }
  out->gpr_used = gpr_used;
  out->xmm_used = xmm_used;
  if (n_callee > 0u) {
    out->callee_saved =
        (uint32_t *)malloc(n_callee * sizeof(uint32_t));
    if (out->callee_saved == NULL) {
      ssa_issue(issues, "?", SIZE_MAX,
                "out of memory recording callee-saved registers");
      failed = 1;
      goto cleanup;
    }
    size_t w = 0u;
    for (uint32_t reg = 0; reg < (uint32_t)LANG_SSA_X64_REG_COUNT; reg++) {
      if (final_used[reg] && lang_ssa_x64_reg_is_callee_saved(reg)) {
        out->callee_saved[w++] = reg;
      }
    }
    out->n_callee_saved = w;
  }
cleanup:
  free(entry_pos);
  free(exit_pos);
  free(instr_pos);
  if (failed) {
    lang_ssa_regalloc_free(out);
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Shared range-proof analysis for trapping checks (all backends)          */
/* ---------------------------------------------------------------------- */

typedef struct RpVal {
  int range_valid;
  int is_uns;
  int64_t slo;
  int64_t shi;
  uint64_t ulo;
  uint64_t uhi;
  int str_known;
  uint64_t str_len;
} RpVal;

static RpVal rp_unknown(void) {
  RpVal v;
  memset(&v, 0, sizeof(v));
  return v;
}

static RpVal rp_signed(int64_t lo, int64_t hi) {
  RpVal v = rp_unknown();
  v.range_valid = 1;
  v.slo = lo;
  v.shi = hi;
  return v;
}

static RpVal rp_unsigned(uint64_t lo, uint64_t hi) {
  RpVal v = rp_unknown();
  v.range_valid = 1;
  v.is_uns = 1;
  v.ulo = lo;
  v.uhi = hi;
  return v;
}

static int rp_type_domain(uint32_t t, int *is_uns) {
  switch (t) {
    case LIR_T_I32:
    case LIR_T_I64:
      *is_uns = 0;
      return 1;
    case LIR_T_U32:
    case LIR_T_U64:
    case LIR_T_BOOL:
      *is_uns = 1;
      return 1;
    default:
      return 0;
  }
}

static int rp_fits(uint32_t t, const RpVal *v) {
  if (!v->range_valid) {
    return 0;
  }
  if (!v->is_uns) {
    if (t == LIR_T_I32) {
      return v->slo >= INT32_MIN && v->shi <= INT32_MAX;
    }
    return t == LIR_T_I64 || t == LIR_T_I32;
  }
  if (t == LIR_T_U32) {
    return v->uhi <= UINT32_MAX;
  }
  if (t == LIR_T_BOOL) {
    return v->uhi <= 1u;
  }
  return t == LIR_T_U64 || t == LIR_T_U32 || t == LIR_T_BOOL;
}

static int rp_sadd_ovf(int64_t a, int64_t b, int64_t *r) {
#if defined(__GNUC__)
  return __builtin_add_overflow(a, b, r);
#else
  if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) {
    return 1;
  }
  *r = a + b;
  return 0;
#endif
}

static int rp_ssub_ovf(int64_t a, int64_t b, int64_t *r) {
#if defined(__GNUC__)
  return __builtin_sub_overflow(a, b, r);
#else
  if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b)) {
    return 1;
  }
  *r = a - b;
  return 0;
#endif
}

static int rp_smul_ovf(int64_t a, int64_t b, int64_t *r) {
#if defined(__GNUC__)
  return __builtin_mul_overflow(a, b, r);
#else
  (void)a;
  (void)b;
  (void)r;
  return 1;
#endif
}

static int rp_uadd_ovf(uint64_t a, uint64_t b, uint64_t *r) {
#if defined(__GNUC__)
  return __builtin_add_overflow(a, b, r);
#else
  if (a > UINT64_MAX - b) {
    return 1;
  }
  *r = a + b;
  return 0;
#endif
}

static int rp_umul_ovf(uint64_t a, uint64_t b, uint64_t *r) {
#if defined(__GNUC__)
  return __builtin_mul_overflow(a, b, r);
#else
  (void)a;
  (void)b;
  (void)r;
  return 1;
#endif
}

static int rp_binop(LangIrOp op, uint32_t t, const RpVal *a, const RpVal *b,
                    RpVal *out) {
  int is_uns = 0;
  if (!rp_type_domain(t, &is_uns) || !a->range_valid || !b->range_valid ||
      a->is_uns != is_uns || b->is_uns != is_uns) {
    return 0;
  }
  RpVal r = rp_unknown();
  if (!is_uns) {
    if (op == LIR_ADD) {
      int64_t lo = 0, hi = 0;
      if (rp_sadd_ovf(a->slo, b->slo, &lo) ||
          rp_sadd_ovf(a->shi, b->shi, &hi)) {
        return 0;
      }
      r = rp_signed(lo, hi);
    } else if (op == LIR_SUB) {
      int64_t lo = 0, hi = 0;
      if (rp_ssub_ovf(a->slo, b->shi, &lo) ||
          rp_ssub_ovf(a->shi, b->slo, &hi)) {
        return 0;
      }
      r = rp_signed(lo, hi);
    } else if (op == LIR_MUL) {
      int64_t c[4];
      if (rp_smul_ovf(a->slo, b->slo, &c[0]) ||
          rp_smul_ovf(a->slo, b->shi, &c[1]) ||
          rp_smul_ovf(a->shi, b->slo, &c[2]) ||
          rp_smul_ovf(a->shi, b->shi, &c[3])) {
        return 0;
      }
      int64_t lo = c[0], hi = c[0];
      for (int k = 1; k < 4; k++) {
        if (c[k] < lo) lo = c[k];
        if (c[k] > hi) hi = c[k];
      }
      r = rp_signed(lo, hi);
    } else {
      return 0;
    }
  } else {
    if (op == LIR_ADD) {
      uint64_t lo = 0, hi = 0;
      if (rp_uadd_ovf(a->ulo, b->ulo, &lo) ||
          rp_uadd_ovf(a->uhi, b->uhi, &hi)) {
        return 0;
      }
      r = rp_unsigned(lo, hi);
    } else if (op == LIR_SUB) {
      if (a->ulo < b->uhi) {
        return 0;
      }
      r = rp_unsigned(a->ulo - b->uhi, a->uhi - b->ulo);
    } else if (op == LIR_MUL) {
      uint64_t lo = 0, hi = 0;
      if (rp_umul_ovf(a->ulo, b->ulo, &lo) ||
          rp_umul_ovf(a->uhi, b->uhi, &hi)) {
        return 0;
      }
      r = rp_unsigned(lo, hi);
    } else {
      return 0;
    }
  }
  if (!rp_fits(t, &r)) {
    return 0;
  }
  *out = r;
  return 1;
}

static int rp_const_val(const RpVal *v, uint32_t t, int want_uns,
                        uint64_t *out_u, int64_t *out_s) {
  if (!v->range_valid || v->is_uns != want_uns) {
    return 0;
  }
  if (want_uns) {
    if (v->ulo != v->uhi) {
      return 0;
    }
    uint64_t x = v->ulo;
    if (t == LIR_T_U32) {
      x = (uint64_t)(uint32_t)x;
    } else if (t == LIR_T_BOOL) {
      x = x != 0u ? 1u : 0u;
    }
    if (out_u != NULL) *out_u = x;
    return 1;
  }
  if (v->slo != v->shi) {
    return 0;
  }
  int64_t x = v->slo;
  if (t == LIR_T_I32) {
    x = (int64_t)(int32_t)x;
  }
  if (out_s != NULL) *out_s = x;
  return 1;
}

static int rp_value_in_bounds(const RpVal *idx, uint64_t len) {
  if (!idx->range_valid) {
    return 0;
  }
  if (idx->is_uns) {
    return idx->uhi < len;
  }
  if (idx->slo < 0) {
    return 0;
  }
  return (uint64_t)idx->shi < len;
}

static int rp_value_nonzero(const RpVal *v) {
  if (!v->range_valid) {
    return 0;
  }
  if (v->is_uns) {
    return v->ulo > 0u;
  }
  return v->slo > 0 || v->shi < 0;
}

static int rp_value_excludes_min(const RpVal *v, uint32_t t) {
  if (!v->range_valid || v->is_uns) {
    return 0;
  }
  int64_t minv = t == LIR_T_I64 ? INT64_MIN : (int64_t)INT32_MIN;
  return v->slo > minv;
}

static int rp_value_excludes_minus_one(const RpVal *v) {
  if (!v->range_valid || v->is_uns) {
    return 0;
  }
  return v->shi < -1 || v->slo > -1;
}

static RpVal rp_shift_mask(uint32_t t, const RpVal *a, const RpVal *b,
                           int mask_mode, int op_and) {
  int is_uns = 0;
  if (!rp_type_domain(t, &is_uns)) {
    return rp_unknown();
  }
  if (op_and) {
    if (!is_uns) {
      for (int k = 0; k < 2; k++) {
        const RpVal *c = k == 0 ? a : b;
        const RpVal *o = k == 0 ? b : a;
        int64_t mask = 0;
        if (rp_const_val(c, t, 0, NULL, &mask) && mask >= 0) {
          int64_t hi = mask;
          if (o->range_valid && !o->is_uns && o->slo >= 0 &&
              o->shi < hi) {
            hi = o->shi;
          }
          return rp_signed(0, hi);
        }
      }
    } else {
      for (int k = 0; k < 2; k++) {
        const RpVal *c = k == 0 ? a : b;
        const RpVal *o = k == 0 ? b : a;
        uint64_t mask = 0;
        if (a->is_uns && b->is_uns &&
            rp_const_val(c, t, 1, &mask, NULL)) {
          uint64_t hi = mask;
          if (o->range_valid && o->is_uns && o->uhi < hi) {
            hi = o->uhi;
          }
          return rp_unsigned(0, hi);
        }
      }
    }
  }
  if (mask_mode != 0 && a->range_valid && b->range_valid && b->is_uns) {
    uint64_t sh = 0;
    if (rp_const_val(b, t, 1, &sh, NULL)) {
      uint64_t width = t == LIR_T_U64 || t == LIR_T_I64 ? 64u : 32u;
      if (sh < width) {
        if (is_uns && a->is_uns) {
          return rp_unsigned(a->ulo >> sh, a->uhi >> sh);
        }
        if (!is_uns && !a->is_uns && a->slo >= 0) {
          return rp_signed(a->slo >> sh, a->shi >> sh);
        }
      }
    }
  }
  return rp_unknown();
}

static RpVal rp_shl_val(uint32_t t, const RpVal *a, const RpVal *b) {
  int is_uns = 0;
  if (!rp_type_domain(t, &is_uns) || !is_uns || !a->range_valid ||
      !a->is_uns || !b->range_valid || !b->is_uns) {
    return rp_unknown();
  }
  uint64_t sh = 0;
  if (!rp_const_val(b, t, 1, &sh, NULL)) {
    return rp_unknown();
  }
  uint64_t width = t == LIR_T_U64 ? 64u : 32u;
  uint64_t max = t == LIR_T_U64 ? UINT64_MAX : (uint64_t)UINT32_MAX;
  if (sh >= width || sh >= 64u || a->uhi > (max >> sh)) {
    return rp_unknown();
  }
  return rp_unsigned(a->ulo << sh, a->uhi << sh);
}

static RpVal rp_divmod_val(LangIrOp op, uint32_t t, const RpVal *a,
                           const RpVal *b) {
  int is_uns = 0;
  if (!rp_type_domain(t, &is_uns) || !b->range_valid ||
      b->is_uns != is_uns) {
    return rp_unknown();
  }
  int a_ok = a->range_valid && a->is_uns == is_uns;
  if (is_uns) {
    if (b->ulo == 0u) {
      return rp_unknown();
    }
    if (op == LIR_MOD) {
      uint64_t hi = b->uhi - 1u;
      if (a_ok && a->uhi < hi) hi = a->uhi;
      return rp_unsigned(0, hi);
    }
    if (op == LIR_DIV && a_ok) {
      return rp_unsigned(a->ulo / b->uhi, a->uhi / b->ulo);
    }
    return rp_unknown();
  }
  /* Signed: only strictly positive divisors; the remainder follows the sign
   * of the dividend. */
  if (b->slo <= 0) {
    return rp_unknown();
  }
  if (op == LIR_MOD) {
    int64_t hi = b->shi - 1;
    if (a_ok && a->slo >= 0) {
      return rp_signed(0, a->shi < hi ? a->shi : hi);
    }
    return rp_signed(-hi, hi);
  }
  if (op == LIR_DIV && a_ok && a->slo >= 0) {
    return rp_signed(a->slo / b->shi, a->shi / b->slo);
  }
  return rp_unknown();
}

/* Full-width integer kinds whose IR representation covers every value; the
 * narrower source kinds are left unknown. */
static int rp_cast_kind_type(uint32_t kind, uint32_t *out) {
  if (kind == (uint32_t)LANG_TYPE_I32) {
    *out = LIR_T_I32;
  } else if (kind == (uint32_t)LANG_TYPE_I64) {
    *out = LIR_T_I64;
  } else if (kind == (uint32_t)LANG_TYPE_U32) {
    *out = LIR_T_U32;
  } else if (kind == (uint32_t)LANG_TYPE_U64) {
    *out = LIR_T_U64;
  } else {
    return 0;
  }
  return 1;
}

/* An integer cast keeps the numeric value when the whole source range is
 * representable in the target; anything else may trap or wrap -> unknown. */
static RpVal rp_cast_val(const LangIrInstr *in, const RpVal *a) {
  uint32_t src = 0u;
  uint32_t dst = 0u;
  int dst_uns = 0;
  if (!a->range_valid ||
      !rp_cast_kind_type(in->b & LANG_IR_CAST_SRC_MASK, &src) ||
      !rp_cast_kind_type(in->a & LANG_IR_CAST_SRC_MASK, &dst) ||
      dst != in->type || !rp_type_domain(dst, &dst_uns) ||
      !rp_fits(src, a)) {
    return rp_unknown();
  }
  RpVal r;
  if (a->is_uns == dst_uns) {
    r = a->is_uns ? rp_unsigned(a->ulo, a->uhi) : rp_signed(a->slo, a->shi);
  } else if (dst_uns) {
    if (a->slo < 0) {
      return rp_unknown();
    }
    r = rp_unsigned((uint64_t)a->slo, (uint64_t)a->shi);
  } else {
    if (a->uhi > (uint64_t)INT64_MAX) {
      return rp_unknown();
    }
    r = rp_signed((int64_t)a->ulo, (int64_t)a->uhi);
  }
  return rp_fits(dst, &r) ? r : rp_unknown();
}

/* Decide a comparison from operand ranges; sets *known and *value only when
 * every concrete pair of values in the ranges yields the same result. */
static void rp_cmp_range(LangIrOp op, const RpVal *a, const RpVal *b,
                         int *known, int *value) {
  *known = 0;
  *value = 0;
  if (!a->range_valid || !b->range_valid || a->is_uns != b->is_uns) {
    return;
  }
  int64_t alo, ahi, blo, bhi;
  uint64_t ualo, uahi, ublo, ubhi;
  if (!a->is_uns) {
    alo = a->slo; ahi = a->shi; blo = b->slo; bhi = b->shi;
    ualo = uahi = ublo = ubhi = 0;
  } else {
    alo = ahi = blo = bhi = 0;
    ualo = a->ulo; uahi = a->uhi; ublo = b->ulo; ubhi = b->uhi;
  }
  int uns = a->is_uns;
  switch (op) {
    case LIR_EQ:
      if (!uns && alo == ahi && blo == bhi) {
        *known = 1; *value = alo == blo;
      } else if (uns && ualo == uahi && ublo == ubhi) {
        *known = 1; *value = ualo == ublo;
      } else if ((!uns && (ahi < blo || bhi < alo)) ||
                 (uns && (uahi < ublo || ubhi < ualo))) {
        *known = 1; *value = 0;
      }
      break;
    case LIR_NE:
      if (!uns && alo == ahi && blo == bhi) {
        *known = 1; *value = alo != blo;
      } else if (uns && ualo == uahi && ublo == ubhi) {
        *known = 1; *value = ualo != ublo;
      } else if ((!uns && (ahi < blo || bhi < alo)) ||
                 (uns && (uahi < ublo || ubhi < ualo))) {
        *known = 1; *value = 1;
      }
      break;
    case LIR_LT:
      if (!uns) {
        if (ahi < blo) { *known = 1; *value = 1; }
        else if (alo >= bhi) { *known = 1; *value = 0; }
      } else {
        if (uahi < ublo) { *known = 1; *value = 1; }
        else if (ualo >= ubhi) { *known = 1; *value = 0; }
      }
      break;
    case LIR_LE:
      if (!uns) {
        if (ahi <= blo) { *known = 1; *value = 1; }
        else if (alo > bhi) { *known = 1; *value = 0; }
      } else {
        if (uahi <= ublo) { *known = 1; *value = 1; }
        else if (ualo > ubhi) { *known = 1; *value = 0; }
      }
      break;
    case LIR_GT:
      if (!uns) {
        if (alo > bhi) { *known = 1; *value = 1; }
        else if (ahi <= blo) { *known = 1; *value = 0; }
      } else {
        if (ualo > ubhi) { *known = 1; *value = 1; }
        else if (uahi <= ublo) { *known = 1; *value = 0; }
      }
      break;
    case LIR_GE:
      if (!uns) {
        if (alo >= bhi) { *known = 1; *value = 1; }
        else if (ahi < blo) { *known = 1; *value = 0; }
      } else {
        if (ualo >= ubhi) { *known = 1; *value = 1; }
        else if (uahi < ublo) { *known = 1; *value = 0; }
      }
      break;
    default:
      break;
  }
}

static int rp_stack_push(RpVal **st, size_t *n, size_t *cap,
                         const RpVal *v) {
  if (*n == *cap) {
    size_t nc = *cap == 0 ? 16u : *cap * 2u;
    RpVal *g = (RpVal *)realloc(*st, nc * sizeof(RpVal));
    if (g == NULL) {
      return -1;
    }
    *st = g;
    *cap = nc;
  }
  (*st)[(*n)++] = *v;
  return 0;
}

static RpVal rp_stack_pop(RpVal *st, size_t *n) {
  if (*n == 0u) {
    return rp_unknown();
  }
  return st[--(*n)];
}

static void rp_locals_reset(RpVal *locals, size_t n) {
  for (size_t i = 0; i < n; i++) {
    locals[i] = rp_unknown();
  }
}

void lang_ir_range_proof_free(LangIrRangeProof *p) {
  if (p == NULL) {
    return;
  }
  free(p->flags);
  free(p->str_len);
  memset(p, 0, sizeof(*p));
}

static void rp_reset_addressed(RpVal *locals, size_t n,
                               const unsigned char *addr_taken) {
  if (locals == NULL || addr_taken == NULL) {
    return;
  }
  for (size_t i = 0; i < n; i++) {
    if (addr_taken[i] != 0u) {
      locals[i] = rp_unknown();
    }
  }
}

static int rp_sim_instr(const LangIrModule *mod, const LangIrFunction *fn,
                        RpVal *locals, RpVal **stp, size_t *snp,
                        size_t *scapp, const unsigned char *addr_taken,
                        const LangIrInstr *in, int cfg_mode,
                        uint8_t *out_flags, uint64_t *out_slen) {
  RpVal *st = *stp;
  size_t sn = *snp;
  size_t scap = *scapp;
  int failed = 0;
  uint8_t fl = 0;
  uint64_t slen = 0;
  uint32_t t = in->type;
    switch (in->op) {
      case LIR_NOP:
        break;
      case LIR_LABEL:
      case LIR_JMP:
        if (!cfg_mode) {
          sn = 0;
          rp_locals_reset(locals, fn->n_locals);
        }
        break;
      case LIR_JZ:
      case LIR_JNZ: {
        (void)rp_stack_pop(st, &sn);
        if (!cfg_mode) {
          sn = 0;
          rp_locals_reset(locals, fn->n_locals);
        }
        break;
      }
      case LIR_PUSH_I32: {
        RpVal v = rp_signed((int64_t)(int32_t)in->i64,
                            (int64_t)(int32_t)in->i64);
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_PUSH_I64: {
        RpVal v = rp_signed(in->i64, in->i64);
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_PUSH_U32: {
        RpVal v = rp_unsigned((uint64_t)(uint32_t)in->u64,
                              (uint64_t)(uint32_t)in->u64);
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_PUSH_U64: {
        RpVal v = rp_unsigned(in->u64, in->u64);
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_PUSH_BOOL: {
        uint64_t b = in->u64 != 0u ? 1u : 0u;
        RpVal v = rp_unsigned(b, b);
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_PUSH_STR: {
        RpVal v = rp_unknown();
        if ((size_t)in->a < mod->n_strings) {
          v.str_known = 1;
          v.str_len = (uint64_t)mod->strings[in->a].len;
        }
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_PUSH_F64:
      case LIR_FN_ADDR:
      case LIR_LOAD_GLOBAL:
      case LIR_LADDR_GLOBAL: {
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_LOAD_LOCAL: {
        RpVal v = rp_unknown();
        if ((size_t)in->a < fn->n_locals) {
          v = locals[in->a];
        }
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_STORE_LOCAL: {
        RpVal v = rp_stack_pop(st, &sn);
        if ((size_t)in->a < fn->n_locals) {
          locals[in->a] = v;
        }
        break;
      }
      case LIR_STORE_GLOBAL:
        (void)rp_stack_pop(st, &sn);
        break;
      case LIR_ARRAY_NEW: {
        for (uint32_t k = 0; k < in->a; k++) {
          (void)rp_stack_pop(st, &sn);
        }
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_ARRAY_GET: {
        RpVal idx = rp_stack_pop(st, &sn);
        (void)rp_stack_pop(st, &sn);
        if ((size_t)t < mod->n_types) {
          const LangIrType *ty = &mod->types[t];
          uint64_t len = ty->len < 0 ? 0u : (uint64_t)ty->len;
          if (rp_value_in_bounds(&idx, len)) {
            fl |= LANG_IR_PROOF_INDEX_BOUNDS;
          }
        }
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_ARRAY_SET: {
        (void)rp_stack_pop(st, &sn); /* value */
        RpVal idx = rp_stack_pop(st, &sn);
        (void)rp_stack_pop(st, &sn); /* array */
        if ((size_t)t < mod->n_types) {
          const LangIrType *ty = &mod->types[t];
          uint64_t len = ty->len < 0 ? 0u : (uint64_t)ty->len;
          if (rp_value_in_bounds(&idx, len)) {
            fl |= LANG_IR_PROOF_INDEX_BOUNDS;
          }
        }
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_STR_GET: {
        RpVal idx = rp_stack_pop(st, &sn);
        RpVal s = rp_stack_pop(st, &sn);
        if (s.str_known && rp_value_in_bounds(&idx, s.str_len)) {
          fl |= LANG_IR_PROOF_STR_BOUNDS;
          slen = s.str_len;
        }
        RpVal v = rp_unsigned(0, 255);
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_STRUCT_NEW: {
        for (uint32_t k = 0; k < in->a; k++) {
          (void)rp_stack_pop(st, &sn);
        }
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_STRUCT_GET:
        (void)rp_stack_pop(st, &sn);
        {
          RpVal v = rp_unknown();
          if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        }
        break;
      case LIR_STRUCT_SET: {
        (void)rp_stack_pop(st, &sn);
        (void)rp_stack_pop(st, &sn);
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_ENUM_NEW: {
        for (uint32_t k = 0; k < in->b; k++) {
          (void)rp_stack_pop(st, &sn);
        }
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_ENUM_TAG:
      case LIR_ENUM_PAYLOAD: {
        (void)rp_stack_pop(st, &sn);
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_LADDR_LOCAL: {
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_VIEW_NEW:
        (void)rp_stack_pop(st, &sn);
        (void)rp_stack_pop(st, &sn);
        {
          RpVal v = rp_unknown();
          if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        }
        break;
      case LIR_LFIELD_ADDR:
      case LIR_PTR_LOAD:
      case LIR_VIEW_GET:
      case LIR_VIEW_TARGET:
      case LIR_STR_LEN:
      case LIR_CAST:
      case LIR_NOT:
      case LIR_BITNOT:
      case LIR_BOX_NEW:
      case LIR_BOX_GET: {
        RpVal a = rp_stack_pop(st, &sn);
        RpVal v = rp_unknown();
        if (in->op == LIR_NOT) {
          v = rp_unsigned(0, 1);
        } else if (in->op == LIR_CAST) {
          v = rp_cast_val(in, &a);
        } else if (in->op == LIR_STR_LEN && a.str_known &&
                   a.str_len <= (uint64_t)UINT32_MAX) {
          v = rp_unsigned(a.str_len, a.str_len);
        }
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_LARRAY_ADDR: {
        RpVal idx = rp_stack_pop(st, &sn);
        (void)rp_stack_pop(st, &sn);
        if ((size_t)t < mod->n_types) {
          const LangIrType *ty = &mod->types[t];
          uint64_t len = ty->len < 0 ? 0u : (uint64_t)ty->len;
          if (rp_value_in_bounds(&idx, len)) {
            fl |= LANG_IR_PROOF_INDEX_BOUNDS;
          }
        }
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_PTR_STORE:
      case LIR_VIEW_SET:
      case LIR_VIEW_INDEX_ADDR:
      case LIR_VIEW_INDEX_GET:
      case LIR_BOX_SET: {
        if (in->op == LIR_PTR_STORE || in->op == LIR_VIEW_SET) {
          rp_reset_addressed(locals, fn->n_locals, addr_taken);
        }
        (void)rp_stack_pop(st, &sn);
        (void)rp_stack_pop(st, &sn);
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_VIEW_INDEX_SET: {
        rp_reset_addressed(locals, fn->n_locals, addr_taken);
        (void)rp_stack_pop(st, &sn);
        (void)rp_stack_pop(st, &sn);
        (void)rp_stack_pop(st, &sn);
        RpVal v = rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_BOX_FREE:
        (void)rp_stack_pop(st, &sn);
        break;
      case LIR_NEG: {
        RpVal a = rp_stack_pop(st, &sn);
        RpVal v = rp_unknown();
        int is_uns = 0;
        if (rp_type_domain(t, &is_uns) && !is_uns && a.range_valid &&
            !a.is_uns && a.slo != INT64_MIN) {
          int64_t lo = 0, hi = 0;
          if (!rp_ssub_ovf(0, a.shi, &lo) &&
              !rp_ssub_ovf(0, a.slo, &hi)) {
            RpVal r = rp_signed(lo, hi);
            if (rp_fits(t, &r)) {
              v = r;
              fl |= LANG_IR_PROOF_NO_SIGNED_OVERFLOW;
            }
          }
        }
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
      case LIR_MOD:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR: {
        RpVal b = rp_stack_pop(st, &sn);
        RpVal a = rp_stack_pop(st, &sn);
        RpVal v = rp_unknown();
        int is_uns = 0;
        if (rp_type_domain(t, &is_uns) &&
            (in->op == LIR_ADD || in->op == LIR_SUB ||
             in->op == LIR_MUL)) {
          RpVal r;
          if (rp_binop(in->op, t, &a, &b, &r)) {
            v = r;
            if (!is_uns) {
              fl |= LANG_IR_PROOF_NO_SIGNED_OVERFLOW;
            }
          }
        } else if (in->op == LIR_BITAND) {
          if (rp_type_domain(t, &is_uns)) {
            v = rp_shift_mask(t, &a, &b, 0, 1);
          }
        } else if (in->op == LIR_SHR) {
          if (rp_type_domain(t, &is_uns)) {
            v = rp_shift_mask(t, &a, &b, 1, 0);
          }
        } else if (in->op == LIR_SHL) {
          v = rp_shl_val(t, &a, &b);
        } else if (in->op == LIR_DIV || in->op == LIR_MOD) {
          if (rp_type_domain(t, &is_uns) && rp_value_nonzero(&b)) {
            fl |= LANG_IR_PROOF_DIV_NONZERO;
            if (is_uns || rp_value_excludes_minus_one(&b) ||
                rp_value_excludes_min(&a, t)) {
              fl |= LANG_IR_PROOF_DIV_NO_OVERFLOW;
            }
            v = rp_divmod_val(in->op, t, &a, &b);
          }
        }
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE: {
        RpVal b = rp_stack_pop(st, &sn);
        RpVal a = rp_stack_pop(st, &sn);
        int known = 0, value = 0;
        rp_cmp_range(in->op, &a, &b, &known, &value);
        RpVal v = known ? rp_unsigned((uint64_t)value,
                                      (uint64_t)value)
                        : rp_unsigned(0, 1);
        if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        break;
      }
      case LIR_DUP: {
        RpVal top = sn > 0u ? st[sn - 1u] : rp_unknown();
        if (rp_stack_push(&st, &sn, &scap, &top) != 0) failed = 1;
        break;
      }
      case LIR_POP:
        (void)rp_stack_pop(st, &sn);
        break;
      case LIR_CALL: {
        const LangIrFunction *callee = NULL;
        size_t argc = (size_t)in->b;
        if ((size_t)in->a < mod->n_funcs) {
          callee = &mod->funcs[in->a];
          argc = callee->n_params;
        }
        for (size_t k = 0; k < argc; k++) {
          (void)rp_stack_pop(st, &sn);
        }
        rp_reset_addressed(locals, fn->n_locals, addr_taken);
        if (callee != NULL && callee->ret_type != LIR_T_VOID) {
          RpVal v = rp_unknown();
          if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        }
        break;
      }
      case LIR_CALL_INDIRECT: {
        size_t argc = (size_t)in->b + 1u;
        for (size_t k = 0; k < argc; k++) {
          (void)rp_stack_pop(st, &sn);
        }
        rp_reset_addressed(locals, fn->n_locals, addr_taken);
        int has_ret = in->type != LIR_T_VOID;
        if (in->a < mod->n_types && mod->types[in->a].kind == LIR_T_FN) {
          has_ret = mod->types[in->a].fn_ret != LIR_T_VOID;
        }
        if (has_ret) {
          RpVal v = rp_unknown();
          if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        size_t argc = (size_t)in->b;
        if ((in->a == (uint32_t)LIR_B_ASSERT ||
             in->a == (uint32_t)LIR_B_CONTRACT) &&
            argc == 1u && sn > 0u) {
          const RpVal *cond = &st[sn - 1u];
          if (cond->range_valid &&
              ((cond->is_uns && cond->ulo > 0u) ||
               (!cond->is_uns && cond->slo > 0))) {
            fl |= in->a == (uint32_t)LIR_B_ASSERT
                      ? LANG_IR_PROOF_ASSERT_TRUE
                      : LANG_IR_PROOF_CONTRACT_TRUE;
          }
        }
        for (size_t k = 0; k < argc; k++) {
          (void)rp_stack_pop(st, &sn);
        }
        rp_reset_addressed(locals, fn->n_locals, addr_taken);
        if (lang_ir_builtin_ret_type(in->a) != LIR_T_VOID) {
          RpVal v = rp_unknown();
          if (rp_stack_push(&st, &sn, &scap, &v) != 0) failed = 1;
        }
        break;
      }
      case LIR_RET:
        if (in->type != LIR_T_VOID) {
          (void)rp_stack_pop(st, &sn);
        }
        break;
      default:
        sn = 0;
        rp_locals_reset(locals, fn->n_locals);
        break;
    }
  if (fl != 0u) {
    *out_flags = (uint8_t)(*out_flags | fl);
  }
  if (slen != 0u) {
    *out_slen = slen;
  }
  *stp = st;
  *snp = sn;
  *scapp = scap;
  return failed;
}

static int rp_mark_addr_taken(const LangIrFunction *fn,
                              unsigned char **out_mask) {
  *out_mask = NULL;
  if (fn->n_locals == 0u) {
    return 0;
  }
  unsigned char *mask =
      (unsigned char *)calloc(fn->n_locals, sizeof(unsigned char));
  if (mask == NULL) {
    return -1;
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    if (fn->instrs[i].op == LIR_LADDR_LOCAL &&
        (size_t)fn->instrs[i].a < fn->n_locals) {
      mask[fn->instrs[i].a] = 1u;
    }
  }
  *out_mask = mask;
  return 0;
}

/* Conservative linear fallback used only when CFG construction fails. */
static int rp_compute_linear(const LangIrModule *mod,
                             const LangIrFunction *fn, LangIrRangeProof *out) {
  size_t n = fn->n_instrs;
  RpVal *locals = NULL;
  RpVal *st = NULL;
  size_t sn = 0, scap = 0;
  int failed = 0;
  if (out->flags == NULL || out->str_len == NULL) {
    failed = 1;
  }
  if (!failed && fn->n_locals > 0u) {
    locals = (RpVal *)calloc(fn->n_locals, sizeof(RpVal));
    if (locals == NULL) {
      failed = 1;
    }
  }
  if (failed) {
    lang_ir_range_proof_free(out);
    return 1;
  }
  unsigned char *addr_taken = NULL;
  if (rp_mark_addr_taken(fn, &addr_taken) != 0) {
    free(locals);
    lang_ir_range_proof_free(out);
    return 1;
  }
  for (size_t i = 0; i < n && !failed; i++) {
    uint8_t fl = 0;
    uint64_t slen = 0;
    failed = rp_sim_instr(mod, fn, locals, &st, &sn, &scap,
                          addr_taken, &fn->instrs[i], 0, &fl,
                          &slen);
    if (!failed) {
      if (fl != 0u) {
        out->flags[i] |= fl;
      }
      if (slen != 0u) {
        out->str_len[i] = slen;
      }
    }
  }
  free(addr_taken);
  free(locals);
  free(st);
  if (failed) {
    lang_ir_range_proof_free(out);
    return 1;
  }
  return 0;
}

typedef struct RpState {
  int seen;
  int bad;
  RpVal *locals;   /* length fn->n_locals, or NULL when zero locals */
  RpVal *stack;    /* length depth */
  size_t depth;
  size_t cap;
} RpState;

static int rp_val_same(const RpVal *a, const RpVal *b) {
  return a->range_valid == b->range_valid && a->is_uns == b->is_uns &&
         a->slo == b->slo && a->shi == b->shi && a->ulo == b->ulo &&
         a->uhi == b->uhi && a->str_known == b->str_known &&
         a->str_len == b->str_len;
}

/* Lattice join: the interval hull of both inputs. A value reaching the join
 * may come from either predecessor, so the result must contain both ranges
 * (intersecting them would "prove" facts that hold on only one path). */
static RpVal rp_join_val(const RpVal *a, const RpVal *b) {
  RpVal r = rp_unknown();
  if (a->range_valid && b->range_valid && a->is_uns == b->is_uns) {
    if (!a->is_uns) {
      r = rp_signed(a->slo < b->slo ? a->slo : b->slo,
                    a->shi > b->shi ? a->shi : b->shi);
    } else {
      r = rp_unsigned(a->ulo < b->ulo ? a->ulo : b->ulo,
                      a->uhi > b->uhi ? a->uhi : b->uhi);
    }
  }
  if (a->str_known && b->str_known && a->str_len == b->str_len) {
    r.str_known = 1;
    r.str_len = a->str_len;
  }
  return r;
}

/* Fixpoint rounds joined exactly before widening to literal thresholds, and
 * the round after which endpoints jump straight to their type limits. */
#define RP_WIDEN_THRESHOLD_ROUND 12u
#define RP_WIDEN_LIMIT_ROUND 64u

/* Candidate widening endpoints: each integer literal k in the function plus
 * its neighbours k-1 and k+1 (where `<`, `<=`, `>` and `>=` guards settle).
 * Literals beyond the cap are ignored, which only costs precision. */
#define RP_MAX_THRESHOLDS 96u

typedef struct RpThresholds {
  int64_t s[RP_MAX_THRESHOLDS];
  uint64_t u[RP_MAX_THRESHOLDS];
  size_t n_s;
  size_t n_u;
} RpThresholds;

static void rp_add_threshold_s(RpThresholds *t, int64_t v) {
  for (size_t i = 0; i < t->n_s; i++) {
    if (t->s[i] == v) {
      return;
    }
  }
  if (t->n_s < RP_MAX_THRESHOLDS) {
    t->s[t->n_s++] = v;
  }
}

static void rp_add_threshold_u(RpThresholds *t, uint64_t v) {
  for (size_t i = 0; i < t->n_u; i++) {
    if (t->u[i] == v) {
      return;
    }
  }
  if (t->n_u < RP_MAX_THRESHOLDS) {
    t->u[t->n_u++] = v;
  }
}

static void rp_collect_thresholds(const LangIrFunction *fn,
                                  RpThresholds *out) {
  memset(out, 0, sizeof(*out));
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_PUSH_I32 || in->op == LIR_PUSH_I64) {
      int64_t k = in->op == LIR_PUSH_I32 ? (int64_t)(int32_t)in->i64
                                         : in->i64;
      rp_add_threshold_s(out, k);
      if (k > INT64_MIN) rp_add_threshold_s(out, k - 1);
      if (k < INT64_MAX) rp_add_threshold_s(out, k + 1);
    } else if (in->op == LIR_PUSH_U32 || in->op == LIR_PUSH_U64) {
      uint64_t k = in->op == LIR_PUSH_U32 ? (uint64_t)(uint32_t)in->u64
                                          : in->u64;
      rp_add_threshold_u(out, k);
      if (k > 0u) rp_add_threshold_u(out, k - 1u);
      if (k < UINT64_MAX) rp_add_threshold_u(out, k + 1u);
    }
  }
}

static void rp_type_limits(uint32_t t, int is_uns, int64_t *lo_s,
                           int64_t *hi_s, uint64_t *lo_u, uint64_t *hi_u) {
  if (is_uns) {
    *lo_u = 0u;
    switch (t) {
      case LIR_T_BOOL: *hi_u = 1u; break;
      case LIR_T_U32: *hi_u = (uint64_t)UINT32_MAX; break;
      default: *hi_u = UINT64_MAX; break;
    }
    return;
  }
  *hi_s = t == LIR_T_I32 ? (int64_t)INT32_MAX : INT64_MAX;
  *lo_s = t == LIR_T_I32 ? (int64_t)INT32_MIN : INT64_MIN;
}

/* Join `b` into the accumulated `a`, pushing every endpoint that still grows
 * outwards: to the nearest enclosing threshold (level 1) or to the limit of
 * `type` (level 2, or no threshold left). Stable endpoints are kept, so a
 * loop counter starting at 0 never loses its lower bound. */
static RpVal rp_widen_val(const RpVal *a, const RpVal *b, uint32_t type,
                          const RpThresholds *thr, int level) {
  RpVal r = rp_join_val(a, b);
  if (!r.range_valid) {
    return r;
  }
  /* Values outside the declared type fall back to the 64-bit limits. */
  uint32_t lim = rp_fits(type, &r) ? type : LANG_IR_NO_INDEX;
  if (!r.is_uns) {
    int64_t lo = 0, hi = 0;
    rp_type_limits(lim, 0, &lo, &hi, NULL, NULL);
    for (size_t i = 0; level < 2 && i < thr->n_s; i++) {
      int64_t k = thr->s[i];
      if (k <= r.slo && k > lo) lo = k;
      if (k >= r.shi && k < hi) hi = k;
    }
    if (r.slo < a->slo) r.slo = lo;
    if (r.shi > a->shi) r.shi = hi;
  } else {
    uint64_t lo = 0, hi = 0;
    rp_type_limits(lim, 1, NULL, NULL, &lo, &hi);
    for (size_t i = 0; level < 2 && i < thr->n_u; i++) {
      uint64_t k = thr->u[i];
      if (k <= r.ulo && k > lo) lo = k;
      if (k >= r.uhi && k < hi) hi = k;
    }
    if (r.ulo < a->ulo) r.ulo = lo;
    if (r.uhi > a->uhi) r.uhi = hi;
  }
  return r;
}

static int rp_state_init_copy(RpState *dst, const RpVal *locals,
                              size_t n_locals, const RpVal *stack,
                              size_t depth) {
  memset(dst, 0, sizeof(*dst));
  dst->seen = 1;
  if (n_locals > 0u) {
    dst->locals = (RpVal *)calloc(n_locals, sizeof(RpVal));
    if (dst->locals == NULL) {
      return -1;
    }
    if (locals != NULL) {
      memcpy(dst->locals, locals, n_locals * sizeof(RpVal));
    }
  }
  if (depth > 0u) {
    dst->stack = (RpVal *)malloc(depth * sizeof(RpVal));
    if (dst->stack == NULL) {
      free(dst->locals);
      dst->locals = NULL;
      return -1;
    }
    memcpy(dst->stack, stack, depth * sizeof(RpVal));
    dst->depth = depth;
    dst->cap = depth;
  }
  return 0;
}

static int rp_state_merge(RpState *dst, const LangIrFunction *fn,
                          const RpVal *locals, size_t n_locals,
                          const RpVal *stack,
                          size_t depth, int widen, const RpThresholds *thr,
                          int *changed) {
  if (!dst->seen) {
    if (rp_state_init_copy(dst, locals, n_locals, stack, depth) != 0) {
      return -1;
    }
    *changed = 1;
    return 0;
  }
  if (dst->depth != depth) {
    return 1;
  }
  for (size_t j = 0; j < n_locals; j++) {
    RpVal merged = widen != 0
                       ? rp_widen_val(&dst->locals[j], &locals[j],
                                      fn->locals[j].type, thr, widen)
                       : rp_join_val(&dst->locals[j], &locals[j]);
    if (!rp_val_same(&merged, &dst->locals[j])) {
      dst->locals[j] = merged;
      *changed = 1;
    }
  }
  for (size_t j = 0; j < depth; j++) {
    RpVal merged = widen != 0
                       ? rp_widen_val(&dst->stack[j], &stack[j],
                                      LANG_IR_NO_INDEX, thr, widen)
                       : rp_join_val(&dst->stack[j], &stack[j]);
    if (!rp_val_same(&merged, &dst->stack[j])) {
      dst->stack[j] = merged;
      *changed = 1;
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Branch-refined induction/interval facts                                */
/* ---------------------------------------------------------------------- */

/* A normalized relation `local cmp rhs` derived from the comparison feeding a
 * conditional terminator, where rhs is another local (`rhs_local`) or, when
 * `rhs_local` is LANG_SSA_NONE, the constant ks/ku. The relation is true
 * exactly when the branch condition value is true (any NOT in front of the
 * branch is folded into `cmp`). Intervals are derived in the local's own
 * domain. */
typedef struct RpBranchRef {
  uint32_t local;
  uint32_t rhs_local;
  LangIrOp cmp;
  uint32_t type;
  int is_uns;
  int64_t ks;
  uint64_t ku;
} RpBranchRef;

typedef struct RpBranchFact {
  int valid; /* pattern matched and comparison has an interval meaning */
  RpBranchRef ref;
} RpBranchFact;

static int rp_is_cmp_op(LangIrOp op) {
  return op == LIR_EQ || op == LIR_NE || op == LIR_LT || op == LIR_LE ||
         op == LIR_GT || op == LIR_GE;
}

static LangIrOp rp_swap_cmp(LangIrOp op) {
  switch (op) {
    case LIR_LT: return LIR_GT;
    case LIR_LE: return LIR_GE;
    case LIR_GT: return LIR_LT;
    case LIR_GE: return LIR_LE;
    default: return op; /* EQ/NE are symmetric */
  }
}

static LangIrOp rp_negate_cmp(LangIrOp op) {
  switch (op) {
    case LIR_LT: return LIR_GE;
    case LIR_LE: return LIR_GT;
    case LIR_GT: return LIR_LE;
    case LIR_GE: return LIR_LT;
    case LIR_EQ: return LIR_NE;
    case LIR_NE: return LIR_EQ;
    default: return LIR_NOP;
  }
}

/* Decode a constant-producing push that matches the comparison domain. */
static int rp_push_const(const LangIrInstr *in, int is_uns, int64_t *ks,
                         uint64_t *ku) {
  if (is_uns) {
    if (in->op == LIR_PUSH_U32) {
      *ku = (uint64_t)(uint32_t)in->u64;
      return 1;
    }
    if (in->op == LIR_PUSH_U64) {
      *ku = in->u64;
      return 1;
    }
    if (in->op == LIR_PUSH_BOOL) {
      *ku = in->u64 != 0u ? 1u : 0u;
      return 1;
    }
    return 0;
  }
  if (in->op == LIR_PUSH_I32) {
    *ks = (int64_t)(int32_t)in->i64;
    return 1;
  }
  if (in->op == LIR_PUSH_I64) {
    *ks = in->i64;
    return 1;
  }
  return 0;
}

/* Match `LOAD_LOCAL L; PUSH k; CMP [; NOT] ; JZ/JNZ` at the end of the block
 * `[start, end)`. The stack-machine operand order is left = first pushed, so
 * `PUSH k; LOAD_LOCAL L; CMP` yields the mirrored relation. A single adjacent
 * NOT in front of the branch (the optimizer's branch-inversion pattern) is
 * folded in. `LOAD_LOCAL A; LOAD_LOCAL B; CMP` over two distinct same-typed
 * locals is matched as well. Any intervening instruction, other operand,
 * aggregate or float comparison fails the match (fail-closed). */
static RpBranchFact rp_branch_fact(const LangIrModule *mod,
                                   const LangIrFunction *fn, size_t start,
                                   size_t end) {
  RpBranchFact fact;
  memset(&fact, 0, sizeof(fact));
  if (end < start + 4u) {
    return fact;
  }
  size_t term = end - 1u;
  LangIrOp termop = fn->instrs[term].op;
  if (termop != LIR_JZ && termop != LIR_JNZ) {
    return fact;
  }
  size_t p = term;
  int inverted = 0;
  if (p > start && fn->instrs[p - 1u].op == LIR_NOT) {
    inverted = 1;
    p--;
  }
  if (p < start + 3u) {
    return fact;
  }
  const LangIrInstr *cmp = &fn->instrs[p - 1u];
  if (!rp_is_cmp_op(cmp->op)) {
    return fact;
  }
  /* Stack-machine operand order: the deeper (earlier pushed) operand is the
   * left operand of the comparison. */
  const LangIrInstr *deep = &fn->instrs[p - 3u];
  const LangIrInstr *top = &fn->instrs[p - 2u];
  const LangIrInstr *ld = NULL;
  const LangIrInstr *cs = NULL;
  int swap = 0;
  int both = 0;
  if (deep->op == LIR_LOAD_LOCAL && top->op == LIR_LOAD_LOCAL) {
    /* A self-comparison carries no interval information. */
    if (deep->a == top->a) {
      return fact;
    }
    ld = deep;
    cs = top;
    both = 1;
  } else if (deep->op == LIR_LOAD_LOCAL) {
    ld = deep;
    cs = top;
  } else if (top->op == LIR_LOAD_LOCAL) {
    ld = top;
    cs = deep;
    swap = 1;
  } else {
    return fact;
  }
  (void)mod;
  if ((size_t)ld->a >= fn->n_locals) {
    return fact;
  }
  uint32_t lt = fn->locals[ld->a].type;
  int is_uns = 0;
  if (!rp_type_domain(lt, &is_uns)) {
    return fact;
  }
  /* The comparison operand type must agree with the local's domain so the
   * constant decode below is unambiguous. */
  if (cmp->type != lt) {
    return fact;
  }
  int64_t ks = 0;
  uint64_t ku = 0;
  if (both) {
    if ((size_t)cs->a >= fn->n_locals || fn->locals[cs->a].type != lt) {
      return fact;
    }
  } else if (!rp_push_const(cs, is_uns, &ks, &ku)) {
    return fact;
  }
  LangIrOp op = swap ? rp_swap_cmp(cmp->op) : cmp->op;
  if (inverted) {
    op = rp_negate_cmp(op);
    if (op == LIR_NOP) {
      return fact;
    }
  }
  fact.valid = 1;
  fact.ref.local = ld->a;
  fact.ref.rhs_local = both ? cs->a : LANG_SSA_NONE;
  fact.ref.cmp = op;
  fact.ref.type = lt;
  fact.ref.is_uns = is_uns;
  fact.ref.ks = ks;
  fact.ref.ku = ku;
  return fact;
}

/* Interval of a compared local: its tracked range clamped to the declared
 * type, or the whole type when nothing (or another domain) is tracked. */
static RpVal rp_operand_range(const RpVal *cur, uint32_t type, int is_uns) {
  int use = cur->range_valid && cur->is_uns == is_uns;
  if (!is_uns) {
    int64_t lo = 0, hi = 0;
    rp_type_limits(type, 0, &lo, &hi, NULL, NULL);
    if (use && cur->slo > lo) lo = cur->slo;
    if (use && cur->shi < hi) hi = cur->shi;
    return rp_signed(lo, hi);
  }
  uint64_t lo = 0, hi = 0;
  rp_type_limits(type, 1, NULL, NULL, &lo, &hi);
  if (use && cur->ulo > lo) lo = cur->ulo;
  if (use && cur->uhi < hi) hi = cur->uhi;
  return rp_unsigned(lo, hi);
}

/* Narrow `*a` to the values for which `a op b` can hold for some value of
 * `b`. Both ranges are valid and share a domain. Returns 0 when no value
 * qualifies (the relation is infeasible). */
static int rp_refine_range(LangIrOp op, RpVal *a, const RpVal *b) {
  if (!a->is_uns) {
    int64_t lo = a->slo, hi = a->shi;
    switch (op) {
      case LIR_EQ:
        if (b->slo > lo) lo = b->slo;
        if (b->shi < hi) hi = b->shi;
        break;
      case LIR_NE:
        if (b->slo == b->shi) {
          if (lo == hi && lo == b->slo) return 0;
          if (lo == b->slo) {
            lo++;
          } else if (hi == b->slo) {
            hi--;
          }
        }
        break;
      case LIR_LT:
        if (b->shi == INT64_MIN) return 0;
        if (b->shi - 1 < hi) hi = b->shi - 1;
        break;
      case LIR_LE:
        if (b->shi < hi) hi = b->shi;
        break;
      case LIR_GT:
        if (b->slo == INT64_MAX) return 0;
        if (b->slo + 1 > lo) lo = b->slo + 1;
        break;
      case LIR_GE:
        if (b->slo > lo) lo = b->slo;
        break;
      default:
        break;
    }
    if (lo > hi) return 0;
    a->slo = lo;
    a->shi = hi;
    return 1;
  }
  uint64_t lo = a->ulo, hi = a->uhi;
  switch (op) {
    case LIR_EQ:
      if (b->ulo > lo) lo = b->ulo;
      if (b->uhi < hi) hi = b->uhi;
      break;
    case LIR_NE:
      if (b->ulo == b->uhi) {
        if (lo == hi && lo == b->ulo) return 0;
        if (lo == b->ulo) {
          lo++;
        } else if (hi == b->ulo) {
          hi--;
        }
      }
      break;
    case LIR_LT:
      if (b->uhi == 0u) return 0;
      if (b->uhi - 1u < hi) hi = b->uhi - 1u;
      break;
    case LIR_LE:
      if (b->uhi < hi) hi = b->uhi;
      break;
    case LIR_GT:
      if (b->ulo == UINT64_MAX) return 0;
      if (b->ulo + 1u > lo) lo = b->ulo + 1u;
      break;
    case LIR_GE:
      if (b->ulo > lo) lo = b->ulo;
      break;
    default:
      break;
  }
  if (lo > hi) return 0;
  a->ulo = lo;
  a->uhi = hi;
  return 1;
}

/* Refine the compared local(s) with the interval implied by the relation
 * holding (`cond_true`) or not holding. For local-vs-local guards both sides
 * are narrowed, so `i < n` bounds `i` strictly below the type maximum even
 * when `n` is unknown. Returns 0 when the edge is infeasible. */
static int rp_apply_branch_fact(const LangIrFunction *fn, RpVal *locals,
                                size_t n_locals, const RpBranchFact *fact,
                                int cond_true) {
  if (!fact->valid) {
    return 1;
  }
  const RpBranchRef *ref = &fact->ref;
  int rhs_is_local = ref->rhs_local != LANG_SSA_NONE;
  if ((size_t)ref->local >= n_locals || (size_t)ref->local >= fn->n_locals ||
      (rhs_is_local && ((size_t)ref->rhs_local >= n_locals ||
                        (size_t)ref->rhs_local >= fn->n_locals))) {
    return 1;
  }
  LangIrOp op = cond_true ? ref->cmp : rp_negate_cmp(ref->cmp);
  RpVal lhs = rp_operand_range(&locals[ref->local], ref->type, ref->is_uns);
  RpVal rhs;
  if (rhs_is_local) {
    rhs = rp_operand_range(&locals[ref->rhs_local], ref->type, ref->is_uns);
  } else {
    rhs = ref->is_uns ? rp_unsigned(ref->ku, ref->ku)
                      : rp_signed(ref->ks, ref->ks);
  }
  RpVal old_lhs = lhs;
  if (!rp_refine_range(op, &lhs, &rhs)) {
    return 0;
  }
  if (rhs_is_local) {
    if (!rp_refine_range(rp_swap_cmp(op), &rhs, &old_lhs)) {
      return 0;
    }
    locals[ref->rhs_local] = rhs;
  }
  locals[ref->local] = lhs;
  return 1;
}

static void rp_states_free(RpState *states, size_t n) {
  for (size_t i = 0; i < n; i++) {
    free(states[i].locals);
    free(states[i].stack);
  }
  free(states);
}

/* Cross-block / loop fixed-point abstract interpretation. Facts flow along
 * CFG edges and are joined (interval hull) at block entries; loops widen
 * growing endpoints first to literal thresholds and then to the type limits
 * so convergence stays finite and sound. */
static int rp_compute_cfg(const LangIrModule *mod,
                          const LangIrFunction *fn, size_t fi,
                          LangIrRangeProof *out) {
  LangIrIssueList issues;
  LangSsaCfg cfg;
  lang_ir_issues_init(&issues);
  if (lang_ssa_build_cfg(mod, fi, &cfg, &issues) != 0) {
    lang_ir_issues_free(&issues);
    return 1; /* caller falls back to linear scan */
  }
  if (lang_ssa_validate_cfg(mod, &cfg, &issues) != 0 ||
      cfg.n_blocks == 0u) {
    lang_ssa_cfg_free(&cfg);
    lang_ir_issues_free(&issues);
    return cfg.n_blocks == 0u && issues.count == 0u ? 0 : 1;
  }
  lang_ir_issues_free(&issues);
  size_t nb = cfg.n_blocks;
  size_t nl = fn->n_locals;
  RpState *states = (RpState *)calloc(nb, sizeof(RpState));
  if (states == NULL) {
    lang_ssa_cfg_free(&cfg);
    return -1;
  }
  size_t max_rounds = nb * 4u + RP_WIDEN_LIMIT_ROUND + 32u;
  if (max_rounds > 2048u) {
    max_rounds = 2048u;
  }
  RpThresholds thresholds;
  rp_collect_thresholds(fn, &thresholds);
  int changed = 1;
  int failed = 0;
  size_t rounds = 0;
  unsigned char *addr_taken = NULL;
  if (rp_mark_addr_taken(fn, &addr_taken) != 0) {
    failed = 1;
  }
  RpVal *tmp_locals = NULL;
  RpVal *ref_locals = NULL;
  RpVal *tmp_stack = NULL;
  size_t tmp_cap = 0;
  RpBranchFact *bfact = NULL;
  int32_t *taken_blk = NULL;
  if (nl > 0u) {
    tmp_locals = (RpVal *)calloc(nl, sizeof(RpVal));
    ref_locals = (RpVal *)calloc(nl, sizeof(RpVal));
    if (tmp_locals == NULL || ref_locals == NULL) {
      failed = 1;
    }
  }
  bfact = (RpBranchFact *)calloc(nb, sizeof(RpBranchFact));
  taken_blk = (int32_t *)malloc(nb * sizeof(int32_t));
  if (bfact == NULL || taken_blk == NULL) {
    failed = 1;
  }
  for (size_t b = 0; b < nb && !failed; b++) {
    const LangSsaCfgBlock *blk = &cfg.blocks[b];
    taken_blk[b] = -1;
    if (!blk->has_terminator ||
        (blk->terminator != LIR_JZ && blk->terminator != LIR_JNZ)) {
      continue;
    }
    bfact[b] = rp_branch_fact(mod, fn, blk->start, blk->end);
    if (!bfact[b].valid) {
      continue;
    }
    if (blk->n_succs == 2u) {
      taken_blk[b] = (int32_t)(blk->succs[0] == (uint32_t)(b + 1u)
                                   ? blk->succs[1]
                                   : blk->succs[0]);
    } else if (blk->n_succs == 1u && blk->succs[0] != (uint32_t)(b + 1u)) {
      taken_blk[b] = (int32_t)blk->succs[0];
    } else {
      /* Taken target coincides with the fallthrough block: the single edge
       * carries both outcomes, so no per-edge fact is valid. */
      bfact[b].valid = 0;
      continue;
    }
    out->branch_refined_blocks++;
  }
  if (!failed) {
    states[cfg.entry_block].seen = 1;
    if (nl > 0u) {
      states[cfg.entry_block].locals =
          (RpVal *)calloc(nl, sizeof(RpVal));
      if (states[cfg.entry_block].locals == NULL) {
        failed = 1;
      }
    }
  }
  while (!failed && changed && rounds < max_rounds) {
    changed = 0;
    rounds++;
    int widen = rounds > RP_WIDEN_LIMIT_ROUND
                    ? 2
                    : (rounds > RP_WIDEN_THRESHOLD_ROUND ? 1 : 0);
    for (size_t r = 0; r < cfg.n_rpo && !failed; r++) {
      uint32_t b = cfg.rpo[r];
      RpState *st = &states[b];
      if (!st->seen || st->bad) {
        continue;
      }
      const LangSsaCfgBlock *blk = &cfg.blocks[b];
      if (nl > 0u) {
        if (st->locals != NULL) {
          memcpy(tmp_locals, st->locals, nl * sizeof(RpVal));
        } else {
          memset(tmp_locals, 0, nl * sizeof(RpVal));
        }
      }
      size_t depth = st->depth;
      if (depth > tmp_cap) {
        RpVal *g = (RpVal *)realloc(tmp_stack, depth * sizeof(RpVal));
        if (g == NULL) {
          failed = 1;
          break;
        }
        tmp_stack = g;
        tmp_cap = depth;
      }
      if (depth > 0u && st->stack != NULL) {
        memcpy(tmp_stack, st->stack, depth * sizeof(RpVal));
      }
      for (size_t i = blk->start; i < blk->end && !failed; i++) {
        uint8_t fl = 0;
        uint64_t sl = 0;
        if (rp_sim_instr(mod, fn, tmp_locals, &tmp_stack, &depth,
                         &tmp_cap, addr_taken, &fn->instrs[i], 1, &fl,
                         &sl) != 0) {
          failed = 1;
        }
      }
      if (failed) {
        break;
      }
      for (size_t e = 0; e < blk->n_succs; e++) {
        uint32_t s = blk->succs[e];
        const RpVal *edge_locals = tmp_locals;
        if (bfact[b].valid && nl > 0u) {
          int cond_true = (int32_t)s == taken_blk[b]
                              ? blk->terminator == LIR_JNZ
                              : blk->terminator == LIR_JZ;
          memcpy(ref_locals, tmp_locals, nl * sizeof(RpVal));
          if (!rp_apply_branch_fact(fn, ref_locals, nl, &bfact[b],
                                    cond_true)) {
            /* The edge contradicts the current over-approximation. Input
             * states only grow, so it is revisited if it becomes feasible. */
            continue;
          }
          edge_locals = ref_locals;
        }
        int ch = 0;
        /* Widen only at join points (or self-loop headers). A block with a
         * single non-self predecessor receives an already-refined state on
         * every pass; widening it would push a growing induction variable
         * straight to the type limit and discard the branch-refined bound. */
        int target_widen = widen;
        if (target_widen != 0 && cfg.blocks[s].n_preds == 1u &&
            cfg.blocks[s].preds[0] != s) {
          target_widen = 0;
        }
        int rc = rp_state_merge(&states[s], fn, edge_locals, nl, tmp_stack,
                                depth, target_widen, &thresholds, &ch);
        if (rc < 0) {
          failed = 1;
          break;
        }
        if (rc > 0) {
          /* Stack-shape disagreement: dropping just this block would leave
           * its successors under-approximated, so discard every proof. */
          failed = 2;
          break;
        }
        if (ch) {
          changed = 1;
        }
      }
    }
  }
  if (!failed && changed) {
    /* Fixed point not reached within budget: fail closed, no proofs. */
    failed = 2;
  }
  if (!failed) {
    for (size_t r = 0; r < cfg.n_rpo && !failed; r++) {
      uint32_t b = cfg.rpo[r];
      RpState *st = &states[b];
      if (!st->seen || st->bad) {
        continue;
      }
      const LangSsaCfgBlock *blk = &cfg.blocks[b];
      if (nl > 0u) {
        if (st->locals != NULL) {
          memcpy(tmp_locals, st->locals, nl * sizeof(RpVal));
        } else {
          memset(tmp_locals, 0, nl * sizeof(RpVal));
        }
      }
      size_t depth = st->depth;
      if (depth > tmp_cap) {
        RpVal *g = (RpVal *)realloc(tmp_stack, depth * sizeof(RpVal));
        if (g == NULL) {
          failed = 1;
          break;
        }
        tmp_stack = g;
        tmp_cap = depth;
      }
      if (depth > 0u && st->stack != NULL) {
        memcpy(tmp_stack, st->stack, depth * sizeof(RpVal));
      }
      for (size_t i = blk->start; i < blk->end && !failed; i++) {
        uint8_t fl = 0;
        uint64_t sl = 0;
        if (rp_sim_instr(mod, fn, tmp_locals, &tmp_stack, &depth,
                         &tmp_cap, addr_taken, &fn->instrs[i], 1, &fl,
                         &sl) != 0) {
          failed = 1;
          break;
        }
        if (fl != 0u) {
          out->flags[i] |= fl;
        }
        if (sl != 0u) {
          out->str_len[i] = sl;
        }
      }
    }
  }
  free(addr_taken);
  free(tmp_locals);
  free(ref_locals);
  free(tmp_stack);
  free(bfact);
  free(taken_blk);
  rp_states_free(states, nb);
  lang_ssa_cfg_free(&cfg);
  if (failed == 1) {
    return -1;
  }
  if (failed == 2) {
    out->branch_refined_blocks = 0u;
    /* Unconverged loop analysis: clear all flags for a conservative result. */
    memset(out->flags, 0, fn->n_instrs);
    memset(out->str_len, 0, fn->n_instrs * sizeof(uint64_t));
  }
  return 0;
}

int lang_ir_range_proof_compute(const LangIrModule *mod,
                                const LangIrFunction *fn,
                                LangIrRangeProof *out) {
  if (out == NULL) {
    return 1;
  }
  memset(out, 0, sizeof(*out));
  if (mod == NULL || fn == NULL) {
    return 0;
  }
  size_t n = fn->n_instrs;
  out->n_instrs = n;
  if (n == 0u) {
    return 0;
  }
  out->flags = (uint8_t *)calloc(n, sizeof(uint8_t));
  out->str_len = (uint64_t *)calloc(n, sizeof(uint64_t));
  if (out->flags == NULL || out->str_len == NULL) {
    lang_ir_range_proof_free(out);
    return 1;
  }
  size_t fi = SIZE_MAX;
  for (size_t f = 0; f < mod->n_funcs; f++) {
    if (&mod->funcs[f] == fn) {
      fi = f;
      break;
    }
  }
  if (fi == SIZE_MAX) {
    return rp_compute_linear(mod, fn, out);
  }
  int rc = rp_compute_cfg(mod, fn, fi, out);
  if (rc < 0) {
    lang_ir_range_proof_free(out);
    return 1;
  }
  if (rc > 0) {
    memset(out->flags, 0, n);
    memset(out->str_len, 0, n * sizeof(uint64_t));
    return rp_compute_linear(mod, fn, out);
  }
  return 0;
}
