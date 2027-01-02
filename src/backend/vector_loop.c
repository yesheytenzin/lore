#include "vector_loop.h"

#include <stdlib.h>
#include <string.h>

typedef struct VecSItem {
  int kind;
  uint32_t local;
  int expr;
} VecSItem;

enum {
  VSI_ARRAY = 1,
  VSI_IV = 2,
  VSI_VALUE = 3,
  VSI_SET = 4
};

size_t vec_next_non_nop(const LangIrFunction *fn, size_t pos) {
  while (pos < fn->n_instrs && fn->instrs[pos].op == LIR_NOP) {
    pos++;
  }
  return pos;
}

int vec_local_is_array(const LangIrModule *mod,
                              const LangIrFunction *fn, uint32_t local) {
  if (local >= fn->n_locals) {
    return 0;
  }
  uint32_t t = fn->locals[local].type;
  return t < mod->n_types && mod->types[t].kind == LIR_T_ARRAY;
}

/* Parse one straight-line iteration body into a pure expression tree that
 * ends in `STORE_LOCAL A` of an `ARRAY_SET` result.  Returns 1 on match. */
static int vec_parse_block_ex(const LangIrModule *mod,
                              const LangIrFunction *fn, size_t start,
                              size_t end, uint32_t iv, VecExprNode *nodes,
                              size_t *n_nodes, int *out_root,
                              uint32_t *out_local, uint32_t *out_arr_type,
                              uint32_t *out_elem_type, int allow_compare) {
  int *local_expr = NULL;
  VecSItem stack[32];
  size_t sp = 0u;
  int set_seen = 0;
  uint32_t set_local = 0u;
  uint32_t set_arr_type = 0u;
  uint32_t set_elem_type = 0u;
  int set_expr = -1;
  int ok = 0;
  if (fn->n_locals > 0u) {
    local_expr = (int *)malloc(fn->n_locals * sizeof(int));
    if (local_expr == NULL) {
      return 0;
    }
    for (size_t k = 0u; k < fn->n_locals; k++) {
      local_expr[k] = -1;
    }
  }
  size_t nn = 0u;
  for (size_t pos = start; pos < end; pos++) {
    const LangIrInstr *in = &fn->instrs[pos];
    if (in->op == LIR_NOP) {
      continue;
    }
    if (sp > 32u) {
      goto done;
    }
    switch (in->op) {
      case LIR_LOAD_LOCAL: {
        if (in->a >= fn->n_locals) {
          goto done;
        }
        if (in->a == iv) {
          if (sp >= 32u) {
            goto done;
          }
          stack[sp].kind = VSI_IV;
          stack[sp].local = iv;
          stack[sp].expr = -1;
          sp++;
        } else if (vec_local_is_array(mod, fn, in->a)) {
          if (sp >= 32u) {
            goto done;
          }
          stack[sp].kind = VSI_ARRAY;
          stack[sp].local = in->a;
          stack[sp].expr = -1;
          sp++;
        } else if (local_expr[in->a] == -2) {
          if (sp >= 32u) {
            goto done;
          }
          stack[sp].kind = VSI_IV;
          stack[sp].local = iv;
          stack[sp].expr = -1;
          sp++;
        } else if (local_expr[in->a] >= 0) {
          if (sp >= 32u) {
            goto done;
          }
          stack[sp].kind = VSI_VALUE;
          stack[sp].local = 0u;
          stack[sp].expr = local_expr[in->a];
          sp++;
        } else {
          goto done;
        }
        break;
      }
      case LIR_PUSH_I32:
      case LIR_PUSH_U32:
      case LIR_PUSH_F64:
      case LIR_PUSH_I64:
      case LIR_PUSH_U64: {
        uint32_t want = in->op == LIR_PUSH_F64   ? LIR_T_F64
                        : in->op == LIR_PUSH_I32 ? LIR_T_I32
                        : in->op == LIR_PUSH_U32 ? LIR_T_U32
                        : in->op == LIR_PUSH_I64 ? LIR_T_I64
                                                 : LIR_T_U64;
        if (in->type != want || nn >= VEC_MAX_NODES || sp >= 32u) {
          goto done;
        }
        int idx = (int)nn++;
        memset(&nodes[idx], 0, sizeof(nodes[idx]));
        nodes[idx].is_const = 1;
        nodes[idx].type = want;
        nodes[idx].operand_type = want;
        nodes[idx].arr_local = LANG_IR_NO_INDEX;
        nodes[idx].left = -1;
        nodes[idx].right = -1;
        if (in->op == LIR_PUSH_F64) {
          memcpy(&nodes[idx].bits, &in->f64, sizeof(uint64_t));
        } else if (in->op == LIR_PUSH_I64) {
          nodes[idx].bits = (uint64_t)in->i64;
        } else if (in->op == LIR_PUSH_I32) {
          /* i32 literals are sign-extended in their 8-byte slot. */
          nodes[idx].bits = (uint64_t)(int64_t)(int32_t)in->i64;
        } else if (in->op == LIR_PUSH_U32) {
          nodes[idx].bits = (uint64_t)(uint32_t)in->u64;
        } else {
          nodes[idx].bits = in->u64;
        }
        stack[sp].kind = VSI_VALUE;
        stack[sp].local = 0u;
        stack[sp].expr = idx;
        sp++;
        break;
      }
      case LIR_ARRAY_GET: {
        if (sp < 2u || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY) {
          goto done;
        }
        VecSItem ix = stack[--sp];
        VecSItem ar = stack[--sp];
        if (ix.kind != VSI_IV || ar.kind != VSI_ARRAY ||
            fn->locals[ar.local].type != in->type) {
          goto done;
        }
        uint32_t elem = mod->types[in->type].elem;
        if (elem >= mod->n_types || elem == LIR_T_VOID ||
            elem >= LANG_IR_PRIM_COUNT || nn >= VEC_MAX_NODES) {
          goto done;
        }
        int idx = (int)nn++;
        memset(&nodes[idx], 0, sizeof(nodes[idx]));
        nodes[idx].is_const = 0;
        nodes[idx].type = elem;
        nodes[idx].operand_type = elem;
        nodes[idx].arr_local = ar.local;
        nodes[idx].left = -1;
        nodes[idx].right = -1;
        if (sp >= 32u) {
          goto done;
        }
        stack[sp].kind = VSI_VALUE;
        stack[sp].local = 0u;
        stack[sp].expr = idx;
        sp++;
        break;
      }
      case LIR_NEG:
      case LIR_BITNOT: {
        if (sp < 1u || nn >= VEC_MAX_NODES) {
          goto done;
        }
        VecSItem val = stack[--sp];
        if (val.kind != VSI_VALUE) {
          goto done;
        }
        uint32_t t = in->type;
        int is_int = t == LIR_T_I32 || t == LIR_T_U32 ||
                     t == LIR_T_I64 || t == LIR_T_U64;
        int allowed = (in->op == LIR_NEG && (t == LIR_T_F64 || is_int)) ||
                      (in->op == LIR_BITNOT && is_int);
        if (!allowed || nodes[val.expr].type != t) {
          goto done;
        }
        int idx = (int)nn++;
        memset(&nodes[idx], 0, sizeof(nodes[idx]));
        nodes[idx].is_const = 0;
        nodes[idx].type = t;
        nodes[idx].operand_type = t;
        nodes[idx].arr_local = LANG_IR_NO_INDEX;
        nodes[idx].op = in->op;
        nodes[idx].left = val.expr;
        nodes[idx].right = -1;
        if (sp >= 32u) {
          goto done;
        }
        stack[sp].kind = VSI_VALUE;
        stack[sp].local = 0u;
        stack[sp].expr = idx;
        sp++;
        break;
      }
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR: {
        if (sp < 2u || nn >= VEC_MAX_NODES) {
          goto done;
        }
        VecSItem rhs = stack[--sp];
        VecSItem lhs = stack[--sp];
        if (lhs.kind != VSI_VALUE || rhs.kind != VSI_VALUE) {
          goto done;
        }
        uint32_t t = in->type;
        int is_int = t == LIR_T_I32 || t == LIR_T_U32 || t == LIR_T_I64 ||
                     t == LIR_T_U64;
        int allowed = 0;
        uint64_t shift = 0u;
        if (t == LIR_T_F64) {
          allowed = 1;
        } else if (is_int) {
          switch (in->op) {
            case LIR_ADD:
            case LIR_SUB:
            case LIR_MUL:
            case LIR_BITAND:
            case LIR_BITOR:
            case LIR_BITXOR:
              allowed = 1;
              break;
            case LIR_SHL:
            case LIR_SHR: {
              /* Only constant shift counts strictly inside the type width:
               * the scalar lowering masks the count by 31/63, so narrower
               * counts have unambiguous semantics. */
              const VecExprNode *rc = &nodes[rhs.expr];
              uint64_t raw = rc->bits;
              uint64_t width = (t == LIR_T_I64 || t == LIR_T_U64) ? 64u : 32u;
              if (rc->is_const && rc->left < 0 && raw < width) {
                shift = raw;
                allowed = 1;
              }
              break;
            }
            default:
              break;
          }
        }
        if (!allowed || nodes[lhs.expr].type != t ||
            nodes[rhs.expr].type != t) {
          goto done;
        }
        int idx = (int)nn++;
        memset(&nodes[idx], 0, sizeof(nodes[idx]));
        nodes[idx].is_const = 0;
        nodes[idx].type = t;
        nodes[idx].operand_type = t;
        nodes[idx].arr_local = LANG_IR_NO_INDEX;
        nodes[idx].op = in->op;
        nodes[idx].bits = shift;
        nodes[idx].left = lhs.expr;
        nodes[idx].right = rhs.expr;
        if (sp >= 32u) {
          goto done;
        }
        stack[sp].kind = VSI_VALUE;
        stack[sp].local = 0u;
        stack[sp].expr = idx;
        sp++;
        break;
      }
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE: {
        if (!allow_compare || sp < 2u || nn >= VEC_MAX_NODES) {
          goto done;
        }
        VecSItem rhs = stack[--sp];
        VecSItem lhs = stack[--sp];
        if (lhs.kind != VSI_VALUE || rhs.kind != VSI_VALUE) {
          goto done;
        }
        uint32_t t = in->type;
        if (t != LIR_T_F64 && t != LIR_T_I32 && t != LIR_T_U32 &&
            t != LIR_T_I64 && t != LIR_T_U64) {
          goto done;
        }
        if (nodes[lhs.expr].type != t || nodes[rhs.expr].type != t) {
          goto done;
        }
        int idx = (int)nn++;
        memset(&nodes[idx], 0, sizeof(nodes[idx]));
        nodes[idx].is_const = 0;
        nodes[idx].type = LIR_T_BOOL;
        nodes[idx].operand_type = t;
        nodes[idx].arr_local = LANG_IR_NO_INDEX;
        nodes[idx].op = in->op;
        nodes[idx].left = lhs.expr;
        nodes[idx].right = rhs.expr;
        if (sp >= 32u) {
          goto done;
        }
        stack[sp].kind = VSI_VALUE;
        stack[sp].local = 0u;
        stack[sp].expr = idx;
        sp++;
        break;
      }
    case LIR_STORE_LOCAL: {
        if (in->a >= fn->n_locals || sp < 1u) {
          goto done;
        }
        VecSItem v = stack[--sp];
        if (in->a == iv) {
          goto done; /* iv is written only by the canonical latch */
        }
        if (vec_local_is_array(mod, fn, in->a)) {
          if (v.kind != VSI_SET || v.local != in->a || set_seen ||
              fn->locals[in->a].type != in->type) {
            goto done;
          }
          set_seen = 1;
          set_local = in->a;
          set_arr_type = in->type;
          set_elem_type = mod->types[in->type].elem;
          set_expr = v.expr;
        } else if (v.kind == VSI_IV) {
          local_expr[in->a] = -2;
        } else {
          if (v.kind != VSI_VALUE) {
            goto done;
          }
          local_expr[in->a] = v.expr;
        }
        break;
      }
      case LIR_POP: {
        if (sp < 1u || stack[sp - 1u].kind != VSI_VALUE) {
          goto done;
        }
        sp--;
        break;
      }
      case LIR_ARRAY_SET: {
        if (sp < 3u || in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY) {
          goto done;
        }
        VecSItem val = stack[--sp];
        VecSItem ix = stack[--sp];
        VecSItem ar = stack[--sp];
        if (val.kind != VSI_VALUE || ix.kind != VSI_IV ||
            ar.kind != VSI_ARRAY ||
            fn->locals[ar.local].type != in->type) {
          goto done;
        }
        uint32_t elem = mod->types[in->type].elem;
        if (elem >= mod->n_types || elem == LIR_T_VOID ||
            elem >= LANG_IR_PRIM_COUNT || nodes[val.expr].type != elem) {
          goto done;
        }
        if (sp >= 32u) {
          goto done;
        }
        stack[sp].kind = VSI_SET;
        stack[sp].local = ar.local;
        stack[sp].expr = val.expr;
        sp++;
        break;
      }
      default:
        goto done;
    }
  }
  if (sp != 0u || !set_seen || set_expr < 0) {
    goto done;
  }
  *n_nodes = nn;
  *out_root = set_expr;
  *out_local = set_local;
  *out_arr_type = set_arr_type;
  *out_elem_type = set_elem_type;
  ok = 1;
done:
  free(local_expr);
  return ok;
}

int vec_parse_block(const LangIrModule *mod, const LangIrFunction *fn,
                           size_t start, size_t end, uint32_t iv,
                           VecExprNode *nodes, size_t *n_nodes, int *out_root,
                           uint32_t *out_local, uint32_t *out_arr_type,
                           uint32_t *out_elem_type) {
  return vec_parse_block_ex(mod, fn, start, end, iv, nodes, n_nodes, out_root,
                            out_local, out_arr_type, out_elem_type, 0);
}

int vec_expr_equal(const VecExprNode *a, const VecExprNode *b,
                          int ia, int ib) {
  if (ia < 0 || ib < 0) {
    return ia == ib;
  }
  const VecExprNode *x = &a[ia];
  const VecExprNode *y = &b[ib];
  if (x->is_const != y->is_const || x->type != y->type ||
      x->operand_type != y->operand_type || x->op != y->op ||
      x->arr_local != y->arr_local ||
      x->bits != y->bits) {
    return 0;
  }
  if (x->left < 0 && y->left < 0) {
    return 1;
  }
  return vec_expr_equal(a, b, x->left, y->left) &&
         vec_expr_equal(a, b, x->right, y->right);
}

int vec_expr_regs(const VecExprNode *nodes, int idx) {
  if (idx < 0) {
    return 0;
  }
  const VecExprNode *n = &nodes[idx];
  if (n->left < 0) {
    return 1;
  }
  int rl = vec_expr_regs(nodes, n->left);
  if (n->right < 0) {
    /* f64 NEG loads a sign-mask register after its operand. */
    return rl < 2 ? 2 : rl;
  }
  int rr = vec_expr_regs(nodes, n->right);
  int need = rl > rr + 1 ? rl : rr + 1;
  return need;
}

int vec_expr_collect_sources(const VecExprNode *nodes, int idx,
                                    uint32_t *src, size_t *n_src) {
  if (idx < 0) {
    return 1;
  }
  const VecExprNode *n = &nodes[idx];
  if (n->left < 0) {
    if (n->is_const) {
      return 1;
    }
    for (size_t k = 0u; k < *n_src; k++) {
      if (src[k] == n->arr_local) {
        return 1;
      }
    }
    if (*n_src >= VEC_MAX_SOURCES) {
      return 0;
    }
    src[(*n_src)++] = n->arr_local;
    return 1;
  }
  if (n->right < 0) {
    return vec_expr_collect_sources(nodes, n->left, src, n_src);
  }
  return vec_expr_collect_sources(nodes, n->left, src, n_src) &&
         vec_expr_collect_sources(nodes, n->right, src, n_src);
}

/* Is `op` supported as a packed integer tree node for element type `t`?
 * Only exact/trappable-safe combinations are admitted. */
int vec_int_op_supported(uint32_t t, LangIrOp op) {
  switch (t) {
    case LIR_T_U64:
      /* Unsigned 64-bit multiply wraps modulo 2^64, matching pmuludq
       * cross-term emulation exactly (no overflow check/trap). */
      return op == LIR_ADD || op == LIR_SUB || op == LIR_MUL ||
             op == LIR_BITAND || op == LIR_BITOR || op == LIR_BITXOR ||
             op == LIR_SHL || op == LIR_SHR || op == LIR_NEG ||
             op == LIR_BITNOT;
    case LIR_T_I64:
      /* Multiply builds the full 128-bit product to detect overflow exactly.
       * Arithmetic right shift is emulated with psrlq + a pshufd/psrad sign
       * mask; left shift matches the scalar 64-bit shift exactly. */
      return op == LIR_ADD || op == LIR_SUB || op == LIR_MUL ||
             op == LIR_BITAND || op == LIR_BITOR || op == LIR_BITXOR ||
             op == LIR_SHL || op == LIR_SHR || op == LIR_NEG ||
             op == LIR_BITNOT;
    case LIR_T_U32:
      return op == LIR_ADD || op == LIR_SUB || op == LIR_MUL ||
             op == LIR_BITAND || op == LIR_BITOR || op == LIR_BITXOR ||
             op == LIR_SHL || op == LIR_SHR || op == LIR_NEG ||
             op == LIR_BITNOT;
    case LIR_T_I32:
      /* Signed i32 multiply uses a packed 64-bit product with high-bit
       * overflow detection; add/sub are checked exactly, bitwise ops,
       * constant shl and arithmetic right shift (psrad over canonical
       * sign-extended slots) are lane-exact. */
      return op == LIR_ADD || op == LIR_SUB || op == LIR_MUL ||
             op == LIR_BITAND || op == LIR_BITOR || op == LIR_BITXOR ||
             op == LIR_SHL || op == LIR_SHR || op == LIR_NEG ||
             op == LIR_BITNOT;
    default:
      return 0;
  }
}

/* Number of operand-save registers needed to evaluate an integer tree, or -1
 * if it contains an unsupported node.  Mirrors vec_emit_int_expr. */
int vec_int_tree_slots(const VecExprNode *nodes, int idx) {
  const VecExprNode *n = &nodes[idx];
  if (n->left < 0) {
    return 0;
  }
  if (!vec_int_op_supported(n->type, n->op)) {
    return -1;
  }
  int l = vec_int_tree_slots(nodes, n->left);
  if (l < 0) {
    return -1;
  }
  if (n->right < 0) {
    return l; /* unary NEG/BITNOT */
  }
  if (n->op == LIR_SHL || n->op == LIR_SHR) {
    return nodes[n->right].is_const ? l : -1;
  }
  int r = vec_int_tree_slots(nodes, n->right);
  if (r < 0) {
    return -1;
  }
  if (nodes[n->left].left >= 0 && nodes[n->right].left >= 0) {
    r++; /* the left result is held while the right operand is evaluated */
  }
  return l > r ? l : r;
}

/* Reject blocks whose expression cannot be lowered faithfully as a tree:
 *  - temporaries may share nodes, so the expanded tree is capped to keep the
 *    emitted code (and every recursive walk) linear in VEC_MAX_NODES;
 *  - a signed add/sub/mul that does not feed the stored value would never be
 *    emitted, losing its R0002 trap.
 * Children always precede their parent in `nodes`. */
int vec_tree_admissible(const VecExprNode *nodes, size_t n_nodes,
                               int root) {
  size_t size[VEC_MAX_NODES];
  unsigned char live[VEC_MAX_NODES];
  if (root < 0 || (size_t)root >= n_nodes || n_nodes > VEC_MAX_NODES) {
    return 0;
  }
  memset(live, 0, sizeof(live));
  for (size_t i = 0u; i < n_nodes; i++) {
    size[i] = 1u;
    if (nodes[i].left >= 0) {
      size_t add = size[nodes[i].left];
      if (nodes[i].right >= 0) {
        add += size[nodes[i].right];
      }
      size[i] = add + 1u;
      if (size[i] > VEC_MAX_NODES) {
        size[i] = VEC_MAX_NODES + 1u;
      }
    }
  }
  if (size[root] > VEC_MAX_NODES) {
    return 0;
  }
  live[root] = 1u;
  for (size_t i = n_nodes; i-- > 0u;) {
    const VecExprNode *n = &nodes[i];
    if (n->left < 0) {
      continue;
    }
    if (live[i]) {
      live[n->left] = 1u;
      if (n->right >= 0) {
        live[n->right] = 1u;
      }
    } else if ((n->type == LIR_T_I32 || n->type == LIR_T_I64) &&
               (n->op == LIR_ADD || n->op == LIR_SUB ||
                n->op == LIR_MUL || n->op == LIR_NEG)) {
      return 0;
    }
  }
  return 1;
}

int vec_match_inc(const LangIrFunction *fn, size_t pos, uint32_t iv) {
  if (pos + 6u > fn->n_instrs) {
    return 0;
  }
  const LangIrInstr *p = &fn->instrs[pos];
  return p[0].op == LIR_LOAD_LOCAL && p[0].a == iv &&
         p[0].type == LIR_T_I32 && p[1].op == LIR_PUSH_I32 &&
         p[1].type == LIR_T_I32 && (int32_t)p[1].i64 == 1 &&
         p[2].op == LIR_ADD && p[2].type == LIR_T_I32 &&
         p[3].op == LIR_DUP && p[4].op == LIR_STORE_LOCAL &&
         p[4].a == iv && p[4].type == LIR_T_I32 && p[5].op == LIR_POP;
}

/* Match a vectorizable map loop whose header label starts at `header_pos`. */
static int vec_match_map_loop_ex(const LangIrModule *mod,
                                 const LangIrFunction *fn, size_t header_pos,
                                 VecLoopMatch *m, int allow_compare) {
  memset(m, 0, sizeof(*m));
  if (header_pos >= fn->n_instrs ||
      fn->instrs[header_pos].op != LIR_LABEL ||
      fn->instrs[header_pos].a >= fn->n_labels) {
    return 0;
  }
  uint32_t loop_label = fn->instrs[header_pos].a;
  size_t p = vec_next_non_nop(fn, header_pos + 1u);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_LOAD_LOCAL ||
      fn->instrs[p].type != LIR_T_I32) {
    return 0;
  }
  uint32_t iv = fn->instrs[p].a;
  if (iv >= fn->n_locals || fn->locals[iv].type != LIR_T_I32) {
    return 0;
  }
  p = vec_next_non_nop(fn, p + 1u);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_PUSH_I32 ||
      fn->instrs[p].type != LIR_T_I32) {
    return 0;
  }
  int64_t count = (int64_t)(int32_t)fn->instrs[p].i64;
  if (count < 2 || count > INT32_MAX) {
    return 0;
  }
  p = vec_next_non_nop(fn, p + 1u);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_LT ||
      fn->instrs[p].type != LIR_T_I32) {
    return 0;
  }
  p = vec_next_non_nop(fn, p + 1u);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_JZ ||
      fn->instrs[p].a >= fn->n_labels) {
    return 0;
  }
  uint32_t exit_label = fn->instrs[p].a;
  size_t body_start = vec_next_non_nop(fn, p + 1u);
  if (body_start >= fn->n_instrs) {
    return 0;
  }
  /* Locate the unique backedge and reject any label/branch inside the body. */
  size_t jmp_pos = SIZE_MAX;
  for (size_t i = body_start; i < fn->n_instrs; i++) {
    LangIrOp op = fn->instrs[i].op;
    if (op == LIR_LABEL || op == LIR_RET) {
      return 0;
    }
    if (op == LIR_JZ || op == LIR_JNZ) {
      return 0;
    }
    if (op == LIR_JMP) {
      if (fn->instrs[i].a != loop_label) {
        return 0;
      }
      jmp_pos = i;
      break;
    }
  }
  if (jmp_pos == SIZE_MAX || jmp_pos + 1u >= fn->n_instrs ||
      fn->instrs[jmp_pos + 1u].op != LIR_LABEL ||
      fn->instrs[jmp_pos + 1u].a != exit_label) {
    return 0;
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    LangIrOp op = fn->instrs[i].op;
    if ((op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ) &&
        fn->instrs[i].a == loop_label && i != jmp_pos) {
      return 0;
    }
  }
  /* Find K = 1 or 2 canonical latch increments ending at the backedge. */
  size_t inc_start[2];
  size_t inc_end[2];
  size_t n_inc = 0u;
  size_t q = body_start;
  while (q + 6u <= jmp_pos) {
    if (vec_match_inc(fn, q, iv)) {
      if (n_inc >= 2u) {
        return 0;
      }
      inc_start[n_inc] = q;
      inc_end[n_inc] = q + 6u;
      n_inc++;
      q += 6u;
    } else {
      q++;
    }
  }
  if (n_inc == 0u) {
    return 0;
  }
  size_t tail_pos = inc_end[n_inc - 1u];
  while (tail_pos < jmp_pos && fn->instrs[tail_pos].op == LIR_NOP) {
    tail_pos++;
  }
  if (tail_pos != jmp_pos) {
    return 0;
  }
  /* Prove loop entry from a literal zero initializer immediately before the
   * header; this also makes the first iteration index statically known. */
  size_t pp = header_pos;
  while (pp > 0u && fn->instrs[pp - 1u].op == LIR_NOP) {
    pp--;
  }
  if (pp == 0u || fn->instrs[pp - 1u].op != LIR_STORE_LOCAL ||
      fn->instrs[pp - 1u].a != iv ||
      fn->instrs[pp - 1u].type != LIR_T_I32) {
    return 0;
  }
  pp--;
  while (pp > 0u && fn->instrs[pp - 1u].op == LIR_NOP) {
    pp--;
  }
  if (pp == 0u || fn->instrs[pp - 1u].op != LIR_PUSH_I32 ||
      fn->instrs[pp - 1u].type != LIR_T_I32 ||
      (int32_t)fn->instrs[pp - 1u].i64 != 0) {
    return 0;
  }
  /* Parse body blocks. */
  uint32_t block_out[2];
  uint32_t block_arrty[2];
  uint32_t block_elem[2];
  int block_root[2];
  VecExprNode block1_nodes[VEC_MAX_NODES];
  size_t block1_n = 0u;
  size_t b0_start = body_start;
  size_t b0_end = inc_start[0];
  if (!vec_parse_block_ex(mod, fn, b0_start, b0_end, iv, m->nodes,
                          &m->n_nodes, &block_root[0], &block_out[0],
                          &block_arrty[0], &block_elem[0], allow_compare) ||
      !vec_tree_admissible(m->nodes, m->n_nodes, block_root[0])) {
    return 0;
  }
  if (n_inc == 2u) {
    size_t b1_start = vec_next_non_nop(fn, inc_end[0]);
    if (b1_start >= inc_start[1]) {
      return 0;
    }
    if (!vec_parse_block_ex(mod, fn, b1_start, inc_start[1], iv,
                            block1_nodes, &block1_n, &block_root[1],
                            &block_out[1], &block_arrty[1], &block_elem[1],
                            allow_compare) ||
        !vec_tree_admissible(block1_nodes, block1_n, block_root[1])) {
      return 0;
    }
    if (block_out[1] != block_out[0] || block_arrty[1] != block_arrty[0] ||
        block_elem[1] != block_elem[0] ||
        !vec_expr_equal(m->nodes, block1_nodes, block_root[0],
                        block_root[1])) {
      return 0;
    }
    if ((count % 2) != 0) {
      return 0; /* 2x-unrolled header must cover complete pairs */
    }
  }
  uint32_t out_local = block_out[0];
  uint32_t arr_type = block_arrty[0];
  uint32_t elem_type = block_elem[0];
  if (out_local >= fn->n_locals || fn->locals[out_local].type != arr_type ||
      arr_type >= mod->n_types || mod->types[arr_type].kind != LIR_T_ARRAY ||
      mod->types[arr_type].len != count ||
      mod->types[arr_type].elem != elem_type) {
    return 0;
  }
  /* The packed loops assume 8-byte element slots. Sources need the same check
   * below because their array types may have been pinned differently. */
  if (lang_ir_native_elem(mod, arr_type).width != 8u) {
    return 0;
  }
  int root = block_root[0];
  const VecExprNode *rn = &m->nodes[root];
  if (rn->type != elem_type) {
    return 0;
  }
  int is_copy = rn->left < 0 && !rn->is_const ? 1 : 0;
  int is_const_store = rn->left < 0 && rn->is_const ? 1 : 0;
  if (!is_copy && !is_const_store) {
    if (rn->type == LIR_T_BOOL) {
      if (!allow_compare || rn->right < 0 || count < 4 ||
          (rn->op != LIR_EQ && rn->op != LIR_NE && rn->op != LIR_LT &&
           rn->op != LIR_LE && rn->op != LIR_GT && rn->op != LIR_GE)) {
        return 0;
      }
      if (rn->operand_type == LIR_T_F64) {
        int lr = vec_expr_regs(m->nodes, rn->left);
        int rr = vec_expr_regs(m->nodes, rn->right);
        int need = lr > rr + 1 ? lr : rr + 1;
        if (need > VEC_MAX_XMM) {
          return 0;
        }
      } else {
        int ls = vec_int_tree_slots(m->nodes, rn->left);
        int rs = vec_int_tree_slots(m->nodes, rn->right);
        int need = ls > rs + 1 ? ls : rs + 1;
        if (ls < 0 || rs < 0 || need > VEC_SAVE_SLOTS) {
          return 0;
        }
      }
    } else if (rn->type == LIR_T_F64) {
      if (vec_expr_regs(m->nodes, root) > VEC_MAX_XMM) {
        return 0;
      }
    } else if (rn->type == LIR_T_I64 || rn->type == LIR_T_U64 ||
               rn->type == LIR_T_I32 || rn->type == LIR_T_U32) {
      int slots = vec_int_tree_slots(m->nodes, root);
      if (slots < 0 || slots > VEC_SAVE_SLOTS) {
        return 0;
      }
    } else {
      return 0;
    }
  }
  m->src_locals[0] = 0u;
  m->n_src = 0u;
  if (!vec_expr_collect_sources(m->nodes, root, m->src_locals, &m->n_src)) {
    return 0;
  }
  uint32_t src_elem = elem_type;
  if (root >= 0 && rn->type == LIR_T_BOOL) {
    src_elem = rn->operand_type;
  }
  for (size_t k = 0u; k < m->n_src; k++) {
    uint32_t src = m->src_locals[k];
    if (src >= fn->n_locals || !vec_local_is_array(mod, fn, src)) {
      return 0;
    }
    uint32_t st = fn->locals[src].type;
    if (st >= mod->n_types || mod->types[st].kind != LIR_T_ARRAY ||
        mod->types[st].len != count || mod->types[st].elem != src_elem ||
        lang_ir_native_elem(mod, st).width != 8u) {
      return 0;
    }
  }
  /* Scalar temporaries written in the loop must not be observed afterwards. */
  for (uint32_t k = 0u; k < fn->n_locals; k++) {
    if (k == iv || k == out_local || vec_local_is_array(mod, fn, k)) {
      continue;
    }
    int written = 0;
    for (size_t i = header_pos; i <= jmp_pos; i++) {
      if (fn->instrs[i].op == LIR_STORE_LOCAL && fn->instrs[i].a == k) {
        written = 1;
        break;
      }
    }
    if (!written) {
      continue;
    }
    for (size_t i = 0; i < fn->n_instrs; i++) {
      if (i >= header_pos && i <= jmp_pos) {
        continue;
      }
      if (fn->instrs[i].op == LIR_LOAD_LOCAL && fn->instrs[i].a == k) {
        return 0;
      }
    }
  }
  m->header_pos = header_pos;
  m->jmp_pos = jmp_pos;
  m->block_count = n_inc;
  m->iv = iv;
  m->loop_label = loop_label;
  m->exit_label = exit_label;
  m->count = count;
  m->out_local = out_local;
  m->arr_type = arr_type;
  m->elem_type = elem_type;
  m->scalar_op = is_copy ? LIR_NOP : rn->op;
  m->is_copy = is_copy;
  m->is_const_store = is_const_store;
  m->root = root;
  m->pairs = count / 2;
  m->tail = count % 2;
  return 1;
}

typedef struct VecRedOperand {
  int is_array;
  uint32_t local;
  uint32_t type;
  size_t next;
} VecRedOperand;

/* Parse one operand of a reduction condition: either `a[i]` (array read at
 * the exact induction variable) or a plain scalar local load. */
static int vec_red_parse_operand(const LangIrModule *mod,
                                 const LangIrFunction *fn, size_t pos,
                                 uint32_t iv, VecRedOperand *out) {
  size_t p = vec_next_non_nop(fn, pos);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_LOAD_LOCAL ||
      fn->instrs[p].a >= fn->n_locals) {
    return 0;
  }
  uint32_t local = fn->instrs[p].a;
  if (local == iv) {
    return 0;
  }
  if (!vec_local_is_array(mod, fn, local)) {
    uint32_t t = fn->locals[local].type;
    if (t != LIR_T_I32 && t != LIR_T_U32 && t != LIR_T_I64 &&
        t != LIR_T_U64) {
      return 0;
    }
    out->is_array = 0;
    out->local = local;
    out->type = t;
    out->next = p + 1u;
    return 1;
  }
  uint32_t at = fn->locals[local].type;
  if (at >= mod->n_types || mod->types[at].kind != LIR_T_ARRAY) {
    return 0;
  }
  size_t q = vec_next_non_nop(fn, p + 1u);
  if (q >= fn->n_instrs || fn->instrs[q].op != LIR_LOAD_LOCAL ||
      fn->instrs[q].a != iv || fn->instrs[q].type != LIR_T_I32) {
    return 0;
  }
  size_t r = vec_next_non_nop(fn, q + 1u);
  if (r >= fn->n_instrs || fn->instrs[r].op != LIR_ARRAY_GET ||
      fn->instrs[r].type != at) {
    return 0;
  }
  uint32_t elem = mod->types[at].elem;
  if (elem != LIR_T_I32 && elem != LIR_T_U32 && elem != LIR_T_I64 &&
      elem != LIR_T_U64) {
    return 0;
  }
  out->is_array = 1;
  out->local = local;
  out->type = elem;
  out->next = r + 1u;
  return 1;
}

/* Match a canonical integer min/max reduction loop:
 *
 *   i = 0; while i < N {
 *     if a[i] < m { m = a[i]; }   (or equivalent comparison orientation)
 *     i = i + 1;
 *   }
 *
 * Min/max are associative, commutative and idempotent over integers with no
 * arithmetic traps, so packed lane accumulation preserves every observable
 * result (including the initial accumulator value, duplicates and odd tails).
 * Floating-point reductions and NaN-sensitive compare/select forms stay
 * scalar because their operand/NaN order is observable. */
int vec_match_reduction(const LangIrModule *mod, const LangIrFunction *fn,
                        size_t header_pos, VecLoopMatch *m) {
  memset(m, 0, sizeof(*m));
  if (header_pos >= fn->n_instrs ||
      fn->instrs[header_pos].op != LIR_LABEL ||
      fn->instrs[header_pos].a >= fn->n_labels) {
    return 0;
  }
  uint32_t loop_label = fn->instrs[header_pos].a;
  size_t p = vec_next_non_nop(fn, header_pos + 1u);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_LOAD_LOCAL ||
      fn->instrs[p].type != LIR_T_I32) {
    return 0;
  }
  uint32_t iv = fn->instrs[p].a;
  if (iv >= fn->n_locals || fn->locals[iv].type != LIR_T_I32) {
    return 0;
  }
  p = vec_next_non_nop(fn, p + 1u);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_PUSH_I32 ||
      fn->instrs[p].type != LIR_T_I32) {
    return 0;
  }
  int64_t count = (int64_t)(int32_t)fn->instrs[p].i64;
  if (count < 2 || count > INT32_MAX) {
    return 0;
  }
  p = vec_next_non_nop(fn, p + 1u);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_LT ||
      fn->instrs[p].type != LIR_T_I32) {
    return 0;
  }
  p = vec_next_non_nop(fn, p + 1u);
  if (p >= fn->n_instrs || fn->instrs[p].op != LIR_JZ ||
      fn->instrs[p].a >= fn->n_labels) {
    return 0;
  }
  uint32_t exit_label = fn->instrs[p].a;
  size_t body_start = vec_next_non_nop(fn, p + 1u);
  if (body_start >= fn->n_instrs) {
    return 0;
  }
  VecRedOperand op1;
  VecRedOperand op2;
  if (!vec_red_parse_operand(mod, fn, body_start, iv, &op1) ||
      !vec_red_parse_operand(mod, fn, op1.next, iv, &op2)) {
    return 0;
  }
  size_t cmp_pos = vec_next_non_nop(fn, op2.next);
  if (cmp_pos >= fn->n_instrs) {
    return 0;
  }
  const LangIrInstr *cmp = &fn->instrs[cmp_pos];
  if (cmp->op != LIR_LT && cmp->op != LIR_LE && cmp->op != LIR_GT &&
      cmp->op != LIR_GE) {
    return 0;
  }
  uint32_t elem_type = cmp->type;
  if (elem_type != LIR_T_I32 && elem_type != LIR_T_U32 &&
      elem_type != LIR_T_I64 && elem_type != LIR_T_U64) {
    return 0;
  }
  if (op1.type != elem_type || op2.type != elem_type) {
    return 0;
  }
  size_t jz_pos = vec_next_non_nop(fn, cmp_pos + 1u);
  if (jz_pos >= fn->n_instrs || fn->instrs[jz_pos].op != LIR_JZ ||
      fn->instrs[jz_pos].a >= fn->n_labels) {
    return 0;
  }
  uint32_t skip_label = fn->instrs[jz_pos].a;
  if (skip_label == loop_label || skip_label == exit_label) {
    return 0;
  }
  VecRedOperand val;
  if (!vec_red_parse_operand(mod, fn, jz_pos + 1u, iv, &val) ||
      !val.is_array) {
    return 0;
  }
  size_t q = vec_next_non_nop(fn, val.next);
  if (q >= fn->n_instrs || fn->instrs[q].op != LIR_DUP) {
    return 0;
  }
  q = vec_next_non_nop(fn, q + 1u);
  if (q >= fn->n_instrs || fn->instrs[q].op != LIR_STORE_LOCAL ||
      fn->instrs[q].a >= fn->n_locals || fn->instrs[q].type != elem_type) {
    return 0;
  }
  uint32_t acc = fn->instrs[q].a;
  if (acc == iv || vec_local_is_array(mod, fn, acc) ||
      fn->locals[acc].type != elem_type) {
    return 0;
  }
  q = vec_next_non_nop(fn, q + 1u);
  if (q >= fn->n_instrs || fn->instrs[q].op != LIR_POP) {
    return 0;
  }
  q = vec_next_non_nop(fn, q + 1u);
  int has_if_jmp = 0;
  uint32_t merge_label = 0u;
  size_t if_jmp_pos = SIZE_MAX;
  if (q < fn->n_instrs && fn->instrs[q].op == LIR_JMP) {
    merge_label = fn->instrs[q].a;
    if (merge_label >= fn->n_labels || merge_label == loop_label ||
        merge_label == exit_label || merge_label == skip_label) {
      return 0;
    }
    has_if_jmp = 1;
    if_jmp_pos = q;
    q = vec_next_non_nop(fn, q + 1u);
  }
  if (q >= fn->n_instrs || fn->instrs[q].op != LIR_LABEL ||
      fn->instrs[q].a != skip_label) {
    return 0;
  }
  size_t skip_label_pos = q;
  q = vec_next_non_nop(fn, q + 1u);
  size_t merge_label_pos = SIZE_MAX;
  if (has_if_jmp) {
    if (q >= fn->n_instrs || fn->instrs[q].op != LIR_LABEL ||
        fn->instrs[q].a != merge_label) {
      return 0;
    }
    merge_label_pos = q;
    q = vec_next_non_nop(fn, q + 1u);
  }
  size_t inc_pos = q;
  if (!vec_match_inc(fn, q, iv)) {
    return 0;
  }
  q += 6u;
  q = vec_next_non_nop(fn, q);
  if (q >= fn->n_instrs || fn->instrs[q].op != LIR_JMP ||
      fn->instrs[q].a != loop_label) {
    return 0;
  }
  size_t jmp_pos = q;
  if (jmp_pos + 1u >= fn->n_instrs ||
      fn->instrs[jmp_pos + 1u].op != LIR_LABEL ||
      fn->instrs[jmp_pos + 1u].a != exit_label) {
    return 0;
  }
  int op1_array = op1.is_array;
  uint32_t array_local = 0u;
  uint32_t cond_acc = 0u;
  if (op1_array && !op2.is_array) {
    array_local = op1.local;
    cond_acc = op2.local;
  } else if (!op1_array && op2.is_array) {
    array_local = op2.local;
    cond_acc = op1.local;
  } else {
    return 0;
  }
  if (cond_acc != acc || val.local != array_local) {
    return 0;
  }
  int is_max = 0;
  if (op1_array) {
    if (cmp->op == LIR_LT || cmp->op == LIR_LE) {
      is_max = 0;
    } else {
      is_max = 1;
    }
  } else {
    if (cmp->op == LIR_GT || cmp->op == LIR_GE) {
      is_max = 0;
    } else {
      is_max = 1;
    }
  }
  /* Verify exact straight-line body shape and label/branch isolation. */
  for (size_t i = body_start; i <= jmp_pos; i++) {
    LangIrOp op = fn->instrs[i].op;
    if (op == LIR_LABEL) {
      int skip_ok = i == skip_label_pos && fn->instrs[i].a == skip_label;
      int merge_ok = has_if_jmp && i == merge_label_pos &&
                     fn->instrs[i].a == merge_label;
      if (!skip_ok && !merge_ok) {
        return 0;
      }
    } else if (op == LIR_JZ || op == LIR_JNZ) {
      if (i != jz_pos || op != LIR_JZ || fn->instrs[i].a != skip_label) {
        return 0;
      }
    } else if (op == LIR_JMP) {
      int tail_ok = i == jmp_pos && fn->instrs[i].a == loop_label;
      int if_ok = has_if_jmp && i == if_jmp_pos &&
                  fn->instrs[i].a == merge_label;
      if (!tail_ok && !if_ok) {
        return 0;
      }
    } else if (op == LIR_RET) {
      return 0;
    }
  }
  for (size_t i = 0u; i < fn->n_instrs; i++) {
    LangIrOp op = fn->instrs[i].op;
    if (op != LIR_JMP && op != LIR_JZ && op != LIR_JNZ) {
      continue;
    }
    if (fn->instrs[i].a == loop_label && i != jmp_pos) {
      return 0;
    }
    if (fn->instrs[i].a == skip_label && i != jz_pos) {
      return 0;
    }
    if (has_if_jmp && fn->instrs[i].a == merge_label &&
        i != if_jmp_pos) {
      return 0;
    }
  }
  /* Literal-zero entry immediately before the header. */
  size_t pp = header_pos;
  while (pp > 0u && fn->instrs[pp - 1u].op == LIR_NOP) {
    pp--;
  }
  if (pp == 0u || fn->instrs[pp - 1u].op != LIR_STORE_LOCAL ||
      fn->instrs[pp - 1u].a != iv ||
      fn->instrs[pp - 1u].type != LIR_T_I32) {
    return 0;
  }
  pp--;
  while (pp > 0u && fn->instrs[pp - 1u].op == LIR_NOP) {
    pp--;
  }
  if (pp == 0u || fn->instrs[pp - 1u].op != LIR_PUSH_I32 ||
      fn->instrs[pp - 1u].type != LIR_T_I32 ||
      (int32_t)fn->instrs[pp - 1u].i64 != 0) {
    return 0;
  }
  if (array_local >= fn->n_locals ||
      !vec_local_is_array(mod, fn, array_local)) {
    return 0;
  }
  uint32_t arr_type = fn->locals[array_local].type;
  if (arr_type >= mod->n_types ||
      mod->types[arr_type].kind != LIR_T_ARRAY ||
      mod->types[arr_type].len != count ||
      mod->types[arr_type].elem != elem_type ||
      lang_ir_native_elem(mod, arr_type).width != 8u) {
    return 0;
  }
  m->header_pos = header_pos;
  m->jmp_pos = jmp_pos;
  m->block_count = 1u;
  m->iv = iv;
  m->loop_label = loop_label;
  m->exit_label = exit_label;
  m->count = count;
  m->out_local = acc;
  m->arr_type = arr_type;
  m->elem_type = elem_type;
  m->scalar_op = LIR_NOP;
  m->root = -1;
  m->pairs = count / 2;
  m->tail = count % 2;
  m->is_reduction = 1;
  m->reduction_is_max = is_max;
  m->reduction_unsigned = elem_type == LIR_T_U32 || elem_type == LIR_T_U64;
  m->accumulator = acc;
  m->array_local = array_local;
  m->src_locals[0] = array_local;
  m->n_src = 1u;
  (void)inc_pos;
  return 1;
}

int vec_match_loop_full(const LangIrModule *mod, const LangIrFunction *fn,
                        size_t header_pos, VecLoopMatch *m, int allow_compare,
                        int allow_reduction, size_t min_reduction_count) {
  if (vec_match_map_loop_ex(mod, fn, header_pos, m, allow_compare)) {
    return 1;
  }
  if (!allow_reduction) {
    return 0;
  }
  VecLoopMatch rm;
  if (!vec_match_reduction(mod, fn, header_pos, &rm)) {
    return 0;
  }
  if (rm.count < (int64_t)min_reduction_count) {
    return 0;
  }
  *m = rm;
  return 1;
}

int vec_match_loop_ex(const LangIrModule *mod, const LangIrFunction *fn,
                      size_t header_pos, VecLoopMatch *m, int allow_compare) {
  return vec_match_loop_full(mod, fn, header_pos, m, allow_compare, 0, 0u);
}

int vec_match_loop(const LangIrModule *mod, const LangIrFunction *fn,
                   size_t header_pos, VecLoopMatch *m) {
  return vec_match_loop_full(mod, fn, header_pos, m, 0, 0, 0u);
}

int vec_function_has_loop_full(const LangIrModule *mod,
                               const LangIrFunction *fn, int allow_compare,
                               int allow_reduction,
                               size_t min_reduction_count) {
  VecLoopMatch m;
  for (size_t h = 0u; h < fn->n_instrs; h++) {
    if (fn->instrs[h].op != LIR_LABEL) {
      continue;
    }
    if (vec_match_loop_full(mod, fn, h, &m, allow_compare, allow_reduction,
                            min_reduction_count)) {
      return 1;
    }
  }
  return 0;
}

int vec_function_has_loop_ex(const LangIrModule *mod,
                             const LangIrFunction *fn, int allow_compare) {
  return vec_function_has_loop_full(mod, fn, allow_compare, 0, 0u);
}

int vec_function_has_loop(const LangIrModule *mod,
                          const LangIrFunction *fn) {
  return vec_function_has_loop_full(mod, fn, 0, 0, 0u);
}

int vec_src_reg_index(const VecLoopMatch *m, uint32_t local) {
  for (size_t k = 0u; k < m->n_src; k++) {
    if (m->src_locals[k] == local) {
      return (int)k;
    }
  }
  return -1;
}
