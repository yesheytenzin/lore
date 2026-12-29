#include "optimize.h"

#include "verify.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Constant value model                                                   */
/* ---------------------------------------------------------------------- */

typedef struct CVal {
  int known;
  int owns_prod;
  size_t prod;
  int alias_known;      /* value is the current contents of alias_local */
  size_t alias_local;
  uint32_t type;
  int64_t i64;
  uint64_t u64;
  double f64;
  uint32_t str;
} CVal;

static CVal cval_unknown(uint32_t type) {
  CVal v;
  memset(&v, 0, sizeof(v));
  v.type = type;
  return v;
}

static int cval_same_value(const CVal *a, const CVal *b) {
  if (a->type != b->type || a->known != b->known) {
    return 0;
  }
  if (a->known) {
    switch (a->type) {
      case LIR_T_I32:
      case LIR_T_I64:
        return a->i64 == b->i64;
      case LIR_T_U32:
      case LIR_T_U64:
      case LIR_T_BOOL:
        return a->u64 == b->u64;
      case LIR_T_F64:
        return memcmp(&a->f64, &b->f64, sizeof(double)) == 0;
      case LIR_T_STR:
        return a->str == b->str;
      default:
        return 0;
    }
  }
  return a->alias_known && b->alias_known &&
         a->alias_local == b->alias_local;
}

static CVal cval_from_push(const LangIrInstr *in) {
  CVal v;
  memset(&v, 0, sizeof(v));
  v.known = 1;
  v.type = in->type;
  switch (in->op) {
    case LIR_PUSH_I32:
    case LIR_PUSH_I64:
      v.i64 = in->i64;
      break;
    case LIR_PUSH_U32:
    case LIR_PUSH_U64:
    case LIR_PUSH_BOOL:
      v.u64 = in->u64;
      break;
    case LIR_PUSH_F64:
      v.f64 = in->f64;
      break;
    case LIR_PUSH_STR:
      v.str = in->a;
      break;
    default:
      break;
  }
  return v;
}

static int is_literal_push(LangIrOp op) {
  return op == LIR_PUSH_I32 || op == LIR_PUSH_I64 ||
         op == LIR_PUSH_U32 || op == LIR_PUSH_U64 ||
         op == LIR_PUSH_BOOL || op == LIR_PUSH_F64 ||
         op == LIR_PUSH_STR;
}

static void set_const_instr(LangIrInstr *dst, const CVal *v,
                            const LangIrInstr *orig) {
  uint32_t line = orig->line;
  uint32_t col = orig->col;
  memset(dst, 0, sizeof(*dst));
  dst->type = v->type;
  dst->a = LANG_IR_NO_INDEX;
  dst->line = line;
  dst->col = col;
  switch (v->type) {
    case LIR_T_I32:
      dst->op = LIR_PUSH_I32;
      dst->i64 = v->i64;
      break;
    case LIR_T_I64:
      dst->op = LIR_PUSH_I64;
      dst->i64 = v->i64;
      break;
    case LIR_T_U32:
      dst->op = LIR_PUSH_U32;
      dst->u64 = v->u64;
      break;
    case LIR_T_U64:
      dst->op = LIR_PUSH_U64;
      dst->u64 = v->u64;
      break;
    case LIR_T_BOOL:
      dst->op = LIR_PUSH_BOOL;
      dst->u64 = v->u64 != 0 ? 1u : 0u;
      break;
    case LIR_T_F64:
      dst->op = LIR_PUSH_F64;
      dst->f64 = v->f64;
      break;
    case LIR_T_STR:
      dst->op = LIR_PUSH_STR;
      dst->a = v->str;
      break;
    default:
      dst->op = LIR_NOP;
      break;
  }
}

/* ---------------------------------------------------------------------- */
/* String interning for folded concatenations                             */
/* ---------------------------------------------------------------------- */

static int opt_add_string(LangIrModule *m, const unsigned char *data,
                          size_t len, uint32_t *out) {
  for (size_t i = 0; i < m->n_strings; i++) {
    if (m->strings[i].len == len &&
        (len == 0 || memcmp(m->strings[i].data, data, len) == 0)) {
      *out = (uint32_t)i;
      return 0;
    }
  }
  if (m->n_strings == m->cap_strings) {
    size_t nc = m->cap_strings == 0 ? 16u : m->cap_strings * 2u;
    LangIrString *grown =
        (LangIrString *)realloc(m->strings, nc * sizeof(LangIrString));
    if (grown == NULL) {
      return -1;
    }
    m->strings = grown;
    m->cap_strings = nc;
  }
  size_t alloc_len = len == 0 ? 1u : len;
  unsigned char *copy = (unsigned char *)malloc(alloc_len);
  if (copy == NULL) {
    return -1;
  }
  if (len > 0) {
    memcpy(copy, data, len);
  } else {
    copy[0] = 0;
  }
  uint32_t idx = (uint32_t)m->n_strings;
  m->strings[idx].data = copy;
  m->strings[idx].len = len;
  m->n_strings++;
  *out = idx;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Folding helpers                                                        */
/* ---------------------------------------------------------------------- */

static int is_signed_type(uint32_t t) {
  return t == LIR_T_I32 || t == LIR_T_I64;
}

static int is_unsigned_type(uint32_t t) {
  return t == LIR_T_U32 || t == LIR_T_U64;
}

static int is_integer_type(uint32_t t) {
  return is_signed_type(t) || is_unsigned_type(t);
}

static int64_t cval_i64(const CVal *v) {
  if (v->type == LIR_T_I32) {
    return (int64_t)(int32_t)v->i64;
  }
  return v->i64;
}

static uint64_t cval_u64(const CVal *v) {
  if (v->type == LIR_T_U32) {
    return (uint64_t)(uint32_t)v->u64;
  }
  if (v->type == LIR_T_I32) {
    return (uint64_t)(uint32_t)(int32_t)v->i64;
  }
  if (v->type == LIR_T_I64) {
    return (uint64_t)v->i64;
  }
  return v->u64;
}

static int cval_int_range(uint32_t t, int64_t r) {
  if (t == LIR_T_I32) {
    return r >= INT32_MIN && r <= INT32_MAX;
  }
  return t == LIR_T_I64;
}

static int fold_unary(const LangIrInstr *in, const CVal *a, CVal *out) {
  uint32_t t = in->type;
  memset(out, 0, sizeof(*out));
  out->known = 1;
  if (in->op == LIR_NOT) {
    out->type = LIR_T_BOOL;
    out->u64 = (a->u64 == 0) ? 1u : 0u;
    return 1;
  }
  if (in->op == LIR_NEG) {
    if (t == LIR_T_F64) {
      out->type = t;
      out->f64 = -a->f64;
      return 1;
    }
    if (is_signed_type(t)) {
      int64_t x = cval_i64(a);
      if ((t == LIR_T_I32 && x == INT32_MIN) ||
          (t == LIR_T_I64 && x == INT64_MIN)) {
        return 0;
      }
      out->type = t;
      out->i64 = -x;
      return 1;
    }
    if (is_unsigned_type(t)) {
      out->type = t;
      out->u64 = t == LIR_T_U32 ? (uint64_t)(uint32_t)(0u - (uint32_t)a->u64)
                                : (uint64_t)(0ULL - a->u64);
      return 1;
    }
    return 0;
  }
  if (in->op == LIR_BITNOT) {
    if (!is_integer_type(t)) {
      return 0;
    }
    out->type = t;
    if (t == LIR_T_I32) {
      uint32_t u = (uint32_t)cval_u64(a);
      out->i64 = (int64_t)(int32_t)(~u);
    } else if (t == LIR_T_U32) {
      out->u64 = (uint64_t)(uint32_t)(~((uint32_t)a->u64));
    } else if (t == LIR_T_I64) {
      out->i64 = ~a->i64;
    } else {
      out->u64 = ~a->u64;
    }
    return 1;
  }
  return 0;
}

static int fold_str_cmp(const LangIrModule *m, const CVal *a, const CVal *b,
                        int *cmp) {
  if (a->str >= m->n_strings || b->str >= m->n_strings) {
    return 0;
  }
  const LangIrString *sa = &m->strings[a->str];
  const LangIrString *sb = &m->strings[b->str];
  size_t n = sa->len < sb->len ? sa->len : sb->len;
  int c = 0;
  if (n > 0) {
    c = memcmp(sa->data, sb->data, n);
  }
  if (c == 0) {
    if (sa->len < sb->len) {
      c = -1;
    } else if (sa->len > sb->len) {
      c = 1;
    }
  }
  *cmp = c;
  return 1;
}

static int fold_binary(LangIrModule *m, const LangIrInstr *in, const CVal *lhs,
                       const CVal *rhs, CVal *out) {
  uint32_t t = in->type;
  memset(out, 0, sizeof(*out));
  out->known = 1;
  if (in->op == LIR_EQ || in->op == LIR_NE || in->op == LIR_LT ||
      in->op == LIR_LE || in->op == LIR_GT || in->op == LIR_GE) {
    out->type = LIR_T_BOOL;
    int cmp = 0;
    if (t == LIR_T_STR) {
      if (!fold_str_cmp(m, lhs, rhs, &cmp)) {
        return 0;
      }
    } else if (t == LIR_T_F64) {
      int true_v = 0;
      switch (in->op) {
        case LIR_EQ:
          true_v = lhs->f64 == rhs->f64;
          break;
        case LIR_NE:
          true_v = lhs->f64 != rhs->f64;
          break;
        case LIR_LT:
          true_v = lhs->f64 < rhs->f64;
          break;
        case LIR_LE:
          true_v = lhs->f64 <= rhs->f64;
          break;
        case LIR_GT:
          true_v = lhs->f64 > rhs->f64;
          break;
        case LIR_GE:
          true_v = lhs->f64 >= rhs->f64;
          break;
        default:
          break;
      }
      out->u64 = true_v ? 1u : 0u;
      return 1;
    } else if (t == LIR_T_BOOL) {
      int eq = (lhs->u64 != 0) == (rhs->u64 != 0);
      if (in->op == LIR_EQ) {
        out->u64 = eq ? 1u : 0u;
        return 1;
      }
      if (in->op == LIR_NE) {
        out->u64 = eq ? 0u : 1u;
        return 1;
      }
      return 0;
    } else if (is_signed_type(t)) {
      int64_t a = cval_i64(lhs);
      int64_t b = cval_i64(rhs);
      cmp = a < b ? -1 : (a > b ? 1 : 0);
    } else if (is_unsigned_type(t)) {
      uint64_t a = cval_u64(lhs);
      uint64_t b = cval_u64(rhs);
      cmp = a < b ? -1 : (a > b ? 1 : 0);
    } else {
      return 0;
    }
    int true_v = 0;
    switch (in->op) {
      case LIR_EQ:
        true_v = cmp == 0;
        break;
      case LIR_NE:
        true_v = cmp != 0;
        break;
      case LIR_LT:
        true_v = cmp < 0;
        break;
      case LIR_LE:
        true_v = cmp <= 0;
        break;
      case LIR_GT:
        true_v = cmp > 0;
        break;
      case LIR_GE:
        true_v = cmp >= 0;
        break;
      default:
        return 0;
    }
    out->u64 = true_v ? 1u : 0u;
    return 1;
  }
  if (in->op == LIR_ADD && t == LIR_T_STR) {
    if (lhs->str >= m->n_strings || rhs->str >= m->n_strings) {
      return 0;
    }
    const LangIrString *a = &m->strings[lhs->str];
    const LangIrString *b = &m->strings[rhs->str];
    if (a->len > SIZE_MAX - b->len) {
      return 0;
    }
    size_t total = a->len + b->len;
    unsigned char *buf = NULL;
    if (total > 0) {
      buf = (unsigned char *)malloc(total);
      if (buf == NULL) {
        return 0;
      }
      if (a->len > 0) {
        memcpy(buf, a->data, a->len);
      }
      if (b->len > 0) {
        memcpy(buf + a->len, b->data, b->len);
      }
    }
    uint32_t idx = 0;
    int rc = opt_add_string(m, buf, total, &idx);
    free(buf);
    if (rc != 0) {
      return 0;
    }
    out->type = LIR_T_STR;
    out->str = idx;
    return 1;
  }
  if (t == LIR_T_F64) {
    out->type = t;
    switch (in->op) {
      case LIR_ADD:
        out->f64 = lhs->f64 + rhs->f64;
        return 1;
      case LIR_SUB:
        out->f64 = lhs->f64 - rhs->f64;
        return 1;
      case LIR_MUL:
        out->f64 = lhs->f64 * rhs->f64;
        return 1;
      case LIR_DIV:
        out->f64 = lhs->f64 / rhs->f64;
        return 1;
      default:
        return 0;
    }
  }
  if (!is_integer_type(t)) {
    return 0;
  }
  if (in->op == LIR_ADD || in->op == LIR_SUB || in->op == LIR_MUL) {
    out->type = t;
    if (is_signed_type(t)) {
      int64_t a = cval_i64(lhs);
      int64_t b = cval_i64(rhs);
      int64_t r = 0;
      if (in->op == LIR_ADD) {
        if (__builtin_add_overflow(a, b, &r)) {
          return 0;
        }
      } else if (in->op == LIR_SUB) {
        if (__builtin_sub_overflow(a, b, &r)) {
          return 0;
        }
      } else {
        if (__builtin_mul_overflow(a, b, &r)) {
          return 0;
        }
      }
      if (!cval_int_range(t, r)) {
        return 0;
      }
      out->i64 = r;
      return 1;
    }
    uint64_t a = cval_u64(lhs);
    uint64_t b = cval_u64(rhs);
    uint64_t r = 0;
    if (in->op == LIR_ADD) {
      if (__builtin_add_overflow(a, b, &r)) {
        return 0;
      }
    } else if (in->op == LIR_SUB) {
      if (__builtin_sub_overflow(a, b, &r)) {
        return 0;
      }
    } else {
      if (__builtin_mul_overflow(a, b, &r)) {
        return 0;
      }
    }
    if (t == LIR_T_U32 && r > UINT32_MAX) {
      return 0;
    }
    out->u64 = r;
    return 1;
  }
  if (in->op == LIR_DIV || in->op == LIR_MOD) {
    out->type = t;
    if (is_signed_type(t)) {
      int64_t a = cval_i64(lhs);
      int64_t b = cval_i64(rhs);
      if (b == 0) {
        return 0;
      }
      if ((a == INT32_MIN && b == -1 && t == LIR_T_I32) ||
          (a == INT64_MIN && b == -1 && t == LIR_T_I64)) {
        return 0;
      }
      out->i64 = in->op == LIR_DIV ? a / b : a % b;
      return 1;
    }
    uint64_t a = cval_u64(lhs);
    uint64_t b = cval_u64(rhs);
    if (b == 0) {
      return 0;
    }
    out->u64 = in->op == LIR_DIV ? a / b : a % b;
    return 1;
  }
  if (in->op == LIR_BITAND || in->op == LIR_BITOR ||
      in->op == LIR_BITXOR) {
    out->type = t;
    if (t == LIR_T_I32) {
      uint32_t a = (uint32_t)cval_u64(lhs);
      uint32_t b = (uint32_t)cval_u64(rhs);
      uint32_t r = in->op == LIR_BITAND
                       ? (a & b)
                       : (in->op == LIR_BITOR ? (a | b) : (a ^ b));
      out->i64 = (int64_t)(int32_t)r;
      return 1;
    }
    if (t == LIR_T_U32) {
      uint32_t a = (uint32_t)cval_u64(lhs);
      uint32_t b = (uint32_t)cval_u64(rhs);
      uint32_t r = in->op == LIR_BITAND
                       ? (a & b)
                       : (in->op == LIR_BITOR ? (a | b) : (a ^ b));
      out->u64 = (uint64_t)r;
      return 1;
    }
    uint64_t a = cval_u64(lhs);
    uint64_t b = cval_u64(rhs);
    uint64_t r = in->op == LIR_BITAND
                     ? (a & b)
                     : (in->op == LIR_BITOR ? (a | b) : (a ^ b));
    if (t == LIR_T_I64) {
      out->i64 = (int64_t)r;
    } else {
      out->u64 = r;
    }
    return 1;
  }
  if (in->op == LIR_SHL || in->op == LIR_SHR) {
    if (!is_unsigned_type(t)) {
      return 0;
    }
    uint64_t a = cval_u64(lhs);
    uint64_t sh = cval_u64(rhs);
    unsigned bits = t == LIR_T_U32 ? 32u : 64u;
    if (sh >= (uint64_t)bits) {
      return 0;
    }
    out->type = t;
    if (t == LIR_T_U32) {
      uint32_t ua = (uint32_t)a;
      uint32_t ur = in->op == LIR_SHL ? (ua << (unsigned)sh)
                                      : (ua >> (unsigned)sh);
      out->u64 = (uint64_t)ur;
    } else {
      out->u64 = in->op == LIR_SHL ? (a << (unsigned)sh)
                                   : (a >> (unsigned)sh);
    }
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Pass 1: constant folding and local constant propagation                */
/* ---------------------------------------------------------------------- */

#define OPT_SIM_MAX 1024

typedef struct Sim {
  CVal stack[OPT_SIM_MAX];
  size_t depth;
} Sim;

static void sim_clear(Sim *s) { s->depth = 0; }

static void sim_push(Sim *s, CVal v) {
  if (s->depth < OPT_SIM_MAX) {
    s->stack[s->depth++] = v;
  }
}

static CVal sim_pop(Sim *s) {
  if (s->depth == 0) {
    return cval_unknown(LANG_IR_NO_INDEX);
  }
  s->depth--;
  return s->stack[s->depth];
}

static CVal sim_peek(const Sim *s) {
  if (s->depth == 0) {
    return cval_unknown(LANG_IR_NO_INDEX);
  }
  return s->stack[s->depth - 1u];
}

static void nop_producer(LangIrFunction *fn, const CVal *v) {
  if (v->owns_prod && v->prod < fn->n_instrs) {
    LangIrInstr *p = &fn->instrs[v->prod];
    memset(p, 0, sizeof(*p));
    p->op = LIR_NOP;
    p->type = LANG_IR_NO_INDEX;
    p->a = LANG_IR_NO_INDEX;
  }
}

static void local_invalidate_all(CVal *locals, size_t n) {
  for (size_t i = 0; i < n; i++) {
    locals[i].known = 0;
    locals[i].alias_known = 0;
    locals[i].alias_local = 0;
  }
}

static void sim_kill_alias(Sim *s, size_t local) {
  for (size_t i = 0; i < s->depth; i++) {
    if (!s->stack[i].known && s->stack[i].alias_known &&
        s->stack[i].alias_local == local) {
      s->stack[i].alias_known = 0;
      s->stack[i].alias_local = 0;
    }
  }
}

static void local_kill_alias(CVal *locals, size_t n, size_t local) {
  for (size_t i = 0; i < n; i++) {
    if (locals[i].alias_known && locals[i].alias_local == local) {
      locals[i].alias_known = 0;
      locals[i].alias_local = 0;
    }
  }
}

static int const_fold_pass(LangIrModule *m, LangIrFunction *fn,
                           int *out_changed, LangIrOptimizeStats *st) {
  size_t n = fn->n_instrs;
  int changed = 0;
  if (n == 0 || fn->n_locals > 4096u) {
    *out_changed = 0;
    return 0;
  }
  CVal *locals = (CVal *)calloc(fn->n_locals == 0 ? 1u : fn->n_locals,
                                sizeof(CVal));
  if (locals == NULL) {
    return -1;
  }
  for (size_t i = 0; i < fn->n_locals; i++) {
    locals[i] = cval_unknown(fn->locals[i].type);
    locals[i].alias_known = 1;
    locals[i].alias_local = i;
  }
  Sim sim;
  memset(&sim, 0, sizeof(sim));
  for (size_t i = 0; i < n; i++) {
    LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_NOP) {
      continue;
    }
    if (is_literal_push(in->op)) {
      CVal v = cval_from_push(in);
      v.owns_prod = 1;
      v.prod = i;
      sim_push(&sim, v);
      continue;
    }
    switch (in->op) {
      case LIR_LOAD_LOCAL: {
        CVal lv = in->a < fn->n_locals ? locals[in->a]
                                       : cval_unknown(in->type);
        if (lv.known && lv.type == in->type) {
          CVal res = lv;
          res.owns_prod = 1;
          res.prod = i;
          LangIrInstr repl;
          set_const_instr(&repl, &res, in);
          *in = repl;
          changed = 1;
          if (st != NULL) {
            st->constants_folded++;
          }
          sim_push(&sim, res);
        } else if (lv.alias_known && lv.alias_local != in->a &&
                   lv.alias_local < fn->n_locals &&
                   fn->locals[lv.alias_local].type == in->type) {
          /* Rewrite a load of a copied local to load its source. */
          CVal res = cval_unknown(in->type);
          res.alias_known = 1;
          res.alias_local = lv.alias_local;
          in->a = (uint32_t)lv.alias_local;
          changed = 1;
          if (st != NULL) {
            st->copy_propagations++;
          }
          sim_push(&sim, res);
        } else {
          CVal res = cval_unknown(in->type);
          res.alias_known = 1;
          res.alias_local = lv.alias_known ? lv.alias_local : in->a;
          sim_push(&sim, res);
        }
        break;
      }
      case LIR_STORE_LOCAL: {
        CVal v = sim_pop(&sim);
        if (in->a < fn->n_locals) {
          uint32_t dest = in->a;
          if (cval_same_value(&v, &locals[dest])) {
            /* Storing the local's current value back is a no-op; keep the
             * stack effect as a POP so dead-code cleanup can fold it. */
            uint32_t line = in->line;
            uint32_t col = in->col;
            memset(in, 0, sizeof(*in));
            in->op = LIR_POP;
            in->type = LANG_IR_NO_INDEX;
            in->a = LANG_IR_NO_INDEX;
            in->line = line;
            in->col = col;
            changed = 1;
            if (st != NULL) {
              st->redundant_local_stores++;
            }
            break;
          }
          /* The destination changes: any value copied from its old contents
           * is no longer a valid alias. */
          sim_kill_alias(&sim, dest);
          local_kill_alias(locals, fn->n_locals, dest);
          if (v.known) {
            CVal lv = v;
            lv.owns_prod = 0;
            lv.prod = 0;
            lv.alias_known = 0;
            lv.alias_local = 0;
            locals[dest] = lv;
          } else {
            CVal lv = cval_unknown(in->type);
            lv.known = 0;
            lv.alias_known = 1;
            lv.alias_local = v.alias_known && v.alias_local != dest
                                 ? v.alias_local
                                 : dest;
            locals[dest] = lv;
          }
        }
        break;
      }
      case LIR_LOAD_GLOBAL:
        sim_push(&sim, cval_unknown(in->type));
        break;
      case LIR_STORE_GLOBAL:
        (void)sim_pop(&sim);
        break;
      case LIR_ARRAY_NEW: {
        for (uint32_t k = 0; k < in->a; k++) {
          (void)sim_pop(&sim);
        }
        sim_push(&sim, cval_unknown(in->type));
        break;
      }
      case LIR_ARRAY_GET: {
        (void)sim_pop(&sim);
        (void)sim_pop(&sim);
        uint32_t et = in->type < m->n_types ? m->types[in->type].elem
                                            : LANG_IR_NO_INDEX;
        sim_push(&sim, cval_unknown(et));
        break;
      }
      case LIR_ARRAY_SET:
        (void)sim_pop(&sim);
        (void)sim_pop(&sim);
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(in->type));
        break;
      case LIR_STRUCT_NEW: {
        uint32_t nf = in->type < m->n_types &&
                              m->types[in->type].kind == LIR_T_STRUCT
                          ? m->types[in->type].n_fields
                          : in->a;
        for (uint32_t k = 0; k < nf; k++) {
          (void)sim_pop(&sim);
        }
        sim_push(&sim, cval_unknown(in->type));
        break;
      }
      case LIR_STRUCT_GET: {
        (void)sim_pop(&sim);
        uint32_t ft = LANG_IR_NO_INDEX;
        if (in->type < m->n_types &&
            m->types[in->type].kind == LIR_T_STRUCT &&
            in->a < m->types[in->type].n_fields) {
          ft = m->types[in->type].fields[in->a].type;
        }
        sim_push(&sim, cval_unknown(ft));
        break;
      }
      case LIR_STRUCT_SET:
        (void)sim_pop(&sim);
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(in->type));
        break;
      case LIR_ENUM_NEW: {
        for (uint32_t k = 0; k < in->b; k++) {
          (void)sim_pop(&sim);
        }
        sim_push(&sim, cval_unknown(in->type));
        break;
      }
      case LIR_ENUM_TAG:
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(LIR_T_I32));
        break;
      case LIR_ENUM_PAYLOAD: {
        (void)sim_pop(&sim);
        uint32_t pt = LANG_IR_NO_INDEX;
        if (in->type < m->n_types &&
            m->types[in->type].kind == LIR_T_ENUM &&
            in->a < m->types[in->type].n_variants &&
            in->b < m->types[in->type].variants[in->a].n_payload) {
          pt = m->types[in->type].variants[in->a].payload_types[in->b];
        }
        sim_push(&sim, cval_unknown(pt));
        break;
      }
      case LIR_CAST:
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(in->type));
        break;
      case LIR_STR_LEN: {
        CVal a = sim_pop(&sim);
        if (a.known && a.owns_prod && a.type == LIR_T_STR &&
            a.str < m->n_strings) {
          CVal res;
          memset(&res, 0, sizeof(res));
          res.known = 1;
          res.owns_prod = 1;
          res.prod = i;
          res.type = LIR_T_U32;
          res.u64 = (uint64_t)m->strings[a.str].len;
          nop_producer(fn, &a);
          LangIrInstr repl;
          set_const_instr(&repl, &res, in);
          *in = repl;
          changed = 1;
          if (st != NULL) {
            st->constants_folded++;
          }
          sim_push(&sim, res);
        } else {
          sim_push(&sim, cval_unknown(LIR_T_U32));
        }
        break;
      }
      case LIR_STR_GET: {
        CVal idx = sim_pop(&sim);
        CVal str = sim_pop(&sim);
        if (idx.known && idx.owns_prod && str.known && str.owns_prod &&
            str.type == LIR_T_STR && str.str < m->n_strings &&
            is_integer_type(idx.type)) {
          int ok = 0;
          uint64_t pos = 0;
          if (is_signed_type(idx.type)) {
            int64_t sv = cval_i64(&idx);
            if (sv >= 0) {
              pos = (uint64_t)sv;
              ok = 1;
            }
          } else {
            pos = cval_u64(&idx);
            ok = 1;
          }
          if (ok && pos < (uint64_t)m->strings[str.str].len) {
            CVal res;
            memset(&res, 0, sizeof(res));
            res.known = 1;
            res.owns_prod = 1;
            res.prod = i;
            res.type = LIR_T_U32;
            res.u64 = (uint64_t)m->strings[str.str].data[pos];
            nop_producer(fn, &idx);
            nop_producer(fn, &str);
            LangIrInstr repl;
            set_const_instr(&repl, &res, in);
            *in = repl;
            changed = 1;
            if (st != NULL) {
              st->constants_folded++;
            }
            sim_push(&sim, res);
          } else {
            sim_push(&sim, cval_unknown(LIR_T_U32));
          }
        } else {
          sim_push(&sim, cval_unknown(LIR_T_U32));
        }
        break;
      }
      case LIR_NEG:
      case LIR_NOT:
      case LIR_BITNOT: {
        CVal a = sim_pop(&sim);
        CVal res;
        memset(&res, 0, sizeof(res));
        if (a.known && a.owns_prod && fold_unary(in, &a, &res)) {
          res.owns_prod = 1;
          res.prod = i;
          nop_producer(fn, &a);
          LangIrInstr repl;
          set_const_instr(&repl, &res, in);
          *in = repl;
          changed = 1;
          if (st != NULL) {
            st->constants_folded++;
          }
          sim_push(&sim, res);
        } else {
          uint32_t rt = in->op == LIR_NOT ? LIR_T_BOOL : in->type;
          sim_push(&sim, cval_unknown(rt));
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
        CVal rhs = sim_pop(&sim);
        CVal lhs = sim_pop(&sim);
        CVal res;
        memset(&res, 0, sizeof(res));
        int is_cmp = in->op == LIR_EQ || in->op == LIR_NE ||
                     in->op == LIR_LT || in->op == LIR_LE ||
                     in->op == LIR_GT || in->op == LIR_GE;
        if (lhs.known && lhs.owns_prod && rhs.known && rhs.owns_prod &&
            fold_binary(m, in, &lhs, &rhs, &res)) {
          res.owns_prod = 1;
          res.prod = i;
          nop_producer(fn, &lhs);
          nop_producer(fn, &rhs);
          LangIrInstr repl;
          set_const_instr(&repl, &res, in);
          *in = repl;
          changed = 1;
          if (st != NULL) {
            st->constants_folded++;
          }
          sim_push(&sim, res);
        } else {
          sim_push(&sim, cval_unknown(is_cmp ? LIR_T_BOOL : in->type));
        }
        break;
      }
      case LIR_DUP: {
        CVal top = sim_peek(&sim);
        if (sim.depth > 0) {
          /* The producer is still required by the duplicated value. */
          sim.stack[sim.depth - 1u].owns_prod = 0;
        }
        top.owns_prod = 0;
        top.prod = 0;
        sim_push(&sim, top);
        break;
      }
      case LIR_POP:
        (void)sim_pop(&sim);
        break;
      case LIR_JZ:
      case LIR_JNZ:
        (void)sim_pop(&sim);
        sim_clear(&sim);
        local_invalidate_all(locals, fn->n_locals);
        break;
      case LIR_JMP:
      case LIR_RET:
      case LIR_LABEL:
        sim_clear(&sim);
        local_invalidate_all(locals, fn->n_locals);
        break;
      case LIR_CALL: {
        const LangIrFunction *callee = &m->funcs[in->a];
        for (size_t k = 0; k < callee->n_params; k++) {
          (void)sim_pop(&sim);
        }
        if (callee->ret_type != LIR_T_VOID) {
          sim_push(&sim, cval_unknown(callee->ret_type));
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        for (uint32_t k = 0; k < in->b; k++) {
          (void)sim_pop(&sim);
        }
        uint32_t rt = lang_ir_builtin_ret_type(in->a);
        if (rt != LIR_T_VOID) {
          sim_push(&sim, cval_unknown(rt));
        }
        break;
      }
      default:
        break;
    }
  }
  free(locals);
  *out_changed = changed;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Pass 2: dead pure-instruction elimination                              */
/* ---------------------------------------------------------------------- */

static int is_pure_zero_pop_push(LangIrOp op) {
  return is_literal_push(op) || op == LIR_LOAD_LOCAL ||
         op == LIR_LOAD_GLOBAL;
}

static void compact_nops(LangIrFunction *fn, int *changed) {
  size_t out = 0;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    if (fn->instrs[i].op != LIR_NOP) {
      if (out != i) {
        fn->instrs[out] = fn->instrs[i];
      }
      out++;
    } else {
      *changed = 1;
    }
  }
  fn->n_instrs = out;
}

static int dead_pure_pass(LangIrFunction *fn, int *out_changed) {
  int changed = 0;
  /* Remove pure result producers whose value is immediately discarded. */
  for (size_t i = 0; i + 1u < fn->n_instrs; i++) {
    if (fn->instrs[i].op == LIR_NOP) {
      continue;
    }
    if (is_pure_zero_pop_push(fn->instrs[i].op) &&
        fn->instrs[i + 1u].op == LIR_POP) {
      memset(&fn->instrs[i], 0, sizeof(LangIrInstr));
      fn->instrs[i].op = LIR_NOP;
      fn->instrs[i].type = LANG_IR_NO_INDEX;
      fn->instrs[i].a = LANG_IR_NO_INDEX;
      memset(&fn->instrs[i + 1u], 0, sizeof(LangIrInstr));
      fn->instrs[i + 1u].op = LIR_NOP;
      fn->instrs[i + 1u].type = LANG_IR_NO_INDEX;
      fn->instrs[i + 1u].a = LANG_IR_NO_INDEX;
      changed = 1;
      i++;
    }
  }
  compact_nops(fn, &changed);
  *out_changed = changed;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Pass 3: trivial jump / branch / unreachable cleanup                    */
/* ---------------------------------------------------------------------- */

static int set_nop(LangIrInstr *in) {
  memset(in, 0, sizeof(*in));
  in->op = LIR_NOP;
  in->type = LANG_IR_NO_INDEX;
  in->a = LANG_IR_NO_INDEX;
  return 1;
}

static int jump_cleanup_pass(LangIrFunction *fn, int *out_changed) {
  int changed = 0;
  size_t n = fn->n_instrs;
  if (n == 0) {
    *out_changed = 0;
    return 0;
  }
  /* Fold literal boolean conditional branches. */
  for (size_t i = 0; i + 1u < n; i++) {
    LangIrInstr *a = &fn->instrs[i];
    LangIrInstr *b = &fn->instrs[i + 1u];
    if (a->op != LIR_PUSH_BOOL) {
      continue;
    }
    if (b->op != LIR_JZ && b->op != LIR_JNZ) {
      continue;
    }
    int cond = a->u64 != 0;
    int taken = b->op == LIR_JNZ ? cond : !cond;
    uint32_t target = b->a;
    uint32_t line = b->line;
    uint32_t col = b->col;
    (void)set_nop(a);
    memset(b, 0, sizeof(*b));
    if (taken) {
      b->op = LIR_JMP;
      b->type = LANG_IR_NO_INDEX;
      b->a = target;
      b->line = line;
      b->col = col;
    } else {
      b->op = LIR_NOP;
      b->type = LANG_IR_NO_INDEX;
      b->a = LANG_IR_NO_INDEX;
    }
    changed = 1;
  }
  compact_nops(fn, &changed);
  n = fn->n_instrs;
  if (n == 0) {
    *out_changed = changed;
    return 0;
  }
  uint32_t *label_pos = NULL;
  int nl = fn->n_labels == 0 ? 1 : (int)fn->n_labels;
  label_pos = (uint32_t *)malloc((size_t)nl * sizeof(uint32_t));
  if (label_pos == NULL) {
    return -1;
  }
  for (int l = 0; l < nl; l++) {
    label_pos[l] = LANG_IR_NO_INDEX;
  }
  for (size_t i = 0; i < n; i++) {
    if (fn->instrs[i].op == LIR_LABEL &&
        fn->instrs[i].a < fn->n_labels) {
      label_pos[fn->instrs[i].a] = (uint32_t)i;
    }
  }
  /* Retarget jumps to jumps and remove jumps to the next instruction. */
  for (size_t i = 0; i < n; i++) {
    LangIrInstr *in = &fn->instrs[i];
    if (in->op != LIR_JMP && in->op != LIR_JZ && in->op != LIR_JNZ) {
      continue;
    }
    if (in->a >= fn->n_labels) {
      continue;
    }
    uint32_t tgt = in->a;
    for (uint32_t hops = 0; hops < fn->n_labels; hops++) {
      uint32_t pos = label_pos[tgt];
      if (pos == LANG_IR_NO_INDEX || pos >= n) {
        break;
      }
      if (fn->instrs[pos].op != LIR_JMP) {
        break;
      }
      uint32_t next = fn->instrs[pos].a;
      if (next == tgt || next >= fn->n_labels) {
        break;
      }
      tgt = next;
    }
    if (tgt != in->a) {
      in->a = tgt;
      changed = 1;
    }
    uint32_t pos = label_pos[in->a];
    /* A jump whose target label is among the labels immediately following
     * this instruction is a jump to fallthrough. */
    if (pos != LANG_IR_NO_INDEX && pos >= i + 1u) {
      size_t scan = i + 1u;
      while (scan < n && fn->instrs[scan].op == LIR_LABEL) {
        scan++;
      }
      if (pos < scan) {
        if (in->op == LIR_JMP) {
          (void)set_nop(in);
        } else {
          uint32_t line = in->line;
          uint32_t col = in->col;
          memset(in, 0, sizeof(*in));
          in->op = LIR_POP;
          in->type = LANG_IR_NO_INDEX;
          in->a = LANG_IR_NO_INDEX;
          in->line = line;
          in->col = col;
        }
        changed = 1;
      }
    }
  }
  free(label_pos);
  compact_nops(fn, &changed);
  n = fn->n_instrs;
  if (n == 0) {
    *out_changed = changed;
    return 0;
  }
  /* Recompute label positions after compaction for reachability. */
  label_pos = (uint32_t *)malloc((size_t)nl * sizeof(uint32_t));
  if (label_pos == NULL) {
    return -1;
  }
  for (int l = 0; l < nl; l++) {
    label_pos[l] = LANG_IR_NO_INDEX;
  }
  for (size_t i = 0; i < n; i++) {
    if (fn->instrs[i].op == LIR_LABEL &&
        fn->instrs[i].a < fn->n_labels) {
      label_pos[fn->instrs[i].a] = (uint32_t)i;
    }
  }
  unsigned char *reach = (unsigned char *)calloc(n, 1u);
  size_t *queue = (size_t *)malloc(n * sizeof(size_t));
  if (reach == NULL || queue == NULL) {
    free(reach);
    free(queue);
    free(label_pos);
    return -1;
  }
  size_t qh = 0;
  size_t qt = 0;
  reach[0] = 1;
  queue[qt++] = 0;
  while (qh < qt) {
    size_t pos = queue[qh++];
    const LangIrInstr *in = &fn->instrs[pos];
    int fallthrough = 1;
    int jump = -1;
    if (in->op == LIR_JMP) {
      fallthrough = 0;
      jump = (int)in->a;
    } else if (in->op == LIR_JZ || in->op == LIR_JNZ) {
      jump = (int)in->a;
    } else if (in->op == LIR_RET) {
      fallthrough = 0;
    }
    if (jump >= 0 && (uint32_t)jump < fn->n_labels &&
        label_pos[jump] != LANG_IR_NO_INDEX) {
      uint32_t tp = label_pos[jump];
      if (tp < n && !reach[tp]) {
        reach[tp] = 1;
        queue[qt++] = tp;
      }
    }
    if (fallthrough && pos + 1u < n && !reach[pos + 1u]) {
      reach[pos + 1u] = 1;
      queue[qt++] = pos + 1u;
    }
  }
  for (size_t i = 0; i < n; i++) {
    if (!reach[i] && fn->instrs[i].op != LIR_LABEL &&
        fn->instrs[i].op != LIR_NOP) {
      (void)set_nop(&fn->instrs[i]);
      changed = 1;
    }
  }
  free(reach);
  free(queue);
  free(label_pos);
  /* Drop unused labels and renumber the remaining ones densely. */
  if (fn->n_labels > 0) {
    uint32_t oldn = fn->n_labels;
    unsigned char *used = (unsigned char *)calloc(oldn, 1u);
    uint32_t *remap = (uint32_t *)malloc((size_t)oldn * sizeof(uint32_t));
    if (used == NULL || remap == NULL) {
      free(used);
      free(remap);
      return -1;
    }
    for (uint32_t l = 0; l < oldn; l++) {
      remap[l] = LANG_IR_NO_INDEX;
    }
    for (size_t i = 0; i < fn->n_instrs; i++) {
      LangIrOp op = fn->instrs[i].op;
      if ((op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ) &&
          fn->instrs[i].a < oldn) {
        used[fn->instrs[i].a] = 1;
      }
    }
    uint32_t newn = 0;
    for (size_t i = 0; i < fn->n_instrs; i++) {
      if (fn->instrs[i].op == LIR_LABEL && fn->instrs[i].a < oldn &&
          used[fn->instrs[i].a] && remap[fn->instrs[i].a] == LANG_IR_NO_INDEX) {
        remap[fn->instrs[i].a] = newn++;
      }
    }
    for (size_t i = 0; i < fn->n_instrs; i++) {
      LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_LABEL) {
        if (in->a < oldn && remap[in->a] != LANG_IR_NO_INDEX) {
          if (in->a != remap[in->a]) {
            in->a = remap[in->a];
            changed = 1;
          }
        } else {
          (void)set_nop(in);
          changed = 1;
        }
      } else if (in->op == LIR_JMP || in->op == LIR_JZ ||
                 in->op == LIR_JNZ) {
        if (in->a < oldn && remap[in->a] != LANG_IR_NO_INDEX &&
            in->a != remap[in->a]) {
          in->a = remap[in->a];
          changed = 1;
        }
      }
    }
    if (newn != oldn) {
      changed = 1;
    }
    fn->n_labels = newn;
    free(used);
    free(remap);
  }
  compact_nops(fn, &changed);
  *out_changed = changed;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Pass 4: deterministic small-function inlining (-O2/-O3)                */
/* ---------------------------------------------------------------------- */

typedef struct InlineState {
  LangIrModule *mod;
  LangIrOptimizeStats *st;
  size_t sites;
  size_t added;
} InlineState;

typedef struct InlineBuf {
  InlineState *state;
  LangIrFunction *dst;
  LangIrLocal *locals;
  size_t n_locals;
  LangIrInstr *out;
  size_t n_out;
  size_t cap_out;
  uint32_t next_label;
} InlineBuf;

static char *inline_strdup(const char *s) {
  if (s == NULL) {
    s = "";
  }
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, s, n + 1u);
  return out;
}

static void inline_buf_discard(InlineBuf *b) {
  for (size_t i = 0; i < b->n_locals; i++) {
    free(b->locals[i].name);
  }
  free(b->locals);
  free(b->out);
  b->locals = NULL;
  b->out = NULL;
  b->n_locals = 0;
  b->n_out = 0;
  b->cap_out = 0;
}

static int inline_buf_init_locals(InlineBuf *b, const LangIrFunction *dst) {
  b->n_locals = dst->n_locals;
  if (b->n_locals == 0) {
    b->locals = NULL;
    return 0;
  }
  b->locals = (LangIrLocal *)malloc(b->n_locals * sizeof(LangIrLocal));
  if (b->locals == NULL) {
    b->n_locals = 0;
    return -1;
  }
  for (size_t i = 0; i < b->n_locals; i++) {
    b->locals[i].type = dst->locals[i].type;
    b->locals[i].name = inline_strdup(dst->locals[i].name);
    if (b->locals[i].name == NULL) {
      for (size_t j = 0; j < i; j++) {
        free(b->locals[j].name);
      }
      free(b->locals);
      b->locals = NULL;
      b->n_locals = 0;
      return -1;
    }
  }
  return 0;
}

static int inline_emit(InlineBuf *b, LangIrInstr in) {
  if (b->n_out == b->cap_out) {
    size_t nc = b->cap_out == 0 ? 32u : b->cap_out * 2u;
    if (nc < b->cap_out) {
      return -1;
    }
    LangIrInstr *grown =
        (LangIrInstr *)realloc(b->out, nc * sizeof(LangIrInstr));
    if (grown == NULL) {
      return -1;
    }
    b->out = grown;
    b->cap_out = nc;
  }
  b->out[b->n_out++] = in;
  return 0;
}

static int inline_append_locals(InlineBuf *b, const LangIrFunction *src,
                                size_t *out_base) {
  if (src->n_locals == 0) {
    *out_base = b->n_locals;
    return 0;
  }
  if (b->n_locals > SIZE_MAX - src->n_locals) {
    return -1;
  }
  size_t total = b->n_locals + src->n_locals;
  LangIrLocal *grown = (LangIrLocal *)realloc(
      b->locals, total * sizeof(LangIrLocal));
  if (grown == NULL) {
    return -1;
  }
  b->locals = grown;
  size_t base = b->n_locals;
  size_t copied = 0;
  for (size_t i = 0; i < src->n_locals; i++) {
    char *nm = inline_strdup(src->locals[i].name);
    if (nm == NULL) {
      for (size_t j = 0; j < copied; j++) {
        free(b->locals[base + j].name);
      }
      return -1;
    }
    b->locals[base + i].name = nm;
    b->locals[base + i].type = src->locals[i].type;
    copied++;
  }
  b->n_locals = total;
  *out_base = base;
  return 0;
}

/* Return 1 when `start` can reach itself through one or more LIR_CALL edges
 * (i.e. it is directly or mutually recursive). Returns -1 on allocation
 * failure. */
static int fn_in_call_cycle(const LangIrModule *m, size_t start) {
  size_t nf = m->n_funcs;
  if (nf == 0 || start >= nf) {
    return 0;
  }
  unsigned char *seen = (unsigned char *)calloc(nf, 1u);
  size_t *queue = (size_t *)malloc(nf * sizeof(size_t));
  if (seen == NULL || queue == NULL) {
    free(seen);
    free(queue);
    return -1;
  }
  size_t qh = 0;
  size_t qt = 0;
  seen[start] = 1;
  queue[qt++] = start;
  int cyclic = 0;
  while (qh < qt && !cyclic) {
    size_t u = queue[qh++];
    const LangIrFunction *f = &m->funcs[u];
    if (f->is_extern) {
      continue;
    }
    for (size_t i = 0; i < f->n_instrs; i++) {
      if (f->instrs[i].op != LIR_CALL) {
        continue;
      }
      size_t v = (size_t)f->instrs[i].a;
      if (v >= nf) {
        continue;
      }
      if (v == start) {
        cyclic = 1;
        break;
      }
      if (!seen[v]) {
        seen[v] = 1;
        queue[qt++] = v;
      }
    }
  }
  free(seen);
  free(queue);
  return cyclic;
}

static int inline_emit_body(InlineBuf *b, const LangIrFunction *src,
                            size_t local_base, uint32_t label_base,
                            uint32_t end_label, int depth) {
  InlineState *st = b->state;
  for (size_t i = 0; i < src->n_instrs; i++) {
    LangIrInstr c = src->instrs[i];
    switch (c.op) {
      case LIR_LOAD_LOCAL:
      case LIR_STORE_LOCAL:
        if ((size_t)c.a > UINT32_MAX - local_base) {
          return -1;
        }
        c.a = (uint32_t)(local_base + (size_t)c.a);
        break;
      case LIR_LABEL:
      case LIR_JMP:
      case LIR_JZ:
      case LIR_JNZ:
        if ((size_t)c.a > UINT32_MAX - (size_t)label_base) {
          return -1;
        }
        c.a = (uint32_t)((size_t)label_base + (size_t)c.a);
        break;
      default:
        break;
    }
    if (c.op == LIR_RET && end_label != LANG_IR_NO_INDEX) {
      LangIrInstr j;
      memset(&j, 0, sizeof(j));
      j.op = LIR_JMP;
      j.type = LANG_IR_NO_INDEX;
      j.a = end_label;
      j.line = c.line;
      j.col = c.col;
      c = j;
    }
    if (c.op == LIR_CALL) {
      const LangIrFunction *callee = &st->mod->funcs[c.a];
      int inline_it = 0;
      if (!callee->is_extern) {
        int cyclic = fn_in_call_cycle(st->mod, (size_t)c.a);
        if (cyclic < 0) {
          return -1;
        }
        if (cyclic) {
          st->st->inline_rejected_recursive++;
        } else if (depth >= LANG_IR_INLINE_MAX_DEPTH) {
          st->st->inline_rejected_depth++;
        } else if (callee->n_instrs > LANG_IR_INLINE_MAX_CALLEE_INSTRS ||
                   callee->n_params >
                       SIZE_MAX - callee->n_instrs ||
                   callee->n_params + callee->n_instrs >
                       LANG_IR_INLINE_MAX_ADDED ||
                   st->sites >= LANG_IR_INLINE_MAX_SITES ||
                   st->added >
                       LANG_IR_INLINE_MAX_ADDED -
                           (callee->n_params + callee->n_instrs) ||
                   (size_t)callee->n_labels >
                       (size_t)UINT32_MAX - (size_t)b->next_label - 1u) {
          st->st->inline_rejected_budget++;
        } else {
          inline_it = 1;
        }
      }
      if (inline_it) {
        size_t base = 0;
        if (inline_append_locals(b, callee, &base) != 0) {
          return -1;
        }
        uint32_t label_base_c = b->next_label;
        b->next_label += callee->n_labels;
        uint32_t end = b->next_label++;
        for (size_t k = callee->n_params; k > 0; k--) {
          LangIrInstr store;
          memset(&store, 0, sizeof(store));
          store.op = LIR_STORE_LOCAL;
          store.type = callee->param_types[k - 1u];
          store.a = (uint32_t)(base + (k - 1u));
          store.line = c.line;
          store.col = c.col;
          if (inline_emit(b, store) != 0) {
            return -1;
          }
        }
        st->sites++;
        st->added += callee->n_params + callee->n_instrs;
        if (inline_emit_body(b, callee, base, label_base_c, end,
                             depth + 1) != 0) {
          return -1;
        }
        LangIrInstr label;
        memset(&label, 0, sizeof(label));
        label.op = LIR_LABEL;
        label.type = LANG_IR_NO_INDEX;
        label.a = end;
        label.line = c.line;
        label.col = c.col;
        if (inline_emit(b, label) != 0) {
          return -1;
        }
        continue;
      }
    }
    if (inline_emit(b, c) != 0) {
      return -1;
    }
  }
  return 0;
}

static int inline_rewrite_function(InlineState *st, LangIrFunction *fn) {
  InlineBuf b;
  memset(&b, 0, sizeof(b));
  b.state = st;
  b.dst = fn;
  b.next_label = fn->n_labels;
  if (inline_buf_init_locals(&b, fn) != 0) {
    return -1;
  }
  size_t sites_before = st->sites;
  if (inline_emit_body(&b, fn, 0, 0, LANG_IR_NO_INDEX, 0) != 0) {
    inline_buf_discard(&b);
    return -1;
  }
  if (st->sites == sites_before) {
    inline_buf_discard(&b);
    return 0;
  }
  for (size_t i = 0; i < fn->n_locals; i++) {
    free(fn->locals[i].name);
  }
  free(fn->locals);
  free(fn->instrs);
  fn->locals = b.locals;
  fn->n_locals = b.n_locals;
  fn->instrs = b.out;
  fn->n_instrs = b.n_out;
  fn->n_labels = b.next_label;
  b.locals = NULL;
  b.out = NULL;
  b.n_locals = 0;
  b.n_out = 0;
  inline_buf_discard(&b);
  return 0;
}

static int inline_pass(LangIrModule *mod, LangIrOptimizeStats *st) {
  InlineState state;
  memset(&state, 0, sizeof(state));
  state.mod = mod;
  state.st = st;
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern) {
      continue;
    }
    if (inline_rewrite_function(&state, fn) != 0) {
      return -1;
    }
  }
  st->inline_sites += state.sites;
  st->inline_instrs_added += state.added;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Driver                                                                 */
/* ---------------------------------------------------------------------- */

static int verify_pass_boundary(const LangIrModule *mod,
                                LangIrIssueList *issues) {
  size_t before = issues->count;
  int rc = lang_ir_verify_module(mod, issues);
  if (rc != 0 || issues->count != before) {
    return 1;
  }
  return 0;
}

void lang_ir_optimize_stats_init(LangIrOptimizeStats *stats) {
  if (stats != NULL) {
    memset(stats, 0, sizeof(*stats));
  }
}

static size_t count_module_instrs(const LangIrModule *mod) {
  size_t total = 0;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    total += mod->funcs[i].n_instrs;
  }
  return total;
}

static int run_cleanup_rounds(LangIrModule *mod, LangIrIssueList *issues,
                              LangIrOptimizeStats *local, int max_rounds) {
  for (int round = 0; round < max_rounds; round++) {
    int round_change = 0;
    for (size_t fi = 0; fi < mod->n_funcs; fi++) {
      LangIrFunction *fn = &mod->funcs[fi];
      if (fn->is_extern) {
        continue;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      int changed = 0;
      int rc = const_fold_pass(mod, fn, &changed, local);
      if (rc != 0) {
        (void)lang_ir_issue_add(issues, "E0000",
                                fn->name != NULL ? fn->name : "?", SIZE_MAX,
                                "out of memory in optimizer constant fold");
        return 1;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      round_change |= changed;
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      changed = 0;
      rc = jump_cleanup_pass(fn, &changed);
      if (rc != 0) {
        (void)lang_ir_issue_add(issues, "E0000",
                                fn->name != NULL ? fn->name : "?", SIZE_MAX,
                                "out of memory in optimizer jump cleanup");
        return 1;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      round_change |= changed;
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      changed = 0;
      rc = dead_pure_pass(fn, &changed);
      if (rc != 0) {
        (void)lang_ir_issue_add(issues, "E0000",
                                fn->name != NULL ? fn->name : "?", SIZE_MAX,
                                "out of memory in optimizer dead code pass");
        return 1;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      round_change |= changed;
    }
    if (!round_change) {
      break;
    }
  }
  return 0;
}

int lang_ir_optimize_module_stats(LangIrModule *mod, int opt_level,
                                  LangIrIssueList *issues,
                                  LangIrOptimizeStats *stats) {
  if (stats != NULL) {
    memset(stats, 0, sizeof(*stats));
  }
  if (issues == NULL) {
    return 1;
  }
  if (opt_level <= 0) {
    if (stats != NULL) {
      size_t n = count_module_instrs(mod);
      stats->instrs_before = n;
      stats->instrs_after = n;
    }
    return 0;
  }
  LangIrOptimizeStats local;
  memset(&local, 0, sizeof(local));
  local.instrs_before = count_module_instrs(mod);
  if (verify_pass_boundary(mod, issues) != 0) {
    return 1;
  }
  if (run_cleanup_rounds(mod, issues, &local, 4) != 0) {
    return 1;
  }
  if (opt_level >= 2) {
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    size_t sites_before = local.inline_sites;
    if (inline_pass(mod, &local) != 0) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "out of memory in optimizer inlining");
      return 1;
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    if (local.inline_sites != sites_before) {
      if (run_cleanup_rounds(mod, issues, &local, 4) != 0) {
        return 1;
      }
    }
  }
  local.instrs_after = count_module_instrs(mod);
  if (local.instrs_after < local.instrs_before) {
    local.instrs_removed = local.instrs_before - local.instrs_after;
  }
  if (stats != NULL) {
    *stats = local;
  }
  return 0;
}

int lang_ir_optimize_module(LangIrModule *mod, int opt_level,
                            LangIrIssueList *issues) {
  return lang_ir_optimize_module_stats(mod, opt_level, issues, NULL);
}
