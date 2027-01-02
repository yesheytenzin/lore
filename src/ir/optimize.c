#include "optimize.h"

#include "profile.h"
#include "ssa.h"
#include "verify.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Functions that take addresses, use raw pointers, or access views carry
 * memory aliases the scalar/local optimizer does not model.  They are left
 * unoptimized as a unit; alias-free functions in the same module still get
 * the normal passes. */
static int fn_has_alias_ops(const LangIrFunction *fn) {
  if (fn == NULL) {
    return 0;
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    LangIrOp op = fn->instrs[i].op;
    if (op >= LIR_LADDR_LOCAL && op <= LIR_VIEW_INDEX_SET) {
      return 1;
    }
  }
  return 0;
}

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

/* Constant-fold a checked/unchecked primitive cast when the source value is
 * a known constant and the destination range proof succeeds. A checked cast
 * whose constant operand is out of range is deliberately NOT folded so the
 * runtime R0002 trap is preserved exactly. */
static uint64_t cast_mask_bits(unsigned bits) {
  return bits >= 64u ? UINT64_MAX : ((UINT64_C(1) << bits) - 1u);
}

static int64_t cast_sign_extend(uint64_t v, unsigned bits) {
  if (bits == 0u) {
    return 0;
  }
  if (bits >= 64u) {
    return (int64_t)v;
  }
  uint64_t mask = cast_mask_bits(bits);
  v &= mask;
  uint64_t sign = UINT64_C(1) << (bits - 1u);
  if ((v & sign) != 0u) {
    v |= ~mask;
  }
  return (int64_t)v;
}

static int cast_store_result(uint32_t ir_type, uint64_t bits, CVal *out) {
  out->type = ir_type;
  switch (ir_type) {
    case LIR_T_I32:
      out->i64 = (int64_t)(int32_t)(uint32_t)bits;
      return 1;
    case LIR_T_I64:
      out->i64 = (int64_t)bits;
      return 1;
    case LIR_T_U32:
      out->u64 = (uint64_t)(uint32_t)bits;
      return 1;
    case LIR_T_U64:
      out->u64 = bits;
      return 1;
    default:
      return 0;
  }
}

static int fold_cast_const(const LangIrModule *m, const LangIrInstr *in,
                           const CVal *a, CVal *out) {
  memset(out, 0, sizeof(*out));
  /* Pointer-like aggregate casts (str/array/struct/enum <-> i64) are not
   * scalar conversions and must never be constant-folded from bit patterns
   * or string indices. */
  if (!(a->type == LIR_T_BOOL || lang_ir_type_is_numeric(m, a->type))) {
    return 0;
  }
  out->known = 1;
  LangTypeKind src = lang_ir_cast_kind(m, a->type, in->b);
  LangTypeKind dst = lang_ir_cast_kind(m, in->type, in->a);
  int unchecked = (in->b & LANG_IR_CAST_UNCHECKED) != 0;
  if (dst == LANG_TYPE_BOOL) {
    if (src != LANG_TYPE_BOOL) {
      return 0;
    }
    out->type = LIR_T_BOOL;
    out->u64 = a->u64 != 0u ? 1u : 0u;
    return 1;
  }
  if (!lang_type_kind_is_integer(dst) || lang_type_kind_int_bits(dst) == 0u) {
    return 0;
  }
  unsigned dbits = lang_type_kind_int_bits(dst);
  int dsigned = lang_type_kind_is_signed_integer(dst);
  uint64_t bits = 0u;
  if (src == LANG_TYPE_BOOL) {
    bits = a->u64 != 0u ? 1u : 0u;
  } else {
    if (!lang_type_kind_is_integer(src)) {
      return 0;
    }
    unsigned sbits = lang_type_kind_int_bits(src);
    if (sbits == 0u) {
      return 0;
    }
    int ssigned = lang_type_kind_is_signed_integer(src);
    uint64_t raw = 0u;
    if (is_signed_type(a->type)) {
      raw = (uint64_t)cval_i64(a);
    } else {
      raw = cval_u64(a);
    }
    int64_t sval = 0;
    uint64_t uval = 0;
    if (ssigned) {
      sval = cast_sign_extend(raw, sbits);
      uval = (uint64_t)sval;
    } else {
      uval = raw & cast_mask_bits(sbits);
      sval = (int64_t)uval;
    }
    if (!unchecked && !lang_integer_cast_lossless(src, dst)) {
      int64_t min_s = 0;
      uint64_t max_u = 0;
      int dst_is_signed = 0;
      lang_type_kind_int_bounds(dst, &min_s, &max_u, &dst_is_signed);
      int bad = 0;
      if (ssigned) {
        if (dst_is_signed) {
          int64_t max_s = (int64_t)max_u;
          bad = sval < min_s || sval > max_s;
        } else {
          bad = sval < 0 || (uint64_t)sval > max_u;
        }
      } else {
        bad = uval > max_u;
      }
      if (bad) {
        return 0; /* keep runtime R0002 trap */
      }
    }
    bits = ssigned ? (uint64_t)sval : uval;
  }
  if (dbits < 64u) {
    uint64_t mask = cast_mask_bits(dbits);
    bits &= mask;
    if (dsigned && (bits & (UINT64_C(1) << (dbits - 1u))) != 0u) {
      bits |= ~mask;
    }
  }
  return cast_store_result(in->type, bits, out);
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
      case LIR_CAST: {
        CVal a = sim_pop(&sim);
        uint32_t src_kind = in->b & LANG_IR_CAST_SRC_MASK;
        int src_numeric =
            a.type == LIR_T_BOOL || lang_ir_type_is_numeric(m, a.type);
        int dst_numeric = in->type == LIR_T_BOOL ||
                          lang_ir_type_is_numeric(m, in->type);
        if (in->a == src_kind && src_numeric && dst_numeric &&
            in->type != LIR_T_VOID && in->type != LANG_IR_NO_INDEX) {
          /* Same-kind cast is an identity conversion and cannot trap. Keep
           * the operand value (and its constant fact) on the stack. */
          uint32_t line = in->line;
          uint32_t col = in->col;
          memset(in, 0, sizeof(*in));
          in->op = LIR_NOP;
          in->type = LANG_IR_NO_INDEX;
          in->a = LANG_IR_NO_INDEX;
          in->line = line;
          in->col = col;
          changed = 1;
          if (st != NULL) {
            st->algebraic_simplifications++;
            st->checks_elided++;
          }
          sim_push(&sim, a);
        } else {
          uint32_t dst_kind = in->a & LANG_IR_CAST_SRC_MASK;
          LangTypeKind sk = lang_ir_cast_kind(m, a.type, src_kind);
          LangTypeKind dk = lang_ir_cast_kind(m, in->type, dst_kind);
          int checked_elim = (in->b & LANG_IR_CAST_UNCHECKED) == 0u &&
                             lang_type_kind_is_integer(sk) &&
                             lang_type_kind_is_integer(dk) &&
                             !lang_integer_cast_lossless(sk, dk);
          CVal res;
          memset(&res, 0, sizeof(res));
          if (a.known && a.owns_prod &&
              fold_cast_const(m, in, &a, &res)) {
            res.owns_prod = 1;
            res.prod = i;
            nop_producer(fn, &a);
            LangIrInstr repl;
            set_const_instr(&repl, &res, in);
            *in = repl;
            changed = 1;
            if (st != NULL) {
              st->constants_folded++;
              if (checked_elim) {
                st->checks_elided++;
              }
            }
            sim_push(&sim, res);
          } else {
            sim_push(&sim, cval_unknown(in->type));
          }
        }
        break;
      }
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
      case LIR_CALL_INDIRECT: {
        for (uint32_t k = 0; k < in->b + 1u; k++) {
          (void)sim_pop(&sim);
        }
        if (in->type != LIR_T_VOID && in->type != LANG_IR_NO_INDEX) {
          sim_push(&sim, cval_unknown(in->type));
        }
        break;
      }
      case LIR_BOX_NEW: {
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(LIR_T_I64));
        break;
      }
      case LIR_BOX_GET: {
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(in->type));
        break;
      }
      case LIR_BOX_SET: {
        (void)sim_pop(&sim);
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(LIR_T_I64));
        break;
      }
      case LIR_BOX_FREE:
        (void)sim_pop(&sim);
        break;
      default:
        break;
    }
  }
  free(locals);
  *out_changed = changed;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Pass 1b: bounded cross-block local constant/copy propagation           */
/* ---------------------------------------------------------------------- */

/* A deterministic forward must-analysis over the function CFG. Each local
 * maps either to a known constant, to another local whose current value it
 * holds (copy/alias), or to "unknown". Block entry states are recomputed as
 * the merge of predecessor exit states until a fixed point is reached. The
 * analysis is strictly budgeted and only rewrites loads once it has
 * converged; non-convergence simply skips the pass (no rewrite), keeping the
 * transform sound without risking unbounded analysis time. */

#define OPT_CROSS_MAX_INSTRS 50000u
#define OPT_CROSS_MAX_LOCALS 4096u
#define OPT_CROSS_MAX_CELLS 262144u
#define OPT_CROSS_MAX_ROUNDS 64

static int is_const_literal_type(uint32_t t) {
  return t == LIR_T_BOOL || t == LIR_T_I32 || t == LIR_T_I64 ||
         t == LIR_T_U32 || t == LIR_T_U64 || t == LIR_T_F64 ||
         t == LIR_T_STR;
}

static int cb_val_equal(const CVal *a, const CVal *b) {
  if (a->known != b->known) {
    return 0;
  }
  if (a->known) {
    return cval_same_value(a, b);
  }
  if (a->alias_known != b->alias_known) {
    return 0;
  }
  if (!a->alias_known) {
    return 1;
  }
  return a->alias_local == b->alias_local;
}

static int cb_states_equal(const CVal *a, const CVal *b, size_t nl) {
  for (size_t i = 0; i < nl; i++) {
    if (!cb_val_equal(&a[i], &b[i])) {
      return 0;
    }
  }
  return 1;
}

static CVal cb_merge(const CVal *a, const CVal *b, uint32_t type) {
  if (a->known && b->known && cval_same_value(a, b)) {
    CVal r = *a;
    r.owns_prod = 0;
    r.prod = 0;
    r.alias_known = 0;
    r.alias_local = 0;
    return r;
  }
  if (!a->known && !b->known && a->alias_known && b->alias_known &&
      a->alias_local == b->alias_local) {
    CVal r = *a;
    r.owns_prod = 0;
    r.prod = 0;
    return r;
  }
  return cval_unknown(type);
}

static CVal cb_load_value(const CVal *locals, size_t nl, uint32_t local,
                          uint32_t type) {
  CVal res = cval_unknown(type);
  if (local < nl) {
    const CVal *lv = &locals[local];
    if (lv->known && lv->type == type && is_const_literal_type(type)) {
      res = *lv;
      res.owns_prod = 0;
      res.prod = 0;
      res.alias_known = 0;
      res.alias_local = 0;
      return res;
    }
    res.alias_known = 1;
    res.alias_local =
        (lv->alias_known && lv->alias_local < nl) ? lv->alias_local : local;
  }
  return res;
}

static void cb_set_local(const LangIrFunction *fn, CVal *locals, Sim *sim,
                         size_t dest, CVal v) {
  size_t nl = fn->n_locals;
  if (dest >= nl) {
    return;
  }
  sim_kill_alias(sim, dest);
  local_kill_alias(locals, nl, dest);
  uint32_t ltype = fn->locals[dest].type;
  if (v.known && v.type == ltype && is_const_literal_type(ltype)) {
    v.owns_prod = 0;
    v.prod = 0;
    v.alias_known = 0;
    v.alias_local = 0;
    locals[dest] = v;
    return;
  }
  CVal lv = cval_unknown(ltype);
  if (v.alias_known && v.alias_local < nl &&
      fn->locals[v.alias_local].type == ltype) {
    lv.alias_known = 1;
    lv.alias_local = v.alias_local;
  }
  locals[dest] = lv;
}

static void cb_transfer_block(const LangIrFunction *fn,
                              const LangSsaCfgBlock *blk, const CVal *in,
                              CVal *out) {
  size_t nl = fn->n_locals;
  if (nl > 0) {
    memcpy(out, in, nl * sizeof(CVal));
  }
  Sim sim;
  memset(&sim, 0, sizeof(sim));
  for (size_t i = blk->start; i < blk->end && i < fn->n_instrs; i++) {
    const LangIrInstr *in_i = &fn->instrs[i];
    switch (in_i->op) {
      case LIR_NOP:
        break;
      case LIR_PUSH_I32:
      case LIR_PUSH_I64:
      case LIR_PUSH_U32:
      case LIR_PUSH_U64:
      case LIR_PUSH_BOOL:
      case LIR_PUSH_F64:
      case LIR_PUSH_STR: {
        CVal v = cval_from_push(in_i);
        v.owns_prod = 0;
        v.prod = 0;
        v.alias_known = 0;
        v.alias_local = 0;
        sim_push(&sim, v);
        break;
      }
      case LIR_LOAD_LOCAL:
        sim_push(&sim, cb_load_value(out, nl, in_i->a, in_i->type));
        break;
      case LIR_STORE_LOCAL: {
        CVal v = sim_pop(&sim);
        cb_set_local(fn, out, &sim, in_i->a, v);
        break;
      }
      case LIR_DUP: {
        CVal top = sim_peek(&sim);
        if (sim.depth > 0) {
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
      case LIR_BOX_NEW: {
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(LIR_T_I64));
        break;
      }
      case LIR_BOX_GET: {
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(in_i->type));
        break;
      }
      case LIR_BOX_SET: {
        (void)sim_pop(&sim);
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(LIR_T_I64));
        break;
      }
      case LIR_BOX_FREE:
        (void)sim_pop(&sim);
        break;
      default:
        /* Unknown stack shape or side effects: keep local facts but drop
         * abstract stack values that this instruction may consume. */
        sim_clear(&sim);
        break;
    }
  }
}

static void cb_rewrite_block(LangIrFunction *fn, const LangSsaCfgBlock *blk,
                             const CVal *entry, CVal *locals, int *changed,
                             LangIrOptimizeStats *st) {
  size_t nl = fn->n_locals;
  if (nl > 0) {
    memcpy(locals, entry, nl * sizeof(CVal));
  }
  Sim sim;
  memset(&sim, 0, sizeof(sim));
  for (size_t i = blk->start; i < blk->end && i < fn->n_instrs; i++) {
    LangIrInstr *in_i = &fn->instrs[i];
    switch (in_i->op) {
      case LIR_NOP:
        break;
      case LIR_PUSH_I32:
      case LIR_PUSH_I64:
      case LIR_PUSH_U32:
      case LIR_PUSH_U64:
      case LIR_PUSH_BOOL:
      case LIR_PUSH_F64:
      case LIR_PUSH_STR: {
        CVal v = cval_from_push(in_i);
        v.owns_prod = 0;
        v.prod = 0;
        v.alias_known = 0;
        v.alias_local = 0;
        sim_push(&sim, v);
        break;
      }
      case LIR_LOAD_LOCAL: {
        uint32_t a = in_i->a;
        if (a < nl) {
          const CVal *lv = &locals[a];
          if (lv->known && lv->type == in_i->type &&
              is_const_literal_type(in_i->type)) {
            CVal res = *lv;
            res.owns_prod = 0;
            res.prod = 0;
            res.alias_known = 0;
            res.alias_local = 0;
            LangIrInstr repl;
            set_const_instr(&repl, &res, in_i);
            *in_i = repl;
            *changed = 1;
            if (st != NULL) {
              st->cross_block_constants++;
              st->constants_folded++;
            }
            sim_push(&sim, res);
          } else if (lv->alias_known && lv->alias_local != a &&
                     lv->alias_local < nl &&
                     fn->locals[lv->alias_local].type == in_i->type) {
            uint32_t src = (uint32_t)lv->alias_local;
            in_i->a = src;
            *changed = 1;
            if (st != NULL) {
              st->cross_block_copies++;
              st->copy_propagations++;
            }
            CVal res = cval_unknown(in_i->type);
            res.alias_known = 1;
            res.alias_local = src;
            sim_push(&sim, res);
          } else {
            sim_push(&sim, cb_load_value(locals, nl, a, in_i->type));
          }
        } else {
          sim_push(&sim, cval_unknown(in_i->type));
        }
        break;
      }
      case LIR_STORE_LOCAL: {
        CVal v = sim_pop(&sim);
        cb_set_local(fn, locals, &sim, in_i->a, v);
        break;
      }
      case LIR_DUP: {
        CVal top = sim_peek(&sim);
        if (sim.depth > 0) {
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
      case LIR_BOX_NEW: {
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(LIR_T_I64));
        break;
      }
      case LIR_BOX_GET: {
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(in_i->type));
        break;
      }
      case LIR_BOX_SET: {
        (void)sim_pop(&sim);
        (void)sim_pop(&sim);
        sim_push(&sim, cval_unknown(LIR_T_I64));
        break;
      }
      case LIR_BOX_FREE:
        (void)sim_pop(&sim);
        break;
      default:
        sim_clear(&sim);
        break;
    }
  }
}

static int cross_block_prop_pass(const LangIrModule *mod, size_t fi,
                                 LangIrFunction *fn, LangIrIssueList *issues,
                                 int *out_changed,
                                 LangIrOptimizeStats *st) {
  *out_changed = 0;
  size_t nl = fn->n_locals;
  size_t n = fn->n_instrs;
  if (fn->is_extern || n == 0 || nl == 0 || n > OPT_CROSS_MAX_INSTRS ||
      nl > OPT_CROSS_MAX_LOCALS) {
    return 0;
  }
  size_t issues_before = issues->count;
  LangSsaCfg cfg;
  memset(&cfg, 0, sizeof(cfg));
  if (lang_ssa_build_cfg(mod, fi, &cfg, issues) != 0) {
    if (issues->count == issues_before) {
      (void)lang_ir_issue_add(issues, "E0000",
                              fn->name != NULL ? fn->name : "?", SIZE_MAX,
                              "out of memory in optimizer cross-block CFG");
    }
    lang_ssa_cfg_free(&cfg);
    return -1;
  }
  size_t nb = cfg.n_blocks;
  if (nb == 0 || cfg.n_rpo == 0 || nb > OPT_CROSS_MAX_CELLS / nl) {
    lang_ssa_cfg_free(&cfg);
    return 0;
  }
  size_t cells = nb * nl;
  if (cells > SIZE_MAX / sizeof(CVal)) {
    lang_ssa_cfg_free(&cfg);
    return 0;
  }
  CVal *entry = (CVal *)calloc(cells, sizeof(CVal));
  CVal *exits = (CVal *)calloc(cells, sizeof(CVal));
  CVal *tmpin = (CVal *)calloc(nl, sizeof(CVal));
  CVal *tmpout = (CVal *)calloc(nl, sizeof(CVal));
  CVal *scratch = (CVal *)calloc(nl, sizeof(CVal));
  if (entry == NULL || exits == NULL || tmpin == NULL || tmpout == NULL ||
      scratch == NULL) {
    free(entry);
    free(exits);
    free(tmpin);
    free(tmpout);
    free(scratch);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer cross-block pass");
    return -1;
  }
  int converged = 0;
  for (int round = 0; round < OPT_CROSS_MAX_ROUNDS && !converged; round++) {
    int changed = 0;
    for (size_t ri = 0; ri < cfg.n_rpo; ri++) {
      uint32_t b = cfg.rpo[ri];
      if (b >= nb) {
        continue;
      }
      const LangSsaCfgBlock *blk = &cfg.blocks[b];
      if (!blk->reachable) {
        continue;
      }
      memset(tmpin, 0, nl * sizeof(CVal));
      if (b != cfg.entry_block) {
        int have_pred = 0;
        for (size_t p = 0; p < blk->n_preds; p++) {
          uint32_t pi = blk->preds[p];
          if (pi >= nb || !cfg.blocks[pi].reachable) {
            continue;
          }
          const CVal *pout = &exits[(size_t)pi * nl];
          if (!have_pred) {
            memcpy(tmpin, pout, nl * sizeof(CVal));
            have_pred = 1;
          } else {
            for (size_t k = 0; k < nl; k++) {
              tmpin[k] = cb_merge(&tmpin[k], &pout[k],
                                  fn->locals[k].type);
            }
          }
        }
      }
      CVal *bentry = &entry[(size_t)b * nl];
      if (!cb_states_equal(bentry, tmpin, nl)) {
        memcpy(bentry, tmpin, nl * sizeof(CVal));
        changed = 1;
      }
      cb_transfer_block(fn, blk, bentry, tmpout);
      CVal *bexit = &exits[(size_t)b * nl];
      if (!cb_states_equal(bexit, tmpout, nl)) {
        memcpy(bexit, tmpout, nl * sizeof(CVal));
        changed = 1;
      }
    }
    if (!changed) {
      converged = 1;
    }
  }
  int changed = 0;
  if (converged) {
    for (size_t b = 0; b < nb; b++) {
      const LangSsaCfgBlock *blk = &cfg.blocks[b];
      if (!blk->reachable) {
        continue;
      }
      cb_rewrite_block(fn, blk, &entry[(size_t)b * nl], scratch, &changed,
                       st);
    }
  }
  free(entry);
  free(exits);
  free(tmpin);
  free(tmpout);
  free(scratch);
  lang_ssa_cfg_free(&cfg);
  *out_changed = changed;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Pass 1c: pure-expression CSE / value numbering (local + global)        */
/* ---------------------------------------------------------------------- */

/* Hash-consed pure scalar expressions over literals, local loads with a
 * per-block version, and pure unary/binary/cast/string-length operations.
 * Within a basic block equal keys share a temporary; across blocks a key is
 * only shared when every leaf is a function-wide read-only local or literal
 * (so the value is invariant) and the first occurrence's block dominates the
 * later one. First occurrences keep the original computation and store a
 * copy into a fresh temporary; redundant occurrences replace their complete
 * expression tree with a single load of that temporary. Trapping pure
 * operations are safe to share this way because the first occurrence
 * dominates the second with identical operands: if it traps, the second is
 * unreachable; if it does not, the second cannot trap either. */

static char *inline_strdup(const char *s);

typedef struct CseExpr {
  LangIrOp op;
  uint32_t type;
  uint32_t a;
  uint32_t b;
  int64_t i64;
  uint64_t u64;
  double f64;
  uint32_t child0;
  uint32_t child1;
  uint8_t nchild;
  uint8_t global_ok;
} CseExpr;

typedef struct CseTable {
  CseExpr *items;
  size_t count;
  size_t cap;
  uint32_t *slots; /* eid + 1, zero is empty */
  size_t nslots;
} CseTable;

typedef struct CseNode {
  int eid;
  int child0;
  int child1;
  uint8_t nchild;
  size_t pos;
} CseNode;

typedef struct CseOcc {
  uint64_t key;
  size_t pos;
  uint32_t block;
  int eid;
  int node;
  int global_ok;
  uint8_t swapped; /* commutative operands were canonicalized */
} CseOcc;

typedef struct CseVal {
  int valid;
  int eid;
  int node;
} CseVal;

typedef struct CseCtx {
  const LangIrModule *mod;
  const LangIrFunction *fn;
  CseTable tab;
  CseNode *nodes;
  size_t n_nodes;
  size_t cap_nodes;
  CseOcc *occ;
  size_t n_occ;
  size_t cap_occ;
  size_t *depth_before;
  size_t *depth_after;
  unsigned char *read_only;
  unsigned char *global_ro;
  uint64_t *gversions;
} CseCtx;

static uint64_t cse_hash_expr(const CseExpr *e) {
  const unsigned char *p = (const unsigned char *)e;
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < sizeof(*e); i++) {
    h ^= (uint64_t)p[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static int cse_table_rehash(CseTable *t, size_t nslots) {
  uint32_t *slots = (uint32_t *)calloc(nslots, sizeof(uint32_t));
  if (slots == NULL) {
    return -1;
  }
  for (size_t i = 0; i < t->count; i++) {
    size_t mask = nslots - 1u;
    size_t idx = (size_t)(cse_hash_expr(&t->items[i]) & (uint64_t)mask);
    while (slots[idx] != 0u) {
      idx = (idx + 1u) & mask;
    }
    slots[idx] = (uint32_t)(i + 1u);
  }
  free(t->slots);
  t->slots = slots;
  t->nslots = nslots;
  return 0;
}

static int cse_intern(CseTable *t, CseExpr *e, uint32_t *out) {
  if (t->nslots == 0u || (t->count + 1u) * 2u >= t->nslots) {
    size_t next = t->nslots == 0u ? 32u : t->nslots * 2u;
    if (cse_table_rehash(t, next) != 0) {
      return -1;
    }
  }
  if (t->count == t->cap) {
    size_t nc = t->cap == 0u ? 32u : t->cap * 2u;
    CseExpr *grown = (CseExpr *)realloc(t->items, nc * sizeof(CseExpr));
    if (grown == NULL) {
      return -1;
    }
    t->items = grown;
    t->cap = nc;
    /* Slots store item indices; reallocation preserves indices. */
  }
  size_t mask = t->nslots - 1u;
  uint64_t h = cse_hash_expr(e);
  size_t idx = (size_t)(h & (uint64_t)mask);
  for (;;) {
    uint32_t slot = t->slots[idx];
    if (slot == 0u) {
      break;
    }
    CseExpr *old = &t->items[slot - 1u];
    if (memcmp(old, e, sizeof(*e)) == 0) {
      *out = (uint32_t)(slot - 1u);
      return 0;
    }
    idx = (idx + 1u) & mask;
  }
  if (t->count > (size_t)UINT32_MAX - 1u) {
    return -1;
  }
  uint32_t eid = (uint32_t)t->count;
  t->items[t->count++] = *e;
  t->slots[idx] = eid + 1u;
  *out = eid;
  return 0;
}

static void cse_ctx_free(CseCtx *c) {
  free(c->tab.items);
  free(c->tab.slots);
  free(c->nodes);
  free(c->occ);
  free(c->depth_before);
  free(c->depth_after);
  free(c->read_only);
  free(c->global_ro);
  free(c->gversions);
  memset(c, 0, sizeof(*c));
}

static void cse_bad_val(CseVal *v) {
  v->valid = 0;
  v->eid = -1;
  v->node = -1;
}

static int cse_push_val(CseVal **stack, size_t *cap, size_t *depth,
                        CseVal v) {
  if (*depth == *cap) {
    size_t nc = *cap == 0u ? 32u : *cap * 2u;
    CseVal *grown = (CseVal *)realloc(*stack, nc * sizeof(CseVal));
    if (grown == NULL) {
      return -1;
    }
    *stack = grown;
    *cap = nc;
  }
  (*stack)[(*depth)++] = v;
  return 0;
}

static CseVal cse_pop_val(CseVal *stack, size_t *depth) {
  CseVal v;
  if (*depth == 0u) {
    cse_bad_val(&v);
    return v;
  }
  (*depth)--;
  return stack[*depth];
}

static int cse_is_scalar_type(uint32_t t) {
  return t == LIR_T_BOOL || t == LIR_T_I32 || t == LIR_T_I64 ||
         t == LIR_T_U32 || t == LIR_T_U64 || t == LIR_T_F64 ||
         t == LIR_T_STR;
}

static int cse_is_literal_op(LangIrOp op) {
  return is_literal_push(op);
}

static int cse_is_unary_op(LangIrOp op) {
  return op == LIR_NEG || op == LIR_NOT || op == LIR_BITNOT ||
         op == LIR_CAST || op == LIR_STR_LEN;
}

static int cse_is_binary_op(LangIrOp op) {
  return op == LIR_ADD || op == LIR_SUB || op == LIR_MUL || op == LIR_DIV ||
         op == LIR_MOD || op == LIR_BITAND || op == LIR_BITOR ||
         op == LIR_BITXOR || op == LIR_SHL || op == LIR_SHR ||
         op == LIR_EQ || op == LIR_NE || op == LIR_LT || op == LIR_LE ||
         op == LIR_GT || op == LIR_GE;
}

/* Commutative operations whose operand order can be canonicalized in CSE
 * keys. Floating-point add/mul are excluded so NaN payload and signed-zero
 * behavior stay order-exact; integer wrapping/checked ops, bitwise ops and
 * equality/inequality are order-independent (a dominating first occurrence
 * fixes any trap behavior, exactly like ordered CSE). */
static int cse_is_commutative_op(LangIrOp op, uint32_t type) {
  if (op == LIR_EQ || op == LIR_NE) {
    return 1;
  }
  if (!is_integer_type(type)) {
    return 0;
  }
  return op == LIR_ADD || op == LIR_MUL || op == LIR_BITAND ||
         op == LIR_BITOR || op == LIR_BITXOR;
}

static uint32_t cse_expr_result_type(LangIrOp op, uint32_t type) {
  if (op == LIR_EQ || op == LIR_NE || op == LIR_LT || op == LIR_LE ||
      op == LIR_GT || op == LIR_GE) {
    return LIR_T_BOOL;
  }
  return type;
}

static int cse_add_node(CseCtx *c, int eid, int child0, int child1,
                        uint8_t nchild, size_t pos) {
  if (c->n_nodes == c->cap_nodes) {
    size_t nc = c->cap_nodes == 0u ? 64u : c->cap_nodes * 2u;
    if (nc > SIZE_MAX / sizeof(CseNode)) {
      return -1;
    }
    CseNode *grown =
        (CseNode *)realloc(c->nodes, nc * sizeof(CseNode));
    if (grown == NULL) {
      return -1;
    }
    c->nodes = grown;
    c->cap_nodes = nc;
  }
  if (c->n_nodes > (size_t)INT_MAX) {
    return -1;
  }
  int id = (int)c->n_nodes;
  c->nodes[c->n_nodes].eid = eid;
  c->nodes[c->n_nodes].child0 = child0;
  c->nodes[c->n_nodes].child1 = child1;
  c->nodes[c->n_nodes].nchild = nchild;
  c->nodes[c->n_nodes].pos = pos;
  c->n_nodes++;
  return id;
}

static int cse_add_occ(CseCtx *c, uint64_t key, size_t pos, uint32_t block,
                       int eid, int node, int global_ok, int swapped) {
  if (c->n_occ == c->cap_occ) {
    size_t nc = c->cap_occ == 0u ? 64u : c->cap_occ * 2u;
    if (nc > SIZE_MAX / sizeof(CseOcc)) {
      return -1;
    }
    CseOcc *grown = (CseOcc *)realloc(c->occ, nc * sizeof(CseOcc));
    if (grown == NULL) {
      return -1;
    }
    c->occ = grown;
    c->cap_occ = nc;
  }
  CseOcc *o = &c->occ[c->n_occ++];
  o->key = key;
  o->pos = pos;
  o->block = block;
  o->eid = eid;
  o->node = node;
  o->global_ok = global_ok;
  o->swapped = swapped ? 1u : 0u;
  return 0;
}

static int cse_scan_block(CseCtx *c, const LangSsaCfg *cfg, uint32_t bid,
                          uint64_t *versions, uint64_t *gversions,
                          const unsigned char *global_ro) {
  const LangIrFunction *fn = c->fn;
  const LangSsaCfgBlock *blk = &cfg->blocks[bid];
  if (!blk->reachable) {
    return 0;
  }
  size_t nl = fn->n_locals;
  size_t ng = c->mod->n_globals;
  for (size_t k = 0; k < nl; k++) {
    versions[k] = 0;
  }
  for (size_t k = 0; k < ng; k++) {
    gversions[k] = 0;
  }
  CseVal *stack = NULL;
  size_t cap = 0;
  size_t depth = 0;
  for (uint32_t k = 0; k < blk->entry_depth; k++) {
    CseVal bad;
    cse_bad_val(&bad);
    if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
      free(stack);
      return -1;
    }
  }
  for (size_t i = blk->start; i < blk->end && i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    c->depth_before[i] = depth;
    if (in->op == LIR_NOP) {
      c->depth_after[i] = depth;
      continue;
    }
    if (in->op == LIR_LABEL) {
      c->depth_after[i] = depth;
      continue;
    }
    if (cse_is_literal_op(in->op)) {
      CseExpr e;
      memset(&e, 0, sizeof(e));
      e.op = in->op;
      e.type = in->type;
      e.a = in->a;
      e.i64 = in->i64;
      e.u64 = in->u64;
      e.f64 = in->f64;
      e.global_ok = 1u;
      uint32_t eid = 0;
      if (cse_intern(&c->tab, &e, &eid) != 0) {
        free(stack);
        return -1;
      }
      int node = cse_add_node(c, (int)eid, -1, -1, 0, i);
      if (node < 0) {
        free(stack);
        return -1;
      }
      CseVal v = {1, (int)eid, node};
      if (cse_push_val(&stack, &cap, &depth, v) != 0) {
        free(stack);
        return -1;
      }
      c->depth_after[i] = depth;
      continue;
    }
    if (in->op == LIR_LOAD_LOCAL) {
      if (in->a < nl && cse_is_scalar_type(in->type) &&
          fn->locals[in->a].type == in->type) {
        CseExpr e;
        memset(&e, 0, sizeof(e));
        e.op = LIR_LOAD_LOCAL;
        e.type = in->type;
        e.a = in->a;
        e.u64 = c->read_only[in->a] ? 0u : versions[in->a];
        e.global_ok = c->read_only[in->a] ? 1u : 0u;
        uint32_t eid = 0;
        if (cse_intern(&c->tab, &e, &eid) != 0) {
          free(stack);
          return -1;
        }
        int node = cse_add_node(c, (int)eid, -1, -1, 0, i);
        if (node < 0) {
          free(stack);
          return -1;
        }
        CseVal v = {1, (int)eid, node};
        if (cse_push_val(&stack, &cap, &depth, v) != 0) {
          free(stack);
          return -1;
        }
      } else {
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
      }
      c->depth_after[i] = depth;
      continue;
    }
    if (in->op == LIR_LOAD_GLOBAL) {
      if (in->a < ng && cse_is_scalar_type(in->type) &&
          c->mod->globals[in->a].type == in->type) {
        int ro = global_ro[in->a] != 0u;
        CseExpr e;
        memset(&e, 0, sizeof(e));
        e.op = LIR_LOAD_GLOBAL;
        e.type = in->type;
        e.a = in->a;
        e.u64 = ro ? 0u : gversions[in->a];
        e.global_ok = ro ? 1u : 0u;
        uint32_t eid = 0;
        if (cse_intern(&c->tab, &e, &eid) != 0) {
          free(stack);
          return -1;
        }
        int node = cse_add_node(c, (int)eid, -1, -1, 0, i);
        if (node < 0) {
          free(stack);
          return -1;
        }
        uint64_t key =
            ((uint64_t)(e.global_ok ? UINT32_MAX : bid) << 32) |
            (uint64_t)eid;
        if (cse_add_occ(c, key, i, bid, (int)eid, node,
                        e.global_ok ? 1 : 0, 0) != 0) {
          free(stack);
          return -1;
        }
        CseVal v = {1, (int)eid, node};
        if (cse_push_val(&stack, &cap, &depth, v) != 0) {
          free(stack);
          return -1;
        }
      } else {
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
      }
      c->depth_after[i] = depth;
      continue;
    }
    if (in->op == LIR_STORE_LOCAL) {
      (void)cse_pop_val(stack, &depth);
      if (in->a < nl) {
        versions[in->a]++;
      }
      c->depth_after[i] = depth;
      continue;
    }
    if (in->op == LIR_DUP) {
      CseVal top;
      if (depth > 0u) {
        top = stack[depth - 1u];
      } else {
        cse_bad_val(&top);
      }
      if (top.valid && top.node >= 0) {
        int node = cse_add_node(c, top.eid, top.node, -1, 1, i);
        if (node < 0) {
          free(stack);
          return -1;
        }
        /* Alias nodes do not create a new expression occurrence, but the
         * DUP instruction belongs to any enclosing expression tree. */
        CseVal v = {1, top.eid, node};
        if (cse_push_val(&stack, &cap, &depth, v) != 0) {
          free(stack);
          return -1;
        }
      } else {
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
      }
      c->depth_after[i] = depth;
      continue;
    }
    if (in->op == LIR_POP) {
      (void)cse_pop_val(stack, &depth);
      c->depth_after[i] = depth;
      continue;
    }
    if (cse_is_unary_op(in->op) || cse_is_binary_op(in->op)) {
      int binary = cse_is_binary_op(in->op);
      CseVal right;
      cse_bad_val(&right);
      CseVal left;
      cse_bad_val(&left);
      if (binary) {
        right = cse_pop_val(stack, &depth);
        left = cse_pop_val(stack, &depth);
      } else {
        left = cse_pop_val(stack, &depth);
      }
      if (left.valid && (!binary || right.valid) && left.node >= 0 &&
          (!binary || right.node >= 0)) {
        CseExpr e;
        memset(&e, 0, sizeof(e));
        e.op = in->op;
        e.type = in->type;
        e.a = in->a;
        e.b = in->b;
        e.child0 = (uint32_t)left.eid;
        e.child1 = binary ? (uint32_t)right.eid : 0u;
        e.nchild = binary ? 2u : 1u;
        int swapped = 0;
        if (binary && cse_is_commutative_op(in->op, in->type) &&
            e.child0 > e.child1) {
          uint32_t tmp = e.child0;
          e.child0 = e.child1;
          e.child1 = tmp;
          swapped = 1;
        }
        e.global_ok = c->tab.items[left.eid].global_ok &&
                      (!binary || c->tab.items[right.eid].global_ok);
        uint32_t eid = 0;
        if (cse_intern(&c->tab, &e, &eid) != 0) {
          free(stack);
          return -1;
        }
        int node = cse_add_node(c, (int)eid, left.node,
                                binary ? right.node : -1,
                                binary ? 2u : 1u, i);
        if (node < 0) {
          free(stack);
          return -1;
        }
        uint64_t key =
            ((uint64_t)(e.global_ok ? UINT32_MAX : bid) << 32) |
            (uint64_t)eid;
        if (cse_add_occ(c, key, i, bid, (int)eid, node,
                        e.global_ok ? 1 : 0, swapped) != 0) {
          free(stack);
          return -1;
        }
        CseVal v = {1, (int)eid, node};
        if (cse_push_val(&stack, &cap, &depth, v) != 0) {
          free(stack);
          return -1;
        }
      } else {
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
      }
      c->depth_after[i] = depth;
      continue;
    }
    /* Non-pure operations: track stack depth with unknown values. */
    switch (in->op) {
      case LIR_FN_ADDR:
      case LIR_LADDR_LOCAL:
      case LIR_LADDR_GLOBAL: {
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
        break;
      }
      case LIR_STORE_GLOBAL:
        (void)cse_pop_val(stack, &depth);
        if (in->a < ng) {
          gversions[in->a]++;
        }
        break;
      case LIR_BOX_FREE:
        (void)cse_pop_val(stack, &depth);
        break;
      case LIR_ARRAY_NEW: {
        for (uint32_t k = 0; k < in->a; k++) {
          (void)cse_pop_val(stack, &depth);
        }
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
        break;
      }
      case LIR_ARRAY_GET:
      case LIR_STR_GET:
      case LIR_BOX_SET:
      case LIR_LARRAY_ADDR:
      case LIR_PTR_STORE:
      case LIR_VIEW_SET:
      case LIR_VIEW_INDEX_ADDR:
      case LIR_VIEW_INDEX_GET: {
        for (int k = 0; k < 2; k++) {
          (void)cse_pop_val(stack, &depth);
        }
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
        break;
      }
      case LIR_ARRAY_SET:
      case LIR_VIEW_INDEX_SET: {
        for (int k = 0; k < 3; k++) {
          (void)cse_pop_val(stack, &depth);
        }
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
        break;
      }
      case LIR_BOX_NEW:
      case LIR_STRUCT_GET:
      case LIR_ENUM_TAG:
      case LIR_ENUM_PAYLOAD:
      case LIR_BOX_GET:
      case LIR_LFIELD_ADDR:
      case LIR_PTR_LOAD:
      case LIR_VIEW_NEW:
      case LIR_VIEW_GET:
      case LIR_VIEW_TARGET: {
        (void)cse_pop_val(stack, &depth);
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
        break;
      }
      case LIR_STRUCT_NEW: {
        for (uint32_t k = 0; k < in->a; k++) {
          (void)cse_pop_val(stack, &depth);
        }
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
        break;
      }
      case LIR_STRUCT_SET:
      case LIR_ENUM_NEW: {
        uint32_t n = in->op == LIR_STRUCT_SET ? 2u : in->b;
        for (uint32_t k = 0; k < n; k++) {
          (void)cse_pop_val(stack, &depth);
        }
        CseVal bad;
        cse_bad_val(&bad);
        if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
          free(stack);
          return -1;
        }
        break;
      }
      case LIR_CALL: {
        for (uint32_t k = 0; k < in->b; k++) {
          (void)cse_pop_val(stack, &depth);
        }
        /* A callee may mutate any module global. */
        for (size_t k = 0; k < ng; k++) {
          gversions[k]++;
        }
        if (in->type != LIR_T_VOID && in->type != LANG_IR_NO_INDEX) {
          CseVal bad;
          cse_bad_val(&bad);
          if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
            free(stack);
            return -1;
          }
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        for (uint32_t k = 0; k < in->b; k++) {
          (void)cse_pop_val(stack, &depth);
        }
        uint32_t rt = lang_ir_builtin_ret_type(in->a);
        if (rt != LIR_T_VOID) {
          CseVal bad;
          cse_bad_val(&bad);
          if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
            free(stack);
            return -1;
          }
        }
        break;
      }
      case LIR_CALL_INDIRECT: {
        for (uint32_t k = 0; k < in->b + 1u; k++) {
          (void)cse_pop_val(stack, &depth);
        }
        for (size_t k = 0; k < ng; k++) {
          gversions[k]++;
        }
        if (in->type != LIR_T_VOID && in->type != LANG_IR_NO_INDEX) {
          CseVal bad;
          cse_bad_val(&bad);
          if (cse_push_val(&stack, &cap, &depth, bad) != 0) {
            free(stack);
            return -1;
          }
        }
        break;
      }
      case LIR_JZ:
      case LIR_JNZ:
        (void)cse_pop_val(stack, &depth);
        break;
      case LIR_JMP:
        break;
      case LIR_RET:
        if (in->type != LIR_T_VOID && in->type != LANG_IR_NO_INDEX) {
          (void)cse_pop_val(stack, &depth);
        }
        break;
      default:
        free(stack);
        return 1; /* unsupported shape: skip CSE for this function */
    }
    c->depth_after[i] = depth;
  }
  free(stack);
  return 0;
}

static int cse_occ_cmp(const void *pa, const void *pb) {
  const CseOcc *a = (const CseOcc *)pa;
  const CseOcc *b = (const CseOcc *)pb;
  if (a->key < b->key) {
    return -1;
  }
  if (a->key > b->key) {
    return 1;
  }
  if (a->pos < b->pos) {
    return -1;
  }
  if (a->pos > b->pos) {
    return 1;
  }
  return 0;
}

typedef struct CsePlan {
  uint64_t key;
  size_t pos;
  int eid;
  int node;
  int global_ok;
  int commutative_pair;
  size_t *positions;
  size_t n_positions;
  int accepted;
  size_t leader_pos;
} CsePlan;

typedef struct CseGroup {
  uint64_t key;
  size_t start;
  size_t count;
  int global_ok;
  int leader_occ; /* index into sorted occurrence array */
  int active;
  int temp_local;
} CseGroup;

static void cse_plan_free(CsePlan *plans, size_t n) {
  for (size_t i = 0; i < n; i++) {
    free(plans[i].positions);
  }
  free(plans);
}

/* Collect the unique instruction positions owned by expression tree `node`.
 * Returns 0 on success, -1 on OOM/invalid. */
static int cse_collect_tree(const CseCtx *c, int node, uint32_t *mark,
                            uint32_t gen, size_t **out_pos,
                            size_t *out_count) {
  *out_pos = NULL;
  *out_count = 0;
  if (node < 0 || (size_t)node >= c->n_nodes) {
    return -1;
  }
  size_t cap_nodes = 32;
  size_t nstack = 0;
  int *stack = (int *)malloc(cap_nodes * sizeof(int));
  size_t cap_pos = 32;
  size_t npos = 0;
  size_t *pos = (size_t *)malloc(cap_pos * sizeof(size_t));
  if (stack == NULL || pos == NULL) {
    free(stack);
    free(pos);
    return -1;
  }
  stack[nstack++] = node;
  while (nstack > 0u) {
    int id = stack[--nstack];
    if (id < 0 || (size_t)id >= c->n_nodes) {
      free(stack);
      free(pos);
      return -1;
    }
    if (mark[id] == gen) {
      continue;
    }
    mark[id] = gen;
    const CseNode *nd = &c->nodes[id];
    if (npos == cap_pos) {
      size_t nc = cap_pos * 2u;
      size_t *grown = (size_t *)realloc(pos, nc * sizeof(size_t));
      if (grown == NULL) {
        free(stack);
        free(pos);
        return -1;
      }
      pos = grown;
      cap_pos = nc;
    }
    pos[npos++] = nd->pos;
    for (uint8_t k = 0; k < nd->nchild; k++) {
      int child = k == 0u ? nd->child0 : nd->child1;
      if (nstack == cap_nodes) {
        size_t nc = cap_nodes * 2u;
        int *grown = (int *)realloc(stack, nc * sizeof(int));
        if (grown == NULL) {
          free(stack);
          free(pos);
          return -1;
        }
        stack = grown;
        cap_nodes = nc;
      }
      stack[nstack++] = child;
    }
  }
  free(stack);
  *out_pos = pos;
  *out_count = npos;
  return 0;
}

static int cse_tree_eligible(const CseCtx *c, const CsePlan *p,
                             uint32_t *mark, uint32_t gen,
                             size_t **out_pos, size_t *out_count) {
  size_t *pos = NULL;
  size_t npos = 0;
  if (cse_collect_tree(c, p->node, mark, gen, &pos, &npos) != 0) {
    return 0;
  }
  size_t minpos = SIZE_MAX;
  size_t maxpos = 0;
  for (size_t k = 0; k < npos; k++) {
    if (pos[k] < minpos) {
      minpos = pos[k];
    }
    if (pos[k] > maxpos) {
      maxpos = pos[k];
    }
  }
  if (maxpos != p->pos || minpos > p->pos ||
      c->depth_before[minpos] == SIZE_MAX ||
      c->depth_after[p->pos] == SIZE_MAX ||
      c->depth_after[p->pos] != c->depth_before[minpos] + 1u) {
    free(pos);
    return 0;
  }
  /* Every non-NOP instruction in the span must belong to the tree, so
   * replacing the span cannot drop an unrelated side effect or trap. */
  for (size_t q = minpos; q <= maxpos; q++) {
    if (c->fn->instrs[q].op == LIR_NOP) {
      continue;
    }
    int found = 0;
    for (size_t k = 0; k < npos; k++) {
      if (pos[k] == q) {
        found = 1;
        break;
      }
    }
    if (!found) {
      free(pos);
      return 0;
    }
  }
  /* The tree must be inside one basic block. */
  for (size_t k = 0; k < npos; k++) {
    if (pos[k] >= c->fn->n_instrs) {
      free(pos);
      return 0;
    }
  }
  *out_pos = pos;
  *out_count = npos;
  return 1;
}

/* Dominator sets over reachable CFG blocks as dense bitsets. */
static int cse_compute_dom(const LangSsaCfg *cfg, uint32_t **out_dom,
                           size_t *out_words) {
  *out_dom = NULL;
  *out_words = 0;
  size_t nb = cfg->n_blocks;
  if (nb == 0u || nb > 2048u) {
    return 0;
  }
  size_t words = (nb + 31u) / 32u;
  if (nb > SIZE_MAX / words || (nb * words) > SIZE_MAX / sizeof(uint32_t)) {
    return 0;
  }
  uint32_t *dom = (uint32_t *)calloc(nb * words, sizeof(uint32_t));
  if (dom == NULL) {
    return -1;
  }
  for (size_t b = 0; b < nb; b++) {
    uint32_t *row = &dom[b * words];
    if (!cfg->blocks[b].reachable) {
      continue;
    }
    if ((uint32_t)b == cfg->entry_block) {
      row[b / 32u] |= 1u << (b % 32u);
    } else {
      for (size_t w = 0; w < words; w++) {
        row[w] = UINT32_MAX;
      }
      size_t extra = words * 32u - nb;
      if (extra > 0u) {
        row[words - 1u] &= ~((1u << extra) - 1u);
      }
    }
  }
  int changed = 1;
  size_t rounds = 0;
  while (changed && rounds < nb * 2u + 32u) {
    changed = 0;
    rounds++;
    for (size_t r = 0; r < cfg->n_rpo; r++) {
      uint32_t b = cfg->rpo[r];
      if (b >= nb || b == cfg->entry_block ||
          !cfg->blocks[b].reachable) {
        continue;
      }
      uint32_t *row = &dom[(size_t)b * words];
      uint32_t *tmp = (uint32_t *)malloc(words * sizeof(uint32_t));
      if (tmp == NULL) {
        free(dom);
        return -1;
      }
      for (size_t w = 0; w < words; w++) {
        tmp[w] = UINT32_MAX;
      }
      size_t extra = words * 32u - nb;
      if (extra > 0u) {
        tmp[words - 1u] &= ~((1u << extra) - 1u);
      }
      int have_pred = 0;
      const LangSsaCfgBlock *blk = &cfg->blocks[b];
      for (size_t p = 0; p < blk->n_preds; p++) {
        uint32_t pi = blk->preds[p];
        if (pi >= nb || !cfg->blocks[pi].reachable) {
          continue;
        }
        const uint32_t *prow = &dom[(size_t)pi * words];
        if (!have_pred) {
          for (size_t w = 0; w < words; w++) {
            tmp[w] = prow[w];
          }
          have_pred = 1;
        } else {
          for (size_t w = 0; w < words; w++) {
            tmp[w] &= prow[w];
          }
        }
      }
      if (!have_pred) {
        for (size_t w = 0; w < words; w++) {
          tmp[w] = 0;
        }
      }
      tmp[b / 32u] |= 1u << (b % 32u);
      if (memcmp(tmp, row, words * sizeof(uint32_t)) != 0) {
        memcpy(row, tmp, words * sizeof(uint32_t));
        changed = 1;
      }
      free(tmp);
    }
  }
  if (changed) {
    free(dom);
    return 0;
  }
  *out_dom = dom;
  *out_words = words;
  return 1;
}

static int cse_dom_contains(const uint32_t *dom, size_t words, uint32_t a,
                            uint32_t b) {
  if (dom == NULL || a > b || b / 32u >= words) {
    return 0;
  }
  return (dom[(size_t)b * words + a / 32u] >> (a % 32u)) & 1u;
}

static int cse_plan_cmp_desc(const void *pa, const void *pb) {
  const CsePlan *a = (const CsePlan *)pa;
  const CsePlan *b = (const CsePlan *)pb;
  if (a->pos > b->pos) {
    return -1;
  }
  if (a->pos < b->pos) {
    return 1;
  }
  if (a->eid < b->eid) {
    return -1;
  }
  if (a->eid > b->eid) {
    return 1;
  }
  return 0;
}

static int cse_pass(const LangIrModule *mod, size_t fi, LangIrFunction *fn,
                    LangIrIssueList *issues, int *out_changed,
                    LangIrOptimizeStats *st) {
  *out_changed = 0;
  size_t n = fn->n_instrs;
  size_t nl = fn->n_locals;
  if (fn->is_extern || n < 2u || n > 50000u || nl > 4096u) {
    return 0;
  }
  CseCtx c;
  memset(&c, 0, sizeof(c));
  c.mod = mod;
  c.fn = fn;
  size_t issues_before = issues->count;
  LangSsaCfg cfg;
  memset(&cfg, 0, sizeof(cfg));
  if (lang_ssa_build_cfg(mod, fi, &cfg, issues) != 0) {
    if (issues->count == issues_before) {
      (void)lang_ir_issue_add(issues, "E0000",
                              fn->name != NULL ? fn->name : "?", SIZE_MAX,
                              "out of memory in optimizer CSE CFG");
    }
    lang_ssa_cfg_free(&cfg);
    return -1;
  }
  if (lang_ssa_validate_cfg(mod, &cfg, issues) != 0) {
    lang_ssa_cfg_free(&cfg);
    return -1;
  }
  c.depth_before = (size_t *)malloc(n * sizeof(size_t));
  c.depth_after = (size_t *)malloc(n * sizeof(size_t));
  c.read_only = (unsigned char *)calloc(nl == 0u ? 1u : nl, 1u);
  size_t ng = mod->n_globals;
  c.global_ro = (unsigned char *)calloc(ng == 0u ? 1u : ng, 1u);
  c.gversions = (uint64_t *)calloc(ng == 0u ? 1u : ng, sizeof(uint64_t));
  if (c.depth_before == NULL || c.depth_after == NULL ||
      c.read_only == NULL || c.global_ro == NULL || c.gversions == NULL) {
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE");
    return -1;
  }
  for (size_t i = 0; i < n; i++) {
    c.depth_before[i] = SIZE_MAX;
    c.depth_after[i] = SIZE_MAX;
  }
  /* Default read-only = true, then clear all written locals. */
  memset(c.read_only, 1, nl == 0u ? 1u : nl);
  int has_call = 0;
  for (size_t i = 0; i < n; i++) {
    if (fn->instrs[i].op == LIR_STORE_LOCAL &&
        fn->instrs[i].a < nl) {
      c.read_only[fn->instrs[i].a] = 0u;
    }
    if (fn->instrs[i].op == LIR_CALL ||
        fn->instrs[i].op == LIR_CALL_INDIRECT) {
      has_call = 1;
    }
  }
  for (size_t i = 0; i < nl; i++) {
    /* Only scalar locals can be expression leaves. */
    if (!cse_is_scalar_type(fn->locals[i].type)) {
      c.read_only[i] = 0u;
    }
  }
  /* Globals are cross-block value numbers only when the function never
   * stores them and contains no call that could mutate them. */
  if (ng > 0u) {
    memset(c.global_ro, 1, ng);
    if (has_call) {
      memset(c.global_ro, 0, ng);
    } else {
      for (size_t i = 0; i < n; i++) {
        if (fn->instrs[i].op == LIR_STORE_GLOBAL &&
            fn->instrs[i].a < ng) {
          c.global_ro[fn->instrs[i].a] = 0u;
        }
      }
    }
  }
  uint64_t *versions = (uint64_t *)calloc(nl == 0u ? 1u : nl,
                                          sizeof(uint64_t));
  if (versions == NULL) {
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE");
    return -1;
  }
  int scan_rc = 0;
  for (size_t b = 0; b < cfg.n_blocks && scan_rc == 0; b++) {
    if (!cfg.blocks[b].reachable) {
      continue;
    }
    scan_rc = cse_scan_block(&c, &cfg, (uint32_t)b, versions, c.gversions,
                             c.global_ro);
  }
  free(versions);
  if (scan_rc < 0) {
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE");
    return -1;
  }
  if (scan_rc > 0 || c.n_occ < 2u) {
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    return 0;
  }
  qsort(c.occ, c.n_occ, sizeof(CseOcc), cse_occ_cmp);
  uint32_t *dom = NULL;
  size_t dom_words = 0;
  int dom_rc = cse_compute_dom(&cfg, &dom, &dom_words);
  if (dom_rc < 0) {
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE dominators");
    return -1;
  }
  /* Group occurrences by key. */
  size_t n_groups = 0;
  for (size_t i = 0; i < c.n_occ;) {
    size_t j = i + 1u;
    while (j < c.n_occ && c.occ[j].key == c.occ[i].key) {
      j++;
    }
    n_groups++;
    i = j;
  }
  CseGroup *groups = (CseGroup *)calloc(n_groups == 0u ? 1u : n_groups,
                                        sizeof(CseGroup));
  if (groups == NULL) {
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE groups");
    return -1;
  }
  unsigned char *leader_pos = (unsigned char *)calloc(n, 1u);
  if (leader_pos == NULL) {
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE leaders");
    return -1;
  }
  size_t gi = 0;
  for (size_t i = 0; i < c.n_occ;) {
    size_t j = i + 1u;
    while (j < c.n_occ && c.occ[j].key == c.occ[i].key) {
      j++;
    }
    groups[gi].key = c.occ[i].key;
    groups[gi].start = i;
    groups[gi].count = j - i;
    groups[gi].global_ok = c.occ[i].global_ok;
    groups[gi].leader_occ = -1;
    groups[gi].temp_local = -1;
    /* Find an occurrence that dominates all others in the group. */
    int found = -1;
    for (size_t a = i; a < j && found < 0; a++) {
      const CseOcc *cand = &c.occ[a];
      int ok = 1;
      for (size_t b = i; b < j; b++) {
        if (a == b) {
          continue;
        }
        const CseOcc *other = &c.occ[b];
        if (cand->block == other->block) {
          if (cand->pos >= other->pos) {
            ok = 0;
            break;
          }
        } else if (cand->global_ok) {
          if (!cse_dom_contains(dom, dom_words, cand->block,
                                other->block)) {
            ok = 0;
            break;
          }
        } else {
          ok = 0;
          break;
        }
      }
      if (ok) {
        found = (int)a;
      }
    }
    if (found >= 0) {
      groups[gi].leader_occ = found;
      leader_pos[c.occ[found].pos] = 1u;
    }
    gi++;
    i = j;
  }
  /* Build candidate replacement plans for every follower of a group whose
   * leader exists. Filtering for tree eligibility and overlaps happens after
   * picking a deterministic postorder (outermost expression first). */
  size_t max_plans = c.n_occ;
  CsePlan *plans = (CsePlan *)calloc(max_plans == 0u ? 1u : max_plans,
                                     sizeof(CsePlan));
  uint32_t *node_mark = NULL;
  uint32_t gen = 1;
  if (c.n_nodes > 0u) {
    node_mark = (uint32_t *)calloc(c.n_nodes, sizeof(uint32_t));
  }
  if (plans == NULL || (c.n_nodes > 0u && node_mark == NULL)) {
    free(node_mark);
    cse_plan_free(plans, 0);
    free(leader_pos);
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE plans");
    return -1;
  }
  size_t n_plans = 0;
  for (size_t g = 0; g < n_groups; g++) {
    if (groups[g].leader_occ < 0) {
      continue;
    }
    size_t leader_idx = (size_t)groups[g].leader_occ;
    for (size_t k = groups[g].start; k < groups[g].start + groups[g].count;
         k++) {
      if (k == leader_idx) {
        continue;
      }
      const CseOcc *o = &c.occ[k];
      CsePlan *p = &plans[n_plans];
      p->key = groups[g].key;
      p->pos = o->pos;
      p->eid = o->eid;
      p->node = o->node;
      p->global_ok = groups[g].global_ok;
      p->commutative_pair =
          o->swapped != c.occ[leader_idx].swapped &&
          cse_is_commutative_op(c.tab.items[o->eid].op,
                                c.tab.items[o->eid].type);
      p->leader_pos = c.occ[leader_idx].pos;
      n_plans++;
    }
  }
  qsort(plans, n_plans, sizeof(CsePlan), cse_plan_cmp_desc);
  unsigned char *claimed = (unsigned char *)calloc(n, 1u);
  if (claimed == NULL) {
    free(node_mark);
    cse_plan_free(plans, n_plans);
    free(leader_pos);
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE claims");
    return -1;
  }
  size_t accepted_count = 0;
  for (size_t pi = 0; pi < n_plans; pi++) {
    CsePlan *p = &plans[pi];
    gen++;
    if (gen == 0u) {
      memset(node_mark, 0, c.n_nodes * sizeof(uint32_t));
      gen = 1u;
    }
    size_t *pos = NULL;
    size_t npos = 0;
    if (!cse_tree_eligible(&c, p, node_mark, gen, &pos, &npos)) {
      continue;
    }
    int ok = 1;
    for (size_t k = 0; k < npos; k++) {
      if (pos[k] >= n || claimed[pos[k]] != 0u ||
          leader_pos[pos[k]] != 0u) {
        ok = 0;
        break;
      }
    }
    if (!ok) {
      free(pos);
      continue;
    }
    p->positions = pos;
    p->n_positions = npos;
    p->accepted = 1;
    accepted_count++;
    for (size_t k = 0; k < npos; k++) {
      claimed[pos[k]] = 1u;
    }
  }
  if (accepted_count == 0u) {
    free(claimed);
    free(node_mark);
    cse_plan_free(plans, n_plans);
    free(leader_pos);
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    return 0;
  }
  /* Mark groups active and allocate one temp local per active leader. */
  for (size_t g = 0; g < n_groups; g++) {
    groups[g].active = 0;
  }
  for (size_t pi = 0; pi < n_plans; pi++) {
    CsePlan *p = &plans[pi];
    if (!p->accepted) {
      continue;
    }
    for (size_t g = 0; g < n_groups; g++) {
      if (groups[g].key == p->key &&
          groups[g].leader_occ >= 0 &&
          c.occ[groups[g].leader_occ].pos == p->leader_pos) {
        groups[g].active = 1;
        break;
      }
    }
  }
  size_t n_temps = 0;
  for (size_t g = 0; g < n_groups; g++) {
    if (groups[g].active) {
      n_temps++;
    }
  }
  size_t new_nl = nl + n_temps;
  LangIrLocal *new_locals =
      (LangIrLocal *)realloc(fn->locals, new_nl * sizeof(LangIrLocal));
  if (new_locals == NULL) {
    free(claimed);
    free(node_mark);
    cse_plan_free(plans, n_plans);
    free(leader_pos);
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE locals");
    return -1;
  }
  fn->locals = new_locals;
  size_t next_local = nl;
  for (size_t g = 0; g < n_groups; g++) {
    if (!groups[g].active) {
      continue;
    }
    const CseOcc *lead = &c.occ[groups[g].leader_occ];
    uint32_t etype = cse_expr_result_type(c.tab.items[lead->eid].op,
                                          c.tab.items[lead->eid].type);
    char name[64];
    (void)snprintf(name, sizeof(name), "$cse%zu", next_local);
    char *nm = inline_strdup(name);
    if (nm == NULL) {
      fn->n_locals = nl; /* only prior temps are committed */
      free(claimed);
      free(node_mark);
      cse_plan_free(plans, n_plans);
      free(leader_pos);
      free(groups);
      free(dom);
      cse_ctx_free(&c);
      lang_ssa_cfg_free(&cfg);
      (void)lang_ir_issue_add(issues, "E0000",
                              fn->name != NULL ? fn->name : "?", SIZE_MAX,
                              "out of memory in optimizer CSE local name");
      return -1;
    }
    fn->locals[next_local].name = nm;
    fn->locals[next_local].type = etype;
    groups[g].temp_local = (int)next_local;
    next_local++;
    if (st != NULL) {
      st->cse_temporaries++;
    }
  }
  fn->n_locals = new_nl;
  int *replace_temp = (int *)malloc(n * sizeof(int));
  int *insert_temp = (int *)malloc(n * sizeof(int));
  unsigned char *nop_mark = (unsigned char *)calloc(n, 1u);
  if (replace_temp == NULL || insert_temp == NULL || nop_mark == NULL) {
    free(replace_temp);
    free(insert_temp);
    free(nop_mark);
    free(claimed);
    free(node_mark);
    cse_plan_free(plans, n_plans);
    free(leader_pos);
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE rewrite");
    return -1;
  }
  for (size_t i = 0; i < n; i++) {
    replace_temp[i] = -1;
    insert_temp[i] = -1;
  }
  for (size_t g = 0; g < n_groups; g++) {
    if (!groups[g].active) {
      continue;
    }
    size_t lp = c.occ[groups[g].leader_occ].pos;
    insert_temp[lp] = groups[g].temp_local;
  }
  for (size_t pi = 0; pi < n_plans; pi++) {
    CsePlan *p = &plans[pi];
    if (!p->accepted) {
      continue;
    }
    int temp = -1;
    for (size_t g = 0; g < n_groups; g++) {
      if (groups[g].active && groups[g].key == p->key &&
          c.occ[groups[g].leader_occ].pos == p->leader_pos) {
        temp = groups[g].temp_local;
        break;
      }
    }
    replace_temp[p->pos] = temp;
    for (size_t k = 0; k < p->n_positions; k++) {
      size_t q = p->positions[k];
      if (q != p->pos) {
        nop_mark[q] = 1u;
      }
    }
  }
  size_t n_skipped = 0;
  for (size_t i = 0; i < n; i++) {
    if (nop_mark[i]) {
      n_skipped++;
    }
  }
  size_t added = 2u * n_temps;
  if (n - n_skipped > SIZE_MAX - added) {
    free(replace_temp);
    free(insert_temp);
    free(nop_mark);
    free(claimed);
    free(node_mark);
    cse_plan_free(plans, n_plans);
    free(leader_pos);
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    return -1;
  }
  size_t new_n = (n - n_skipped) + added;
  LangIrInstr *ni = (LangIrInstr *)malloc(new_n * sizeof(LangIrInstr));
  if (ni == NULL) {
    free(replace_temp);
    free(insert_temp);
    free(nop_mark);
    free(claimed);
    free(node_mark);
    cse_plan_free(plans, n_plans);
    free(leader_pos);
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory in optimizer CSE instruction buffer");
    return -1;
  }
  size_t outn = 0;
  for (size_t i = 0; i < n; i++) {
    if (nop_mark[i]) {
      continue;
    }
    const LangIrInstr *orig = &fn->instrs[i];
    if (replace_temp[i] >= 0) {
      LangIrInstr repl;
      memset(&repl, 0, sizeof(repl));
      repl.op = LIR_LOAD_LOCAL;
      repl.type = cse_expr_result_type(orig->op, orig->type);
      repl.a = (uint32_t)replace_temp[i];
      repl.line = orig->line;
      repl.col = orig->col;
      ni[outn++] = repl;
    } else {
      ni[outn++] = *orig;
    }
    if (insert_temp[i] >= 0) {
      LangIrInstr dup;
      memset(&dup, 0, sizeof(dup));
      dup.op = LIR_DUP;
      dup.type = LANG_IR_NO_INDEX;
      dup.a = LANG_IR_NO_INDEX;
      dup.line = orig->line;
      dup.col = orig->col;
      ni[outn++] = dup;
      LangIrInstr store;
      memset(&store, 0, sizeof(store));
      store.op = LIR_STORE_LOCAL;
      store.type = cse_expr_result_type(orig->op, orig->type);
      store.a = (uint32_t)insert_temp[i];
      store.line = orig->line;
      store.col = orig->col;
      ni[outn++] = store;
    }
  }
  if (outn != new_n) {
    free(ni);
    free(replace_temp);
    free(insert_temp);
    free(nop_mark);
    free(claimed);
    free(node_mark);
    cse_plan_free(plans, n_plans);
    free(leader_pos);
    free(groups);
    free(dom);
    cse_ctx_free(&c);
    lang_ssa_cfg_free(&cfg);
    return -1;
  }
  free(fn->instrs);
  fn->instrs = ni;
  fn->n_instrs = new_n;
  if (st != NULL) {
    for (size_t pi = 0; pi < n_plans; pi++) {
      if (!plans[pi].accepted) {
        continue;
      }
      st->cse_expressions++;
      if (plans[pi].global_ok) {
        st->cse_global_reuses++;
      } else {
        st->cse_local_reuses++;
      }
      if (plans[pi].commutative_pair) {
        st->cse_commutative_reuses++;
      }
      if (c.tab.items[plans[pi].eid].op == LIR_LOAD_GLOBAL) {
        st->cse_global_load_reuses++;
      }
    }
  }
  *out_changed = 1;
  free(replace_temp);
  free(insert_temp);
  free(nop_mark);
  free(claimed);
  free(node_mark);
  cse_plan_free(plans, n_plans);
  free(leader_pos);
  free(groups);
  free(dom);
  cse_ctx_free(&c);
  lang_ssa_cfg_free(&cfg);
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Self tail-call elimination (-O2/-O3)                                   */
/* ---------------------------------------------------------------------- */

/* Stack net effect for a single instruction in a verified function. Returns
 * 0 on success, -1 for an opcode shape the tail-call checker does not know. */
static int opt_stack_effect(const LangIrInstr *in, int *out_pop,
                            int *out_push) {
  int pop = 0;
  int push = 0;
  switch (in->op) {
    case LIR_NOP:
    case LIR_LABEL:
    case LIR_JMP:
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
    case LIR_LADDR_LOCAL:
    case LIR_LADDR_GLOBAL:
      push = 1;
      break;
    case LIR_STORE_LOCAL:
    case LIR_STORE_GLOBAL:
    case LIR_POP:
    case LIR_BOX_FREE:
    case LIR_JZ:
    case LIR_JNZ:
      pop = 1;
      break;
    case LIR_DUP:
      push = 1;
      break;
    case LIR_ARRAY_NEW:
      pop = (int)in->a;
      push = 1;
      break;
    case LIR_ARRAY_GET:
    case LIR_STR_GET:
    case LIR_BOX_SET:
    case LIR_LARRAY_ADDR:
    case LIR_PTR_STORE:
    case LIR_VIEW_SET:
    case LIR_VIEW_INDEX_ADDR:
    case LIR_VIEW_INDEX_GET:
      pop = 2;
      push = 1;
      break;
    case LIR_ARRAY_SET:
    case LIR_VIEW_INDEX_SET:
      pop = 3;
      push = 1;
      break;
    case LIR_STR_LEN:
    case LIR_CAST:
    case LIR_NEG:
    case LIR_NOT:
    case LIR_BITNOT:
    case LIR_STRUCT_GET:
    case LIR_ENUM_TAG:
    case LIR_ENUM_PAYLOAD:
    case LIR_BOX_GET:
    case LIR_LFIELD_ADDR:
    case LIR_PTR_LOAD:
    case LIR_VIEW_NEW:
    case LIR_VIEW_GET:
    case LIR_VIEW_TARGET:
      pop = 1;
      push = 1;
      break;
    case LIR_BOX_NEW:
      pop = 1;
      push = 1;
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
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
      pop = 2;
      push = 1;
      break;
    case LIR_STRUCT_NEW:
      pop = (int)in->a;
      push = 1;
      break;
    case LIR_STRUCT_SET:
      pop = 2;
      push = 1;
      break;
    case LIR_ENUM_NEW:
      pop = (int)in->b;
      push = 1;
      break;
    case LIR_CALL:
      pop = (int)in->b;
      push = (in->type != LIR_T_VOID && in->type != LANG_IR_NO_INDEX) ? 1 : 0;
      break;
    case LIR_CALL_BUILTIN: {
      pop = (int)in->b;
      uint32_t rt = lang_ir_builtin_ret_type(in->a);
      push = rt != LIR_T_VOID ? 1 : 0;
      break;
    }
    case LIR_CALL_INDIRECT:
      pop = (int)in->b + 1;
      push = (in->type != LIR_T_VOID && in->type != LANG_IR_NO_INDEX) ? 1 : 0;
      break;
    case LIR_RET:
      pop = (in->type != LIR_T_VOID && in->type != LANG_IR_NO_INDEX) ? 1 : 0;
      break;
    default:
      return -1;
  }
  *out_pop = pop;
  *out_push = push;
  return 0;
}

static int self_tail_call_pass(const LangIrModule *mod, size_t fi,
                               LangIrFunction *fn, LangIrOptimizeStats *st) {
  size_t n = fn->n_instrs;
  if (fn->is_extern || n < 2u) {
    return 0;
  }
  unsigned char *call_pos = (unsigned char *)calloc(n, 1u);
  size_t *ret_pos = (size_t *)malloc(n * sizeof(size_t));
  unsigned char *skip = (unsigned char *)calloc(n, 1u);
  if (call_pos == NULL || ret_pos == NULL || skip == NULL) {
    free(call_pos);
    free(ret_pos);
    free(skip);
    return -1;
  }
  size_t n_candidates = 0;
  for (size_t i = 0; i + 1u < n; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op != LIR_CALL || in->a != (uint32_t)fi ||
        in->b != (uint32_t)fn->n_params || in->type != fn->ret_type) {
      continue;
    }
    size_t j = i + 1u;
    while (j < n && fn->instrs[j].op == LIR_NOP) {
      j++;
    }
    if (j >= n || fn->instrs[j].op != LIR_RET ||
        fn->instrs[j].type != fn->ret_type) {
      continue;
    }
    /* Only a pure NOP run may separate the call from its return. */
    int ok = 1;
    for (size_t k = i + 1u; k < j; k++) {
      if (fn->instrs[k].op != LIR_NOP) {
        ok = 0;
        break;
      }
    }
    if (!ok) {
      continue;
    }
    call_pos[i] = 1u;
    ret_pos[n_candidates] = j;
    n_candidates++;
    /* Mark the span [i, j] as replaced; later scanning skips it. */
    for (size_t k = i; k <= j; k++) {
      skip[k] = 1u;
    }
    i = j;
  }
  if (n_candidates == 0u) {
    free(call_pos);
    free(ret_pos);
    free(skip);
    return 0;
  }
  /* Verify every tail call occurs with exactly the argument stack above the
   * function's stack base so the loop header can be entered with depth 0. */
  LangSsaCfg cfg;
  LangIrIssueList tmp_issues;
  memset(&cfg, 0, sizeof(cfg));
  lang_ir_issues_init(&tmp_issues);
  if (lang_ssa_build_cfg(mod, fi, &cfg, &tmp_issues) != 0 ||
      lang_ssa_validate_cfg(mod, &cfg, &tmp_issues) != 0) {
    lang_ir_issues_free(&tmp_issues);
    lang_ssa_cfg_free(&cfg);
    free(call_pos);
    free(ret_pos);
    free(skip);
    return -1;
  }
  lang_ir_issues_free(&tmp_issues);
  int valid = 1;
  size_t scan_i = 0;
  for (size_t c = 0; c < n_candidates && valid; c++) {
    size_t ci = SIZE_MAX;
    for (size_t i = scan_i; i < n; i++) {
      if (call_pos[i]) {
        ci = i;
        break;
      }
    }
    if (ci == SIZE_MAX) {
      valid = 0;
      break;
    }
    size_t cj = ci + 1u;
    while (cj < n && fn->instrs[cj].op == LIR_NOP) {
      cj++;
    }
    if (cj != ret_pos[c]) {
      valid = 0;
      break;
    }
    scan_i = ret_pos[c] + 1u;
    uint32_t bid = UINT32_MAX;
    for (size_t b = 0; b < cfg.n_blocks; b++) {
      const LangSsaCfgBlock *blk = &cfg.blocks[b];
      if (blk->reachable && ci >= blk->start && ci < blk->end) {
        bid = (uint32_t)b;
        break;
      }
    }
    if (bid == UINT32_MAX) {
      valid = 0;
      break;
    }
    const LangSsaCfgBlock *blk = &cfg.blocks[bid];
    size_t depth = blk->entry_depth;
    for (size_t p = blk->start; p <= ci; p++) {
      const LangIrInstr *in = &fn->instrs[p];
      if (in->op == LIR_NOP || in->op == LIR_LABEL) {
        continue;
      }
      int pop = 0;
      int push = 0;
      if (opt_stack_effect(in, &pop, &push) != 0) {
        valid = 0;
        break;
      }
      if (p == ci) {
        if (depth != fn->n_params) {
          valid = 0;
        }
        break;
      }
      if ((size_t)pop > depth) {
        valid = 0;
        break;
      }
      depth = depth - (size_t)pop + (size_t)push;
    }
  }
  lang_ssa_cfg_free(&cfg);
  if (!valid) {
    free(call_pos);
    free(ret_pos);
    free(skip);
    return 0; /* not eligible; keep original recursion unchanged */
  }
  uint32_t loop_label = fn->n_labels;
  size_t n_params = fn->n_params;
  size_t added_label = 1u;
  size_t added_stores = 0u;
  size_t added_jumps = 0u;
  for (size_t i = 0; i < n; i++) {
    if (call_pos[i]) {
      added_stores += n_params;
      added_jumps += 1u;
    }
  }
  size_t removed = 0u;
  for (size_t i = 0; i < n; i++) {
    if (skip[i]) {
      removed++;
    }
  }
  if (n - removed > SIZE_MAX - added_label - added_stores - added_jumps) {
    free(call_pos);
    free(ret_pos);
    free(skip);
    return -1;
  }
  size_t new_n = n - removed + added_label + added_stores + added_jumps;
  LangIrInstr *ni = (LangIrInstr *)malloc(new_n * sizeof(LangIrInstr));
  if (ni == NULL) {
    free(call_pos);
    free(ret_pos);
    free(skip);
    return -1;
  }
  size_t outn = 0;
  LangIrInstr loop_lbl;
  memset(&loop_lbl, 0, sizeof(loop_lbl));
  loop_lbl.op = LIR_LABEL;
  loop_lbl.type = LANG_IR_NO_INDEX;
  loop_lbl.a = loop_label;
  ni[outn++] = loop_lbl;
  for (size_t i = 0; i < n; i++) {
    if (call_pos[i]) {
      const LangIrInstr *call = &fn->instrs[i];
      for (size_t k = n_params; k > 0u; k--) {
        LangIrInstr st_i;
        memset(&st_i, 0, sizeof(st_i));
        st_i.op = LIR_STORE_LOCAL;
        st_i.type = fn->param_types[k - 1u];
        st_i.a = (uint32_t)(k - 1u);
        st_i.line = call->line;
        st_i.col = call->col;
        ni[outn++] = st_i;
      }
      LangIrInstr jmp;
      memset(&jmp, 0, sizeof(jmp));
      jmp.op = LIR_JMP;
      jmp.type = LANG_IR_NO_INDEX;
      jmp.a = loop_label;
      jmp.line = call->line;
      jmp.col = call->col;
      ni[outn++] = jmp;
      continue;
    }
    if (skip[i]) {
      continue;
    }
    ni[outn++] = fn->instrs[i];
  }
  if (outn != new_n) {
    free(ni);
    free(call_pos);
    free(ret_pos);
    free(skip);
    return -1;
  }
  free(fn->instrs);
  fn->instrs = ni;
  fn->n_instrs = new_n;
  fn->n_labels++;
  if (st != NULL) {
    st->self_tail_calls += n_candidates;
  }
  free(call_pos);
  free(ret_pos);
  free(skip);
  return 1;
}

/* ---------------------------------------------------------------------- */
/* Direct/mutual tail-call trampoline (-O2/-O3)                           */
/* ---------------------------------------------------------------------- */

/* A direct tail call `CALL g(...); RET` between distinct functions is
 * lowered without adding a target-specific tail-call ABI. Each function that
 * participates in a tail-call edge keeps its original name and signature as a
 * wrapper. Its body moves to a new internal function that receives pointers
 * to a per-invocation state record (one local per field in the wrapper) and
 * returns an i32 status: 0 with the result stored in the state record, or 1
 * with a new target/arguments stored there. The wrapper loops calling the
 * selected internal function until one returns status 0. State lives in the
 * wrapper's stack frame, so recursion through normal calls is reentrant and
 * deep mutual tail recursion runs in constant stack space on every backend
 * that consumes the shared IR (the AST VM already executes source directly).
 *
 * Only sites whose CFG stack depth is exactly the callee argument count and
 * whose intervening instructions are all NOPs are candidates, matching the
 * self-tail pass. Defer/drop cleanup emitted before RET is therefore never
 * crossed, and argument evaluation order/traps stay at the original site. */

typedef struct TailSite {
  size_t call_pos;
  size_t ret_pos;
  uint32_t callee;
} TailSite;

typedef struct TailSiteList {
  TailSite *items;
  size_t count;
  size_t cap;
} TailSiteList;

typedef struct TailBuf {
  LangIrInstr *items;
  size_t count;
  size_t cap;
} TailBuf;

static int tail_buf_push(TailBuf *b, const LangIrInstr *in) {
  if (b->count == b->cap) {
    size_t nc = b->cap == 0u ? 64u : b->cap * 2u;
    if (nc > SIZE_MAX / sizeof(LangIrInstr)) {
      return -1;
    }
    LangIrInstr *grown =
        (LangIrInstr *)realloc(b->items, nc * sizeof(LangIrInstr));
    if (grown == NULL) {
      return -1;
    }
    b->items = grown;
    b->cap = nc;
  }
  b->items[b->count++] = *in;
  return 0;
}

static void tail_ins_init(LangIrInstr *in, LangIrOp op, uint32_t type,
                          uint32_t a, uint32_t b, uint32_t line,
                          uint32_t col) {
  memset(in, 0, sizeof(*in));
  in->op = op;
  in->type = type;
  in->a = a;
  in->b = b;
  in->line = line;
  in->col = col;
}

static int tail_site_list_push(TailSiteList *l, const TailSite *s) {
  if (l->count == l->cap) {
    size_t nc = l->cap == 0u ? 8u : l->cap * 2u;
    if (nc > SIZE_MAX / sizeof(TailSite)) {
      return -1;
    }
    TailSite *grown = (TailSite *)realloc(l->items, nc * sizeof(TailSite));
    if (grown == NULL) {
      return -1;
    }
    l->items = grown;
    l->cap = nc;
  }
  l->items[l->count++] = *s;
  return 0;
}

static size_t tail_find_site(const TailSiteList *l, size_t pos) {
  for (size_t i = 0; i < l->count; i++) {
    if (l->items[i].call_pos == pos) {
      return i;
    }
  }
  return SIZE_MAX;
}

static int tail_collect_sites(const LangIrModule *mod, size_t fi,
                              const LangIrFunction *fn,
                              TailSiteList *out) {
  memset(out, 0, sizeof(*out));
  size_t n = fn->n_instrs;
  if (fn->is_extern || n < 2u) {
    return 0;
  }
  unsigned char *call_pos = (unsigned char *)calloc(n, 1u);
  if (call_pos == NULL) {
    return -1;
  }
  for (size_t i = 0; i + 1u < n; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op != LIR_CALL) {
      continue;
    }
    if (in->a >= mod->n_funcs || in->a == (uint32_t)fi) {
      continue;
    }
    const LangIrFunction *callee = &mod->funcs[in->a];
    if (callee->is_extern) {
      continue;
    }
    if (in->type != callee->ret_type ||
        in->type != fn->ret_type ||
        in->b != (uint32_t)callee->n_params) {
      continue;
    }
    size_t j = i + 1u;
    while (j < n && fn->instrs[j].op == LIR_NOP) {
      j++;
    }
    if (j >= n || fn->instrs[j].op != LIR_RET ||
        fn->instrs[j].type != fn->ret_type) {
      continue;
    }
    call_pos[i] = 1u;
    TailSite site;
    site.call_pos = i;
    site.ret_pos = j;
    site.callee = in->a;
    if (tail_site_list_push(out, &site) != 0) {
      free(call_pos);
      free(out->items);
      memset(out, 0, sizeof(*out));
      return -1;
    }
    i = j;
  }
  if (out->count == 0u) {
    free(call_pos);
    return 0;
  }
  /* Validate stack depth at each call site with the shared CFG builder. */
  LangSsaCfg cfg;
  LangIrIssueList tmp;
  memset(&cfg, 0, sizeof(cfg));
  lang_ir_issues_init(&tmp);
  if (lang_ssa_build_cfg(mod, fi, &cfg, &tmp) != 0 ||
      lang_ssa_validate_cfg(mod, &cfg, &tmp) != 0) {
    lang_ir_issues_free(&tmp);
    lang_ssa_cfg_free(&cfg);
    free(call_pos);
    free(out->items);
    memset(out, 0, sizeof(*out));
    return -1;
  }
  lang_ir_issues_free(&tmp);
  size_t kept = 0;
  for (size_t s = 0; s < out->count; s++) {
    const TailSite *site = &out->items[s];
    const LangIrFunction *callee = &mod->funcs[site->callee];
    uint32_t bid = UINT32_MAX;
    for (size_t b = 0; b < cfg.n_blocks; b++) {
      const LangSsaCfgBlock *blk = &cfg.blocks[b];
      if (blk->reachable && site->call_pos >= blk->start &&
          site->call_pos < blk->end) {
        bid = (uint32_t)b;
        break;
      }
    }
    if (bid == UINT32_MAX) {
      continue;
    }
    const LangSsaCfgBlock *blk = &cfg.blocks[bid];
    size_t depth = blk->entry_depth;
    int ok = 1;
    for (size_t p = blk->start; p <= site->call_pos; p++) {
      const LangIrInstr *in = &fn->instrs[p];
      if (in->op == LIR_NOP || in->op == LIR_LABEL) {
        continue;
      }
      int pop = 0;
      int push = 0;
      if (opt_stack_effect(in, &pop, &push) != 0) {
        ok = 0;
        break;
      }
      if (p == site->call_pos) {
        if (depth != callee->n_params) {
          ok = 0;
        }
        break;
      }
      if ((size_t)pop > depth) {
        ok = 0;
        break;
      }
      depth = depth - (size_t)pop + (size_t)push;
    }
    if (ok) {
      out->items[kept++] = *site;
    }
  }
  out->count = kept;
  lang_ssa_cfg_free(&cfg);
  free(call_pos);
  if (kept == 0u) {
    free(out->items);
    memset(out, 0, sizeof(*out));
  }
  return 0;
}

/* Build one internal function body from original function `fi` in a group.
 * `field_base` gives the state field offset for each member's parameter list;
 * `group_pos` maps original function index to dense trampoline target id;
 * `internal_idx` maps original function index to the appended function index.
 * Returns 0 on success, -1 on allocation failure. */
static int tail_build_internal(const LangIrModule *mod, size_t fi,
                               const TailSiteList *sites,
                               const size_t *field_base,
                               const size_t *group_pos, size_t n_fields,
                               size_t result_field, LangIrFunction *out) {
  const LangIrFunction *fn = &mod->funcs[fi];
  size_t g = group_pos[fi];
  size_t old_nl = fn->n_locals;
  size_t n_sites = sites->count;
  size_t n_arg_temps = 0;
  for (size_t s = 0; s < n_sites; s++) {
    n_arg_temps += mod->funcs[sites->items[s].callee].n_params;
  }
  size_t has_ret = fn->ret_type != LIR_T_VOID ? 1u : 0u;
  if (n_fields > SIZE_MAX - old_nl || n_fields + old_nl > SIZE_MAX - n_arg_temps ||
      n_fields + old_nl + n_arg_temps > SIZE_MAX - has_ret) {
    return -1;
  }
  size_t n_locals = n_fields + old_nl + n_arg_temps + has_ret;
  LangIrFunction tmp;
  memset(&tmp, 0, sizeof(tmp));
  tmp.is_extern = 0;
  tmp.ret_type = LIR_T_I32;
  tmp.decl_line = fn->decl_line;
  tmp.n_params = n_fields;
  tmp.n_labels = fn->n_labels;
  char namebuf[96];
  (void)snprintf(namebuf, sizeof(namebuf), "$tail$%zu", fi);
  tmp.name = inline_strdup(namebuf);
  tmp.param_types =
      (uint32_t *)malloc((n_fields == 0u ? 1u : n_fields) * sizeof(uint32_t));
  tmp.locals =
      (LangIrLocal *)malloc((n_locals == 0u ? 1u : n_locals) * sizeof(LangIrLocal));
  if (tmp.name == NULL || tmp.param_types == NULL || tmp.locals == NULL) {
    free(tmp.name);
    free(tmp.param_types);
    free(tmp.locals);
    return -1;
  }
  for (size_t k = 0; k < n_fields; k++) {
    tmp.param_types[k] = LIR_T_I64;
    char lb[48];
    (void)snprintf(lb, sizeof(lb), "$tail_p%zu", k);
    tmp.locals[k].name = inline_strdup(lb);
    tmp.locals[k].type = LIR_T_I64;
    if (tmp.locals[k].name == NULL) {
      for (size_t j = 0; j < k; j++) {
        free(tmp.locals[j].name);
      }
      free(tmp.name);
      free(tmp.param_types);
      free(tmp.locals);
      return -1;
    }
  }
  for (size_t l = 0; l < old_nl; l++) {
    tmp.locals[n_fields + l].name = inline_strdup(fn->locals[l].name);
    tmp.locals[n_fields + l].type = fn->locals[l].type;
    if (tmp.locals[n_fields + l].name == NULL) {
      for (size_t j = 0; j < n_fields + l; j++) {
        free(tmp.locals[j].name);
      }
      free(tmp.name);
      free(tmp.param_types);
      free(tmp.locals);
      return -1;
    }
  }
  size_t temp_cursor = n_fields + old_nl;
  size_t *site_temp = (size_t *)malloc((n_sites == 0u ? 1u : n_sites) *
                                       sizeof(size_t));
  if (site_temp == NULL) {
    for (size_t j = 0; j < n_fields + old_nl; j++) {
      free(tmp.locals[j].name);
    }
    free(tmp.name);
    free(tmp.param_types);
    free(tmp.locals);
    return -1;
  }
  for (size_t s = 0; s < n_sites; s++) {
    site_temp[s] = temp_cursor;
    const LangIrFunction *callee = &mod->funcs[sites->items[s].callee];
    for (size_t k = 0; k < callee->n_params; k++) {
      char lb[64];
      (void)snprintf(lb, sizeof(lb), "$tail_a%zu_%zu", s, k);
      tmp.locals[temp_cursor].name = inline_strdup(lb);
      tmp.locals[temp_cursor].type = callee->param_types[k];
      if (tmp.locals[temp_cursor].name == NULL) {
        for (size_t j = 0; j < temp_cursor; j++) {
          free(tmp.locals[j].name);
        }
        free(site_temp);
        free(tmp.name);
        free(tmp.param_types);
        free(tmp.locals);
        return -1;
      }
      temp_cursor++;
    }
  }
  size_t ret_temp = SIZE_MAX;
  if (has_ret) {
    ret_temp = temp_cursor++;
    tmp.locals[ret_temp].name = inline_strdup("$tail_r");
    tmp.locals[ret_temp].type = fn->ret_type;
    if (tmp.locals[ret_temp].name == NULL) {
      for (size_t j = 0; j < ret_temp; j++) {
        free(tmp.locals[j].name);
      }
      free(site_temp);
      free(tmp.name);
      free(tmp.param_types);
      free(tmp.locals);
      return -1;
    }
  }
  tmp.n_locals = n_locals;

  TailBuf buf;
  memset(&buf, 0, sizeof(buf));
  int oom = 0;
  LangIrInstr ins;
  /* Load this function's parameters out of the state record. */
  for (size_t p = 0; p < fn->n_params && !oom; p++) {
    size_t field = field_base[g] + p;
    tail_ins_init(&ins, LIR_LOAD_LOCAL, LIR_T_I64, (uint32_t)field,
                  LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
    if (oom) {
      break;
    }
    tail_ins_init(&ins, LIR_PTR_LOAD, fn->param_types[p], LANG_IR_NO_INDEX,
                  LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
    if (oom) {
      break;
    }
    tail_ins_init(&ins, LIR_STORE_LOCAL, fn->param_types[p],
                  (uint32_t)(n_fields + p), LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
  }
  for (size_t i = 0; i < fn->n_instrs && !oom;) {
    const LangIrInstr *orig = &fn->instrs[i];
    size_t si = orig->op == LIR_CALL ? tail_find_site(sites, i) : SIZE_MAX;
    if (si != SIZE_MAX) {
      const TailSite *site = &sites->items[si];
      const LangIrFunction *callee = &mod->funcs[site->callee];
      size_t cg = group_pos[site->callee];
      size_t nargs = callee->n_params;
      for (size_t k = nargs; k > 0; k--) {
        tail_ins_init(&ins, LIR_STORE_LOCAL, callee->param_types[k - 1u],
                      (uint32_t)(site_temp[si] + k - 1u), LANG_IR_NO_INDEX,
                      orig->line, orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
        if (oom) {
          break;
        }
      }
      if (!oom) {
        tail_ins_init(&ins, LIR_LOAD_LOCAL, LIR_T_I64, 0u, LANG_IR_NO_INDEX,
                      orig->line, orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
      }
      if (!oom) {
        tail_ins_init(&ins, LIR_PUSH_I32, LIR_T_I32, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, orig->line, orig->col);
        ins.i64 = (int64_t)cg;
        oom = tail_buf_push(&buf, &ins) != 0;
      }
      if (!oom) {
        tail_ins_init(&ins, LIR_PTR_STORE, LIR_T_I32, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, orig->line, orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
      }
      if (!oom) {
        tail_ins_init(&ins, LIR_POP, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, orig->line, orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
      }
      for (size_t k = 0; k < nargs && !oom; k++) {
        size_t field = field_base[cg] + k;
        tail_ins_init(&ins, LIR_LOAD_LOCAL, LIR_T_I64, (uint32_t)field,
                      LANG_IR_NO_INDEX, orig->line, orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
        if (oom) {
          break;
        }
        tail_ins_init(&ins, LIR_LOAD_LOCAL, callee->param_types[k],
                      (uint32_t)(site_temp[si] + k), LANG_IR_NO_INDEX,
                      orig->line, orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
        if (oom) {
          break;
        }
        tail_ins_init(&ins, LIR_PTR_STORE, callee->param_types[k],
                      LANG_IR_NO_INDEX, LANG_IR_NO_INDEX, orig->line,
                      orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
        if (oom) {
          break;
        }
        tail_ins_init(&ins, LIR_POP, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, orig->line, orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
      }
      if (!oom) {
        tail_ins_init(&ins, LIR_PUSH_I32, LIR_T_I32, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, orig->line, orig->col);
        ins.i64 = 1;
        oom = tail_buf_push(&buf, &ins) != 0;
      }
      if (!oom) {
        tail_ins_init(&ins, LIR_RET, LIR_T_I32, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, orig->line, orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
      }
      i = site->ret_pos + 1u;
      continue;
    }
    if (orig->op == LIR_RET) {
      if (fn->ret_type == LIR_T_VOID) {
        tail_ins_init(&ins, LIR_PUSH_I32, LIR_T_I32, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, orig->line, orig->col);
        ins.i64 = 0;
        oom = tail_buf_push(&buf, &ins) != 0;
        if (!oom) {
          tail_ins_init(&ins, LIR_RET, LIR_T_I32, LANG_IR_NO_INDEX,
                        LANG_IR_NO_INDEX, orig->line, orig->col);
          oom = tail_buf_push(&buf, &ins) != 0;
        }
      } else {
        tail_ins_init(&ins, LIR_STORE_LOCAL, fn->ret_type,
                      (uint32_t)ret_temp, LANG_IR_NO_INDEX, orig->line,
                      orig->col);
        oom = tail_buf_push(&buf, &ins) != 0;
        if (!oom) {
          tail_ins_init(&ins, LIR_LOAD_LOCAL, LIR_T_I64,
                        (uint32_t)result_field, LANG_IR_NO_INDEX, orig->line,
                        orig->col);
          oom = tail_buf_push(&buf, &ins) != 0;
        }
        if (!oom) {
          tail_ins_init(&ins, LIR_LOAD_LOCAL, fn->ret_type,
                        (uint32_t)ret_temp, LANG_IR_NO_INDEX, orig->line,
                        orig->col);
          oom = tail_buf_push(&buf, &ins) != 0;
        }
        if (!oom) {
          tail_ins_init(&ins, LIR_PTR_STORE, fn->ret_type, LANG_IR_NO_INDEX,
                        LANG_IR_NO_INDEX, orig->line, orig->col);
          oom = tail_buf_push(&buf, &ins) != 0;
        }
        if (!oom) {
          tail_ins_init(&ins, LIR_POP, LANG_IR_NO_INDEX, LANG_IR_NO_INDEX,
                        LANG_IR_NO_INDEX, orig->line, orig->col);
          oom = tail_buf_push(&buf, &ins) != 0;
        }
        if (!oom) {
          tail_ins_init(&ins, LIR_PUSH_I32, LIR_T_I32, LANG_IR_NO_INDEX,
                        LANG_IR_NO_INDEX, orig->line, orig->col);
          ins.i64 = 0;
          oom = tail_buf_push(&buf, &ins) != 0;
        }
        if (!oom) {
          tail_ins_init(&ins, LIR_RET, LIR_T_I32, LANG_IR_NO_INDEX,
                        LANG_IR_NO_INDEX, orig->line, orig->col);
          oom = tail_buf_push(&buf, &ins) != 0;
        }
      }
      i++;
      continue;
    }
    LangIrInstr copy = *orig;
    if (copy.op == LIR_LOAD_LOCAL || copy.op == LIR_STORE_LOCAL ||
        copy.op == LIR_LADDR_LOCAL) {
      copy.a = (uint32_t)(n_fields + copy.a);
    }
    oom = tail_buf_push(&buf, &copy) != 0;
    i++;
  }
  free(site_temp);
  if (oom || buf.count == 0u) {
    free(buf.items);
    for (size_t j = 0; j < n_locals; j++) {
      free(tmp.locals[j].name);
    }
    free(tmp.name);
    free(tmp.param_types);
    free(tmp.locals);
    return -1;
  }
  tmp.instrs = buf.items;
  tmp.n_instrs = buf.count;
  *out = tmp;
  return 0;
}

static int tail_build_wrapper(const LangIrModule *mod, size_t fi,
                              const size_t *members, size_t n_members,
                              const size_t *field_base, size_t n_fields,
                              const size_t *group_pos,
                              const size_t *internal_idx,
                              size_t result_field, LangIrFunction *out) {
  const LangIrFunction *fn = &mod->funcs[fi];
  size_t g = group_pos[fi];
  size_t state_base = fn->n_params;
  if (state_base > SIZE_MAX - n_fields) {
    return -1;
  }
  size_t n_locals = state_base + n_fields;
  LangIrFunction tmp;
  memset(&tmp, 0, sizeof(tmp));
  tmp.is_extern = 0;
  tmp.ret_type = fn->ret_type;
  tmp.decl_line = fn->decl_line;
  tmp.n_params = fn->n_params;
  tmp.name = inline_strdup(fn->name);
  tmp.param_types =
      (uint32_t *)malloc((fn->n_params == 0u ? 1u : fn->n_params) *
                         sizeof(uint32_t));
  tmp.locals =
      (LangIrLocal *)malloc((n_locals == 0u ? 1u : n_locals) * sizeof(LangIrLocal));
  if (tmp.name == NULL || tmp.param_types == NULL || tmp.locals == NULL) {
    free(tmp.name);
    free(tmp.param_types);
    free(tmp.locals);
    return -1;
  }
  for (size_t p = 0; p < fn->n_params; p++) {
    tmp.param_types[p] = fn->param_types[p];
    tmp.locals[p].name = inline_strdup(fn->locals[p].name);
    tmp.locals[p].type = fn->param_types[p];
    if (tmp.locals[p].name == NULL) {
      for (size_t j = 0; j < p; j++) {
        free(tmp.locals[j].name);
      }
      free(tmp.name);
      free(tmp.param_types);
      free(tmp.locals);
      return -1;
    }
  }
  for (size_t k = 0; k < n_fields; k++) {
    uint32_t ft = LIR_T_I64;
    if (k == 0u) {
      ft = LIR_T_I32;
    } else if (k == result_field) {
      ft = fn->ret_type;
    } else {
      size_t pos = 1u;
      for (size_t h = 0; h < n_members; h++) {
        const LangIrFunction *mf = &mod->funcs[members[h]];
        if (k >= pos && k < pos + mf->n_params) {
          ft = mf->param_types[k - pos];
          break;
        }
        pos += mf->n_params;
      }
    }
    char lb[48];
    (void)snprintf(lb, sizeof(lb), "$tail_s%zu", k);
    tmp.locals[state_base + k].name = inline_strdup(lb);
    tmp.locals[state_base + k].type = ft;
    if (tmp.locals[state_base + k].name == NULL) {
      for (size_t j = 0; j < state_base + k; j++) {
        free(tmp.locals[j].name);
      }
      free(tmp.name);
      free(tmp.param_types);
      free(tmp.locals);
      return -1;
    }
  }
  tmp.n_locals = n_locals;
  tmp.n_labels = (uint32_t)(n_members + 1u);
  TailBuf buf;
  memset(&buf, 0, sizeof(buf));
  int oom = 0;
  LangIrInstr ins;
  /* Copy original parameters into this member's state fields. */
  for (size_t p = 0; p < fn->n_params && !oom; p++) {
    size_t field = field_base[g] + p;
    tail_ins_init(&ins, LIR_LOAD_LOCAL, fn->param_types[p], (uint32_t)p,
                  LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
    if (oom) {
      break;
    }
    tail_ins_init(&ins, LIR_STORE_LOCAL, fn->param_types[p],
                  (uint32_t)(state_base + field), LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
  }
  if (!oom) {
    tail_ins_init(&ins, LIR_PUSH_I32, LIR_T_I32, LANG_IR_NO_INDEX,
                  LANG_IR_NO_INDEX, 0, 0);
    ins.i64 = (int64_t)g;
    oom = tail_buf_push(&buf, &ins) != 0;
  }
  if (!oom) {
    tail_ins_init(&ins, LIR_STORE_LOCAL, LIR_T_I32, (uint32_t)state_base,
                  LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
  }
  if (!oom) {
    tail_ins_init(&ins, LIR_LABEL, LANG_IR_NO_INDEX, 0u, LANG_IR_NO_INDEX, 0,
                  0);
    oom = tail_buf_push(&buf, &ins) != 0;
  }
  uint32_t loop_label = 0u;
  uint32_t done_label = (uint32_t)n_members;
  for (size_t h = 0; h < n_members && !oom; h++) {
    if (h + 1u < n_members) {
      tail_ins_init(&ins, LIR_LOAD_LOCAL, LIR_T_I32, (uint32_t)state_base,
                    LANG_IR_NO_INDEX, 0, 0);
      oom = tail_buf_push(&buf, &ins) != 0;
      if (oom) {
        break;
      }
      tail_ins_init(&ins, LIR_PUSH_I32, LIR_T_I32, LANG_IR_NO_INDEX,
                    LANG_IR_NO_INDEX, 0, 0);
      ins.i64 = (int64_t)h;
      oom = tail_buf_push(&buf, &ins) != 0;
      if (oom) {
        break;
      }
      tail_ins_init(&ins, LIR_EQ, LIR_T_I32, LANG_IR_NO_INDEX,
                    LANG_IR_NO_INDEX, 0, 0);
      oom = tail_buf_push(&buf, &ins) != 0;
      if (oom) {
        break;
      }
      tail_ins_init(&ins, LIR_JZ, LANG_IR_NO_INDEX,
                    (uint32_t)(1u + h), LANG_IR_NO_INDEX, 0, 0);
      oom = tail_buf_push(&buf, &ins) != 0;
      if (oom) {
        break;
      }
    }
    for (size_t k = 0; k < n_fields; k++) {
      tail_ins_init(&ins, LIR_LADDR_LOCAL, LIR_T_I64,
                    (uint32_t)(state_base + k), LANG_IR_NO_INDEX, 0, 0);
      oom = tail_buf_push(&buf, &ins) != 0;
      if (oom) {
        break;
      }
    }
    if (oom) {
      break;
    }
    tail_ins_init(&ins, LIR_CALL, LIR_T_I32,
                  (uint32_t)internal_idx[members[h]], (uint32_t)n_fields, 0,
                  0);
    oom = tail_buf_push(&buf, &ins) != 0;
    if (oom) {
      break;
    }
    tail_ins_init(&ins, LIR_PUSH_I32, LIR_T_I32, LANG_IR_NO_INDEX,
                  LANG_IR_NO_INDEX, 0, 0);
    ins.i64 = 0;
    oom = tail_buf_push(&buf, &ins) != 0;
    if (oom) {
      break;
    }
    tail_ins_init(&ins, LIR_EQ, LIR_T_I32, LANG_IR_NO_INDEX,
                  LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
    if (oom) {
      break;
    }
    tail_ins_init(&ins, LIR_JNZ, LANG_IR_NO_INDEX, done_label,
                  LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
    if (oom) {
      break;
    }
    tail_ins_init(&ins, LIR_JMP, LANG_IR_NO_INDEX, loop_label,
                  LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
    if (oom) {
      break;
    }
    if (h + 1u < n_members) {
      tail_ins_init(&ins, LIR_LABEL, LANG_IR_NO_INDEX, (uint32_t)(1u + h),
                    LANG_IR_NO_INDEX, 0, 0);
      oom = tail_buf_push(&buf, &ins) != 0;
    }
  }
  if (!oom) {
    tail_ins_init(&ins, LIR_LABEL, LANG_IR_NO_INDEX, done_label,
                  LANG_IR_NO_INDEX, 0, 0);
    oom = tail_buf_push(&buf, &ins) != 0;
  }
  if (!oom) {
    if (fn->ret_type == LIR_T_VOID) {
      tail_ins_init(&ins, LIR_RET, LIR_T_VOID, LANG_IR_NO_INDEX,
                    LANG_IR_NO_INDEX, 0, 0);
      oom = tail_buf_push(&buf, &ins) != 0;
    } else {
      tail_ins_init(&ins, LIR_LADDR_LOCAL, LIR_T_I64,
                    (uint32_t)(state_base + result_field), LANG_IR_NO_INDEX,
                    0, 0);
      oom = tail_buf_push(&buf, &ins) != 0;
      if (!oom) {
        tail_ins_init(&ins, LIR_PTR_LOAD, fn->ret_type, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, 0, 0);
        oom = tail_buf_push(&buf, &ins) != 0;
      }
      if (!oom) {
        tail_ins_init(&ins, LIR_RET, fn->ret_type, LANG_IR_NO_INDEX,
                      LANG_IR_NO_INDEX, 0, 0);
        oom = tail_buf_push(&buf, &ins) != 0;
      }
    }
  }
  if (oom || buf.count == 0u) {
    free(buf.items);
    for (size_t j = 0; j < n_locals; j++) {
      free(tmp.locals[j].name);
    }
    free(tmp.name);
    free(tmp.param_types);
    free(tmp.locals);
    return -1;
  }
  tmp.instrs = buf.items;
  tmp.n_instrs = buf.count;
  *out = tmp;
  return 0;
}

static void tail_function_free_fields(LangIrFunction *fn) {
  free(fn->name);
  free(fn->param_types);
  for (size_t i = 0; i < fn->n_locals; i++) {
    free(fn->locals[i].name);
  }
  free(fn->locals);
  free(fn->instrs);
  memset(fn, 0, sizeof(*fn));
}

static size_t tail_uf_find(size_t *parent, size_t x) {
  while (parent[x] != x) {
    parent[x] = parent[parent[x]];
    x = parent[x];
  }
  return x;
}

static void tail_uf_union(size_t *parent, size_t a, size_t b) {
  size_t ra = tail_uf_find(parent, a);
  size_t rb = tail_uf_find(parent, b);
  if (ra == rb) {
    return;
  }
  if (ra < rb) {
    parent[rb] = ra;
  } else {
    parent[ra] = rb;
  }
}

/* Direct/mutual tail-call transformation driver. */
static int tail_call_pass(LangIrModule *mod, LangIrOptimizeStats *st) {
  size_t n0 = mod->n_funcs;
  if (n0 < 2u) {
    return 0;
  }
  TailSiteList *sites = (TailSiteList *)calloc(n0, sizeof(TailSiteList));
  size_t *parent = (size_t *)malloc(n0 * sizeof(size_t));
  unsigned char *incident = (unsigned char *)calloc(n0, 1u);
  size_t *root_gid = (size_t *)malloc(n0 * sizeof(size_t));
  size_t *group_of = (size_t *)malloc(n0 * sizeof(size_t));
  size_t *group_pos = (size_t *)malloc(n0 * sizeof(size_t));
  size_t *internal_idx = (size_t *)malloc(n0 * sizeof(size_t));
  if (sites == NULL || parent == NULL || incident == NULL ||
      root_gid == NULL || group_of == NULL || group_pos == NULL ||
      internal_idx == NULL) {
    free(sites);
    free(parent);
    free(incident);
    free(root_gid);
    free(group_of);
    free(group_pos);
    free(internal_idx);
    return -1;
  }
  for (size_t i = 0; i < n0; i++) {
    parent[i] = i;
    root_gid[i] = SIZE_MAX;
    group_of[i] = SIZE_MAX;
    group_pos[i] = SIZE_MAX;
    internal_idx[i] = SIZE_MAX;
  }
  int rc = 0;
  size_t total_sites = 0;
  for (size_t fi = 0; fi < n0; fi++) {
    if (tail_collect_sites(mod, fi, &mod->funcs[fi], &sites[fi]) != 0) {
      rc = -1;
      break;
    }
    for (size_t s = 0; s < sites[fi].count; s++) {
      uint32_t callee = sites[fi].items[s].callee;
      tail_uf_union(parent, fi, (size_t)callee);
      incident[fi] = 1u;
      incident[callee] = 1u;
      total_sites++;
    }
  }
  if (rc != 0 || total_sites == 0u) {
    for (size_t fi = 0; fi < n0; fi++) {
      free(sites[fi].items);
    }
    free(sites);
    free(parent);
    free(incident);
    free(root_gid);
    free(group_of);
    free(group_pos);
    free(internal_idx);
    return rc;
  }
  size_t n_groups = 0;
  size_t total_active = 0;
  for (size_t fi = 0; fi < n0; fi++) {
    if (!incident[fi]) {
      continue;
    }
    size_t r = tail_uf_find(parent, fi);
    if (root_gid[r] == SIZE_MAX) {
      root_gid[r] = n_groups++;
    }
    group_of[fi] = root_gid[r];
    total_active++;
  }
  size_t *group_count = (size_t *)calloc(n_groups, sizeof(size_t));
  size_t *group_off = (size_t *)malloc(n_groups * sizeof(size_t));
  size_t *members = (size_t *)malloc(total_active * sizeof(size_t));
  if (group_count == NULL || group_off == NULL || members == NULL) {
    for (size_t fi = 0; fi < n0; fi++) {
      free(sites[fi].items);
    }
    free(sites);
    free(parent);
    free(incident);
    free(root_gid);
    free(group_of);
    free(group_pos);
    free(internal_idx);
    free(group_count);
    free(group_off);
    free(members);
    return -1;
  }
  for (size_t fi = 0; fi < n0; fi++) {
    if (incident[fi]) {
      group_count[group_of[fi]]++;
    }
  }
  size_t off = 0;
  for (size_t g = 0; g < n_groups; g++) {
    group_off[g] = off;
    off += group_count[g];
  }
  size_t *fill = (size_t *)calloc(n_groups, sizeof(size_t));
  if (fill == NULL) {
    for (size_t fi = 0; fi < n0; fi++) {
      free(sites[fi].items);
    }
    free(sites);
    free(parent);
    free(incident);
    free(root_gid);
    free(group_of);
    free(group_pos);
    free(internal_idx);
    free(group_count);
    free(group_off);
    free(members);
    return -1;
  }
  size_t next_internal = n0;
  for (size_t fi = 0; fi < n0; fi++) {
    if (!incident[fi]) {
      continue;
    }
    size_t g = group_of[fi];
    size_t pos = group_off[g] + fill[g]++;
    members[pos] = fi;
    group_pos[fi] = fill[g] - 1u;
    internal_idx[fi] = next_internal++;
  }
  free(fill);

  LangIrFunction *internals =
      (LangIrFunction *)calloc(total_active, sizeof(LangIrFunction));
  LangIrFunction *wrappers =
      (LangIrFunction *)calloc(n0, sizeof(LangIrFunction));
  unsigned char *wrapper_ready = (unsigned char *)calloc(n0, 1u);
  if (internals == NULL || wrappers == NULL || wrapper_ready == NULL) {
    for (size_t fi = 0; fi < n0; fi++) {
      free(sites[fi].items);
    }
    free(sites);
    free(parent);
    free(incident);
    free(root_gid);
    free(group_of);
    free(group_pos);
    free(internal_idx);
    free(group_count);
    free(group_off);
    free(members);
    free(internals);
    free(wrappers);
    free(wrapper_ready);
    return -1;
  }
  int built = 0;
  for (size_t g = 0; g < n_groups && built == 0; g++) {
    size_t n_members = group_count[g];
    size_t first = members[group_off[g]];
    uint32_t ret_type = mod->funcs[first].ret_type;
    size_t *field_base = (size_t *)malloc(n_members * sizeof(size_t));
    if (field_base == NULL) {
      built = -1;
      break;
    }
    size_t n_fields = 1u;
    for (size_t h = 0; h < n_members; h++) {
      const LangIrFunction *mf = &mod->funcs[members[group_off[g] + h]];
      if (mf->ret_type != ret_type) {
        built = -1;
        break;
      }
      field_base[h] = n_fields;
      if (mf->n_params > SIZE_MAX - n_fields) {
        built = -1;
        break;
      }
      n_fields += mf->n_params;
    }
    size_t result_field = SIZE_MAX;
    if (built == 0 && ret_type != LIR_T_VOID) {
      result_field = n_fields;
      if (n_fields == SIZE_MAX) {
        built = -1;
      } else {
        n_fields++;
      }
    }
    for (size_t h = 0; h < n_members && built == 0; h++) {
      size_t fi = members[group_off[g] + h];
      size_t ord = internal_idx[fi] - n0;
      if (tail_build_internal(mod, fi, &sites[fi], field_base, group_pos,
                              n_fields, result_field, &internals[ord]) != 0) {
        built = -1;
        break;
      }
      if (tail_build_wrapper(mod, fi, &members[group_off[g]], n_members,
                             field_base, n_fields, group_pos, internal_idx,
                             result_field, &wrappers[fi]) != 0) {
        tail_function_free_fields(&internals[ord]);
        built = -1;
        break;
      }
      wrapper_ready[fi] = 1u;
    }
    free(field_base);
  }
  if (built != 0) {
    for (size_t ord = 0; ord < total_active; ord++) {
      if (internals[ord].name != NULL) {
        tail_function_free_fields(&internals[ord]);
      }
    }
    for (size_t fi = 0; fi < n0; fi++) {
      if (wrapper_ready[fi]) {
        tail_function_free_fields(&wrappers[fi]);
      }
    }
    for (size_t fi = 0; fi < n0; fi++) {
      free(sites[fi].items);
    }
    free(sites);
    free(parent);
    free(incident);
    free(root_gid);
    free(group_of);
    free(group_pos);
    free(internal_idx);
    free(group_count);
    free(group_off);
    free(members);
    free(internals);
    free(wrappers);
    free(wrapper_ready);
    return -1;
  }
  /* Append internals, then install wrappers in the original slots. */
  size_t need = n0 + total_active;
  if (need > mod->cap_funcs) {
    size_t nc = mod->cap_funcs == 0u ? 16u : mod->cap_funcs;
    while (nc < need) {
      if (nc > SIZE_MAX / 2u) {
        nc = need;
        break;
      }
      nc *= 2u;
    }
    if (nc < need || nc > SIZE_MAX / sizeof(LangIrFunction)) {
      for (size_t ord = 0; ord < total_active; ord++) {
        tail_function_free_fields(&internals[ord]);
      }
      for (size_t fi = 0; fi < n0; fi++) {
        if (wrapper_ready[fi]) {
          tail_function_free_fields(&wrappers[fi]);
        }
      }
      for (size_t fi = 0; fi < n0; fi++) {
        free(sites[fi].items);
      }
      free(sites);
      free(parent);
      free(incident);
      free(root_gid);
      free(group_of);
      free(group_pos);
      free(internal_idx);
      free(group_count);
      free(group_off);
      free(members);
      free(internals);
      free(wrappers);
      free(wrapper_ready);
      return -1;
    }
    LangIrFunction *grown =
        (LangIrFunction *)realloc(mod->funcs, nc * sizeof(LangIrFunction));
    if (grown == NULL) {
      for (size_t ord = 0; ord < total_active; ord++) {
        tail_function_free_fields(&internals[ord]);
      }
      for (size_t fi = 0; fi < n0; fi++) {
        if (wrapper_ready[fi]) {
          tail_function_free_fields(&wrappers[fi]);
        }
      }
      for (size_t fi = 0; fi < n0; fi++) {
        free(sites[fi].items);
      }
      free(sites);
      free(parent);
      free(incident);
      free(root_gid);
      free(group_of);
      free(group_pos);
      free(internal_idx);
      free(group_count);
      free(group_off);
      free(members);
      free(internals);
      free(wrappers);
      free(wrapper_ready);
      return -1;
    }
    mod->funcs = grown;
    mod->cap_funcs = nc;
  }
  for (size_t ord = 0; ord < total_active; ord++) {
    mod->funcs[n0 + ord] = internals[ord];
  }
  mod->n_funcs = need;
  for (size_t fi = 0; fi < n0; fi++) {
    if (!wrapper_ready[fi]) {
      continue;
    }
    tail_function_free_fields(&mod->funcs[fi]);
    mod->funcs[fi] = wrappers[fi];
  }
  if (st != NULL) {
    st->tail_calls_lowered += total_sites;
    st->tail_trampoline_groups += n_groups;
    st->tail_internal_functions += total_active;
  }
  for (size_t fi = 0; fi < n0; fi++) {
    free(sites[fi].items);
  }
  free(sites);
  free(parent);
  free(incident);
  free(root_gid);
  free(group_of);
  free(group_pos);
  free(internal_idx);
  free(group_count);
  free(group_off);
  free(members);
  free(internals);
  free(wrappers);
  free(wrapper_ready);
  return 1;
}

/* ---------------------------------------------------------------------- */
/* Pass 2: dead pure-instruction elimination                              */
/* ---------------------------------------------------------------------- */

static int set_nop(LangIrInstr *in) {
  memset(in, 0, sizeof(*in));
  in->op = LIR_NOP;
  in->type = LANG_IR_NO_INDEX;
  in->a = LANG_IR_NO_INDEX;
  return 1;
}

/* Lower an instruction to a stack-balanced POP, preserving source position. */
static void set_pop(LangIrInstr *in) {
  uint32_t line = in->line;
  uint32_t col = in->col;
  memset(in, 0, sizeof(*in));
  in->op = LIR_POP;
  in->type = LANG_IR_NO_INDEX;
  in->a = LANG_IR_NO_INDEX;
  in->line = line;
  in->col = col;
}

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
    if ((is_pure_zero_pop_push(fn->instrs[i].op) ||
         fn->instrs[i].op == LIR_DUP) &&
        fn->instrs[i + 1u].op == LIR_POP) {
      (void)set_nop(&fn->instrs[i]);
      (void)set_nop(&fn->instrs[i + 1u]);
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

static int jump_cleanup_pass(LangIrFunction *fn, int *out_changed,
                             LangIrOptimizeStats *st, int keep_labels) {
  int changed = 0;
  size_t n = fn->n_instrs;
  if (n == 0) {
    *out_changed = 0;
    return 0;
  }
  /* Invert NOT immediately feeding a conditional branch. The NOT result is
   * consumed only by the branch, so removing it preserves semantics. */
  for (size_t i = 0; i + 1u < n; i++) {
    LangIrInstr *a = &fn->instrs[i];
    LangIrInstr *b = &fn->instrs[i + 1u];
    if (a->op != LIR_NOT) {
      continue;
    }
    if (b->op != LIR_JZ && b->op != LIR_JNZ) {
      continue;
    }
    b->op = b->op == LIR_JZ ? LIR_JNZ : LIR_JZ;
    (void)set_nop(a);
    changed = 1;
    if (st != NULL) {
      st->branch_inversions++;
    }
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
    if (st != NULL) {
      st->branch_folds++;
    }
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
      /* Skip label-only aliases before looking for a trampoline JMP. */
      size_t scan = pos;
      while (scan < n && fn->instrs[scan].op == LIR_LABEL) {
        scan++;
      }
      if (scan >= n || fn->instrs[scan].op != LIR_JMP) {
        break;
      }
      uint32_t next = fn->instrs[scan].a;
      if (next == tgt || next >= fn->n_labels) {
        break;
      }
      tgt = next;
    }
    if (tgt != in->a) {
      in->a = tgt;
      changed = 1;
      if (st != NULL) {
        st->jumps_threaded++;
      }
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
      if (st != NULL) {
        st->dead_blocks_removed++;
      }
    }
  }
  free(reach);
  free(queue);
  free(label_pos);
  /* Drop unused labels and renumber the remaining ones densely, unless an
   * execution profile is active: profiles address blocks by label id, so
   * label ids must stay stable across repeated optimization rounds. */
  if (!keep_labels && fn->n_labels > 0) {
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
/* CFG dead local-store cleanup                                           */
/* ---------------------------------------------------------------------- */

static size_t liveness_succ(const LangIrFunction *fn,
                            const uint32_t *label_pos, size_t n, size_t idx,
                            size_t succ[2]) {
  size_t ns = 0;
  const LangIrInstr *in = &fn->instrs[idx];
  int fallthrough = 1;
  int has_jump = 0;
  uint32_t target_label = 0;
  if (in->op == LIR_JMP) {
    fallthrough = 0;
    has_jump = 1;
    target_label = in->a;
  } else if (in->op == LIR_JZ || in->op == LIR_JNZ) {
    has_jump = 1;
    target_label = in->a;
  } else if (in->op == LIR_RET) {
    fallthrough = 0;
  }
  if (has_jump && target_label < fn->n_labels) {
    uint32_t tp = label_pos[target_label];
    if (tp != LANG_IR_NO_INDEX) {
      succ[ns++] = (size_t)tp;
    }
  }
  if (fallthrough && idx + 1u < n) {
    succ[ns++] = idx + 1u;
  }
  return ns;
}

static int dead_store_pass(LangIrFunction *fn, int *out_changed,
                           LangIrOptimizeStats *st) {
  *out_changed = 0;
  size_t n = fn->n_instrs;
  size_t nl = fn->n_locals;
  if (n == 0 || nl == 0 || nl > 2048u || n > 50000u) {
    return 0;
  }
  size_t words = (nl + 31u) / 32u;
  size_t nlabs = fn->n_labels == 0 ? 1u : (size_t)fn->n_labels;
  uint32_t *label_pos = (uint32_t *)malloc(nlabs * sizeof(uint32_t));
  if (label_pos == NULL) {
    return -1;
  }
  for (size_t l = 0; l < nlabs; l++) {
    label_pos[l] = LANG_IR_NO_INDEX;
  }
  for (size_t i = 0; i < n; i++) {
    if (fn->instrs[i].op == LIR_LABEL &&
        fn->instrs[i].a < fn->n_labels) {
      label_pos[fn->instrs[i].a] = (uint32_t)i;
    }
  }
  if (n > SIZE_MAX / (words * sizeof(uint32_t))) {
    free(label_pos);
    return -1;
  }
  uint32_t *live = (uint32_t *)calloc(n * words, sizeof(uint32_t));
  uint32_t *out = (uint32_t *)malloc(words * sizeof(uint32_t));
  if (live == NULL || out == NULL) {
    free(live);
    free(out);
    free(label_pos);
    return -1;
  }
  int fixpoint = 0;
  for (size_t iter = 0; iter <= n && !fixpoint; iter++) {
    fixpoint = 1;
    for (size_t idx = n; idx-- > 0;) {
      size_t succ[2];
      size_t ns = liveness_succ(fn, label_pos, n, idx, succ);
      memset(out, 0, words * sizeof(uint32_t));
      for (size_t s = 0; s < ns; s++) {
        const uint32_t *src = &live[succ[s] * words];
        for (size_t w = 0; w < words; w++) {
          out[w] |= src[w];
        }
      }
      const LangIrInstr *in = &fn->instrs[idx];
      if (in->op == LIR_STORE_LOCAL && in->a < nl) {
        out[in->a / 32u] &= ~(1u << (in->a % 32u));
      } else if (in->op == LIR_LOAD_LOCAL && in->a < nl) {
        out[in->a / 32u] |= (1u << (in->a % 32u));
      }
      uint32_t *dst = &live[idx * words];
      for (size_t w = 0; w < words; w++) {
        if (dst[w] != out[w]) {
          dst[w] = out[w];
          fixpoint = 0;
        }
      }
    }
  }
  int changed = 0;
  for (size_t idx = 0; idx < n; idx++) {
    LangIrInstr *in = &fn->instrs[idx];
    if (in->op != LIR_STORE_LOCAL || in->a >= nl) {
      continue;
    }
    size_t succ[2];
    size_t ns = liveness_succ(fn, label_pos, n, idx, succ);
    memset(out, 0, words * sizeof(uint32_t));
    for (size_t s = 0; s < ns; s++) {
      const uint32_t *src = &live[succ[s] * words];
      for (size_t w = 0; w < words; w++) {
        out[w] |= src[w];
      }
    }
    if ((out[in->a / 32u] & (1u << (in->a % 32u))) == 0) {
      set_pop(in);
      changed = 1;
      if (st != NULL) {
        st->dead_local_stores++;
      }
    }
  }
  free(live);
  free(out);
  free(label_pos);
  *out_changed = changed;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Safe algebraic identity strength cleanup                               */
/* ---------------------------------------------------------------------- */

static int push_is_int_zero(const LangIrInstr *p) {
  if (p->op == LIR_PUSH_I32 || p->op == LIR_PUSH_I64) {
    return p->i64 == 0;
  }
  if (p->op == LIR_PUSH_U32 || p->op == LIR_PUSH_U64) {
    return p->u64 == 0;
  }
  return 0;
}

static int push_is_int_one(const LangIrInstr *p) {
  if (p->op == LIR_PUSH_I32 || p->op == LIR_PUSH_I64) {
    return p->i64 == 1;
  }
  if (p->op == LIR_PUSH_U32 || p->op == LIR_PUSH_U64) {
    return p->u64 == 1;
  }
  return 0;
}

static int push_is_int_allones(const LangIrInstr *p, uint32_t t) {
  switch (t) {
    case LIR_T_I32:
      return p->op == LIR_PUSH_I32 &&
             (uint32_t)(uint64_t)p->i64 == UINT32_MAX;
    case LIR_T_U32:
      return p->op == LIR_PUSH_U32 && (uint32_t)p->u64 == UINT32_MAX;
    case LIR_T_I64:
      return p->op == LIR_PUSH_I64 && p->i64 == -1;
    case LIR_T_U64:
      return p->op == LIR_PUSH_U64 && p->u64 == UINT64_MAX;
    default:
      return 0;
  }
}

static int strength_pass(LangIrFunction *fn, int *out_changed,
                         LangIrOptimizeStats *st) {
  int changed = 0;
  size_t n = fn->n_instrs;
  for (size_t i = 1; i < n; i++) {
    LangIrInstr *op = &fn->instrs[i];
    LangIrInstr *rhs = &fn->instrs[i - 1u];
    if (op->op == LIR_NOP || rhs->op == LIR_NOP) {
      continue;
    }
    uint32_t t = op->type;
    /* DUP-fed self operations evaluate the operand once (the DUP peeks a
     * copy without popping) and are provably trap-free:
     *   DUP; AND/OR  -> identity (drop both)
     *   DUP; SUB/XOR -> zero (DUP lowered to POP, op to typed zero)
     *   DUP; EQ/NE (integers/bool) / LT/LE/GT/GE (integers) -> const bool
     * ADD/MUL/DIV/MOD are intentionally excluded (signed overflow or
     * divide-by-zero checks would otherwise be elided). */
    if (rhs->op == LIR_DUP &&
        (rhs->type == t || rhs->type == LANG_IR_NO_INDEX) &&
        (is_integer_type(t) || t == LIR_T_BOOL)) {
      int handled = 0;
      if ((op->op == LIR_BITAND || op->op == LIR_BITOR) &&
          is_integer_type(t)) {
        (void)set_nop(rhs);
        (void)set_nop(op);
        handled = 1;
      } else if ((op->op == LIR_SUB || op->op == LIR_BITXOR) &&
                 is_integer_type(t)) {
        LangIrInstr orig = *op;
        set_pop(rhs);
        CVal z = cval_unknown(t);
        z.known = 1;
        z.i64 = 0;
        z.u64 = 0;
        set_const_instr(op, &z, &orig);
        handled = 1;
      } else if ((op->op == LIR_EQ || op->op == LIR_NE ||
                  op->op == LIR_LT || op->op == LIR_LE ||
                  op->op == LIR_GT || op->op == LIR_GE) &&
                 (is_integer_type(t) ||
                  (t == LIR_T_BOOL &&
                   (op->op == LIR_EQ || op->op == LIR_NE)))) {
        LangIrInstr orig = *op;
        int truth = 0;
        if (op->op == LIR_EQ || op->op == LIR_LE || op->op == LIR_GE) {
          truth = 1;
        }
        set_pop(rhs);
        CVal b = cval_unknown(LIR_T_BOOL);
        b.known = 1;
        b.u64 = truth ? 1u : 0u;
        set_const_instr(op, &b, &orig);
        handled = 1;
      }
      if (handled) {
        changed = 1;
        if (st != NULL) {
          st->strength_reductions++;
          st->algebraic_simplifications++;
        }
        i++;
        continue;
      }
    }
    if (!is_integer_type(t) || rhs->type != t) {
      continue;
    }
    /* Proof-backed strength reduction for unsigned DIV/MOD by a literal
     * non-zero power of two. The original divisor is provably non-zero so
     * the R0003 divide-by-zero check and R0002 signed overflow path cannot
     * fire; exact unsigned division/remainder equals shift/mask. */
    if ((op->op == LIR_DIV || op->op == LIR_MOD) &&
        (t == LIR_T_U32 || t == LIR_T_U64)) {
      int have_val = 0;
      uint64_t val = 0;
      if (t == LIR_T_U32 && rhs->op == LIR_PUSH_U32) {
        val = rhs->u64;
        have_val = 1;
      } else if (t == LIR_T_U64 && rhs->op == LIR_PUSH_U64) {
        val = rhs->u64;
        have_val = 1;
      }
      if (have_val && val != 0u && (val & (val - 1u)) == 0u) {
        uint64_t shift = 0u;
        while ((val >> shift) > 1u) {
          shift++;
        }
        if (op->op == LIR_DIV) {
          rhs->u64 = shift;
          op->op = LIR_SHR;
        } else {
          rhs->u64 = val - 1u;
          op->op = LIR_BITAND;
        }
        changed = 1;
        if (st != NULL) {
          st->strength_reductions++;
          st->checks_elided++;
        }
        i++;
        continue;
      }
    }
    /* Integer x * 0 is exactly zero and cannot overflow; drop the already
     * evaluated operand with POP and materialize a typed literal zero. */
    if (op->op == LIR_MUL && push_is_int_zero(rhs)) {
      LangIrInstr orig = *op;
      CVal z = cval_unknown(t);
      z.known = 1;
      set_pop(rhs);
      set_const_instr(op, &z, &orig);
      changed = 1;
      if (st != NULL) {
        st->strength_reductions++;
        st->algebraic_simplifications++;
        st->checks_elided++;
      }
      i++;
      continue;
    }
    /* Integer x & 0 is exactly zero and x | ~0 is exactly all-ones; both
     * preserve evaluation of x via POP and cannot trap. */
    if (op->op == LIR_BITAND && push_is_int_zero(rhs)) {
      LangIrInstr orig = *op;
      CVal z = cval_unknown(t);
      z.known = 1;
      set_pop(rhs);
      set_const_instr(op, &z, &orig);
      changed = 1;
      if (st != NULL) {
        st->strength_reductions++;
        st->algebraic_simplifications++;
      }
      i++;
      continue;
    }
    if (op->op == LIR_BITOR && push_is_int_allones(rhs, t)) {
      LangIrInstr orig = *op;
      CVal ones = cval_unknown(t);
      ones.known = 1;
      if (is_signed_type(t)) {
        ones.i64 = -1;
      } else {
        ones.u64 = t == LIR_T_U32 ? (uint64_t)UINT32_MAX : UINT64_MAX;
      }
      set_pop(rhs);
      set_const_instr(op, &ones, &orig);
      changed = 1;
      if (st != NULL) {
        st->strength_reductions++;
        st->algebraic_simplifications++;
      }
      i++;
      continue;
    }
    /* Integer x ^ ~0 is exactly bitwise NOT; evaluate x and invert it. */
    if (op->op == LIR_BITXOR && push_is_int_allones(rhs, t)) {
      op->op = LIR_BITNOT;
      (void)set_nop(rhs);
      changed = 1;
      if (st != NULL) {
        st->strength_reductions++;
      }
      i++;
      continue;
    }
    /* Integer x % 1 is exactly zero without any possible overflow/trap. */
    if (op->op == LIR_MOD && push_is_int_one(rhs)) {
      LangIrInstr orig = *op;
      CVal z = cval_unknown(t);
      z.known = 1;
      set_pop(rhs);
      set_const_instr(op, &z, &orig);
      changed = 1;
      if (st != NULL) {
        st->strength_reductions++;
        st->algebraic_simplifications++;
        st->checks_elided++;
      }
      i++;
      continue;
    }
    int identity = 0;
    switch (op->op) {
      case LIR_ADD:
      case LIR_SUB:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR:
        identity = push_is_int_zero(rhs);
        break;
      case LIR_MUL:
      case LIR_DIV:
        identity = push_is_int_one(rhs);
        break;
      case LIR_BITAND:
        identity = push_is_int_allones(rhs, t);
        break;
      default:
        break;
    }
    if (!identity) {
      continue;
    }
    LangIrOp ident_op = op->op;
    (void)set_nop(rhs);
    (void)set_nop(op);
    changed = 1;
    if (st != NULL) {
      st->algebraic_simplifications++;
      if (ident_op == LIR_ADD || ident_op == LIR_SUB || ident_op == LIR_MUL ||
          ident_op == LIR_DIV || ident_op == LIR_MOD || ident_op == LIR_SHL ||
          ident_op == LIR_SHR) {
        st->checks_elided++;
      }
    }
    i++;
  }
  if (changed) {
    compact_nops(fn, &changed);
  }
  *out_changed = changed;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Bounded counted-loop unrolling (-O2/-O3)                               */
/* ---------------------------------------------------------------------- */

/* Recognize simple canonical counted loops and fully unroll them when the
 * trip count is statically bounded by literal constants:
 *   label L
 *     load iv; push limit; <cmp>; jz/jnz exit
 *     <body without labels/jumps/returns>
 *     load iv; push step; add/sub; dup; store iv; pop; jmp L
 *   label exit
 * The initial iv constant must be established in the fallthrough preheader
 * block and L must have no other incoming jumps. Every intermediate
 * increment is evaluated with checked constant folding; if any increment
 * could trap or more than LOOP_UNROLL_MAX_ITERS iterations are possible the
 * loop is left untouched so exact R0002/R0003 trap behavior is preserved. */

#define LOOP_UNROLL_MAX_ITERS 8u
#define LOOP_UNROLL_MAX_BODY 32u
#define LOOP_UNROLL_MAX_FUNC 4096u

static int unroll_int_literal(const LangIrInstr *in, uint32_t t, CVal *out) {
  if (in->type != t) {
    return 0;
  }
  if ((t == LIR_T_I32 && in->op != LIR_PUSH_I32) ||
      (t == LIR_T_I64 && in->op != LIR_PUSH_I64) ||
      (t == LIR_T_U32 && in->op != LIR_PUSH_U32) ||
      (t == LIR_T_U64 && in->op != LIR_PUSH_U64)) {
    return 0;
  }
  *out = cval_from_push(in);
  out->known = 1;
  return 1;
}

static int unroll_eval_cmp(LangIrModule *m, LangIrOp cmp, uint32_t t,
                           const CVal *a, const CVal *b, int *out_true) {
  LangIrInstr in;
  memset(&in, 0, sizeof(in));
  in.op = cmp;
  in.type = t;
  CVal res;
  memset(&res, 0, sizeof(res));
  if (!fold_binary(m, &in, a, b, &res)) {
    return 0;
  }
  *out_true = res.u64 != 0;
  return 1;
}

static int unroll_eval_step(LangIrModule *m, LangIrOp op, uint32_t t,
                            const CVal *cur, const CVal *step, CVal *out) {
  LangIrInstr in;
  memset(&in, 0, sizeof(in));
  in.op = op;
  in.type = t;
  CVal res;
  memset(&res, 0, sizeof(res));
  if (!fold_binary(m, &in, cur, step, &res) || !res.known) {
    return 0;
  }
  res.type = t;
  res.owns_prod = 0;
  res.prod = 0;
  res.alias_known = 0;
  res.alias_local = 0;
  *out = res;
  return 1;
}

/* Returns 1 and applies unroll, 0 when no eligible loop, -1 on OOM. */
static int loop_unroll_once(LangIrModule *m, size_t fi,
                            LangIrFunction *fn, LangIrOptimizeStats *st) {
  size_t n = fn->n_instrs;
  if (n < 8u || fn->n_labels == 0) {
    return 0;
  }
  size_t nl = fn->n_locals;
  for (size_t h = 0; h < n; h++) {
    const LangIrInstr *hdr = &fn->instrs[h];
    if (hdr->op != LIR_LABEL || hdr->a >= fn->n_labels) {
      continue;
    }
    uint32_t loop_label = hdr->a;
    if (h + 7u >= n) {
      continue;
    }
    /* Condition: load iv; push limit; cmp; jz/jnz exit. */
    size_t p = h + 1u;
    if (fn->instrs[p].op != LIR_LOAD_LOCAL) {
      continue;
    }
    uint32_t iv = fn->instrs[p].a;
    if (iv >= nl) {
      continue;
    }
    uint32_t t = fn->locals[iv].type;
    if (!is_integer_type(t) || fn->instrs[p].type != t) {
      continue;
    }
    CVal limit;
    if (!unroll_int_literal(&fn->instrs[p + 1u], t, &limit)) {
      continue;
    }
    LangIrOp cmp = fn->instrs[p + 2u].op;
    if ((cmp != LIR_LT && cmp != LIR_LE && cmp != LIR_GT &&
         cmp != LIR_GE && cmp != LIR_EQ && cmp != LIR_NE) ||
        fn->instrs[p + 2u].type != t) {
      continue;
    }
    LangIrOp cond_op = fn->instrs[p + 3u].op;
    if (cond_op != LIR_JZ && cond_op != LIR_JNZ) {
      continue;
    }
    uint32_t exit_label = fn->instrs[p + 3u].a;
    size_t cond_end = p + 3u;
    size_t body_start = cond_end + 1u;
    /* Find the single backedge to this header. */
    size_t latch = SIZE_MAX;
    int bad_backedge = 0;
    for (size_t i = h + 1u; i < n; i++) {
      LangIrOp op = fn->instrs[i].op;
      if ((op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ) &&
          fn->instrs[i].a == loop_label) {
        if (op != LIR_JMP || latch != SIZE_MAX) {
          bad_backedge = 1;
          break;
        }
        latch = i;
      }
    }
    if (bad_backedge || latch == SIZE_MAX || latch <= cond_end + 6u) {
      continue;
    }
    if (latch + 1u >= n || fn->instrs[latch + 1u].op != LIR_LABEL ||
        fn->instrs[latch + 1u].a != exit_label) {
      continue;
    }
    /* Parse the canonical latch increment at the end of the body. */
    size_t q = latch;
    while (q > body_start && fn->instrs[q - 1u].op == LIR_NOP) {
      q--;
    }
    if (q < body_start + 6u) {
      continue;
    }
    size_t inc_start = q - 6u;
    const LangIrInstr *inc = &fn->instrs[inc_start];
    const LangIrInstr *step_push = &fn->instrs[inc_start + 1u];
    const LangIrInstr *step_op = &fn->instrs[inc_start + 2u];
    const LangIrInstr *dup = &fn->instrs[inc_start + 3u];
    const LangIrInstr *store = &fn->instrs[inc_start + 4u];
    const LangIrInstr *pop = &fn->instrs[inc_start + 5u];
    CVal step;
    if (inc->op != LIR_LOAD_LOCAL || inc->a != iv || inc->type != t ||
        !unroll_int_literal(step_push, t, &step) ||
        (step_op->op != LIR_ADD && step_op->op != LIR_SUB) ||
        step_op->type != t || dup->op != LIR_DUP ||
        store->op != LIR_STORE_LOCAL || store->a != iv || store->type != t ||
        pop->op != LIR_POP) {
      continue;
    }
    /* Body must be structured straight-line code that writes iv only via
     * the removed latch increment. */
    int body_ok = 1;
    size_t per_iter = 0u;
    for (size_t i = body_start; i < inc_start; i++) {
      LangIrOp op = fn->instrs[i].op;
      if (op == LIR_LABEL || op == LIR_JMP || op == LIR_JZ ||
          op == LIR_JNZ || op == LIR_RET) {
        body_ok = 0;
        break;
      }
      if ((op == LIR_STORE_LOCAL && fn->instrs[i].a == iv)) {
        body_ok = 0;
        break;
      }
      if (op != LIR_NOP) {
        per_iter++;
      }
    }
    if (!body_ok || per_iter > LOOP_UNROLL_MAX_BODY) {
      continue;
    }
    /* Locate the preheader block and prove the initial iv value. */
    size_t pre_start = h;
    while (pre_start > 0) {
      LangIrOp op = fn->instrs[pre_start - 1u].op;
      if (op == LIR_LABEL || op == LIR_JMP || op == LIR_JZ ||
          op == LIR_JNZ || op == LIR_RET) {
        break;
      }
      pre_start--;
    }
    if (pre_start >= h) {
      continue;
    }
    size_t sp = SIZE_MAX;
    for (size_t i = h; i > pre_start; i--) {
      const LangIrInstr *in_i = &fn->instrs[i - 1u];
      if (in_i->op == LIR_STORE_LOCAL && in_i->a == iv) {
        sp = i - 1u;
        break;
      }
    }
    if (sp == SIZE_MAX) {
      continue;
    }
    CVal init;
    int have_init = 0;
    if (sp > pre_start && unroll_int_literal(&fn->instrs[sp - 1u], t, &init)) {
      have_init = 1;
    } else if (sp >= pre_start + 2u && sp + 1u < h &&
               fn->instrs[sp - 1u].op == LIR_DUP &&
               fn->instrs[sp + 1u].op == LIR_POP &&
               unroll_int_literal(&fn->instrs[sp - 2u], t, &init)) {
      have_init = 1;
    }
    if (!have_init) {
      continue;
    }
    /* Evaluate the constant trip count. */
    CVal iter_vals[LOOP_UNROLL_MAX_ITERS];
    CVal cur = init;
    size_t count = 0u;
    int reject = 0;
    for (;;) {
      int cmp_true = 0;
      if (!unroll_eval_cmp(m, cmp, t, &cur, &limit, &cmp_true)) {
        reject = 1;
        break;
      }
      int enter = cond_op == LIR_JZ ? cmp_true : !cmp_true;
      if (!enter) {
        break;
      }
      if (count >= LOOP_UNROLL_MAX_ITERS) {
        reject = 1;
        break;
      }
      CVal next;
      if (!unroll_eval_step(m, step_op->op, t, &cur, &step, &next)) {
        /* An increment could overflow/trap: keep the original loop so the
         * exact runtime trap is preserved. */
        reject = 1;
        break;
      }
      iter_vals[count++] = cur;
      cur = next;
    }
    if (reject) {
      continue;
    }
    size_t removed = latch - h + 1u;
    size_t repl_len = 1u + count * per_iter + (count > 0u ? 2u : 0u);
    if (removed > n || n - removed > SIZE_MAX - repl_len) {
      continue;
    }
    size_t new_n = n - removed + repl_len;
    if (new_n > LOOP_UNROLL_MAX_FUNC) {
      continue;
    }
    LangIrInstr *ni =
        (LangIrInstr *)malloc(new_n * sizeof(LangIrInstr));
    if (ni == NULL) {
      return -1;
    }
    size_t out = 0u;
    for (size_t i = 0; i < h; i++) {
      ni[out++] = fn->instrs[i];
    }
    ni[out++] = fn->instrs[h]; /* preserve label L (dense label table) */
    for (size_t k = 0; k < count; k++) {
      for (size_t i = body_start; i < inc_start; i++) {
        const LangIrInstr *src = &fn->instrs[i];
        if (src->op == LIR_NOP) {
          continue;
        }
        LangIrInstr copy = *src;
        if (copy.op == LIR_LOAD_LOCAL && copy.a == iv) {
          set_const_instr(&copy, &iter_vals[k], src);
        }
        ni[out++] = copy;
      }
    }
    if (count > 0u) {
      const LangIrInstr *orig = &fn->instrs[latch];
      LangIrInstr push;
      set_const_instr(&push, &cur, orig);
      ni[out++] = push;
      LangIrInstr st_iv;
      memset(&st_iv, 0, sizeof(st_iv));
      st_iv.op = LIR_STORE_LOCAL;
      st_iv.type = t;
      st_iv.a = iv;
      st_iv.line = orig->line;
      st_iv.col = orig->col;
      ni[out++] = st_iv;
    }
    for (size_t i = latch + 1u; i < n; i++) {
      ni[out++] = fn->instrs[i];
    }
    if (out != new_n) {
      free(ni);
      return -1;
    }
    free(fn->instrs);
    fn->instrs = ni;
    fn->n_instrs = new_n;
    if (st != NULL) {
      st->loops_unrolled++;
      st->loop_unrolled_iterations += count;
      if (new_n > n) {
        st->loop_unroll_instrs_added += new_n - n;
      }
      (void)fi;
    }
    return 1;
  }
  return 0;
}

static int loop_unroll_pass(LangIrModule *mod, LangIrOptimizeStats *st) {
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern) {
      continue;
    }
    for (int attempt = 0; attempt < 64; attempt++) {
      int rc = loop_unroll_once(mod, fi, fn, st);
      if (rc < 0) {
        return -1;
      }
      if (rc == 0) {
        break;
      }
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Affine induction-variable strength reduction (-O2/-O3)                 */
/* ---------------------------------------------------------------------- */

/* For a straight-line counted loop with literal bounds/step, replace each
 * `iv * k` expression (k literal) with a loop-carried accumulator `acc`
 * initialized to `iv * k` and incremented by `k * step` at the latch.
 * The transform is accepted only when statically simulating the trip count
 * (bounded by AFFINE_MAX_ITERS) proves every original `iv * k`, the final
 * post-loop increment product, and `k * step` fit exactly in the declared
 * integer type, so neither the original per-iteration checked multiply nor
 * the recurrence's checked add can introduce or move a trap. */

/* ---------------------------------------------------------------------- */
/* Affine induction strength reduction (-O2/-O3)                          */
/* ---------------------------------------------------------------------- */

/* Canonical straight-line counted loops with literal step and literal
 * multipliers k replace each `iv * k` by a loop-carried accumulator. For
 * loops whose initial value and limit are both literals, bounded static
 * simulation (AFFINE_MAX_ITERS) proves every original product, the extra
 * post-latch product and `k * step` fit in the declared integer type, so the
 * accumulator init/add cannot introduce or move an R0002 trap. Loops with a
 * non-literal initial value or limit use an exact peeled first iteration:
 * the preamble evaluates the original condition, the peeled body computes
 * the first product with the original checked MUL, and the main loop
 * updates the accumulator with a checked ADD at the original multiply site
 * before the latch. Since the ADD computes the same mathematical value as
 * the original MUL at that exact program point, trap outcome and ordering
 * are preserved without needing a static trip-count proof. The loop backedge
 * and latch increment are copied verbatim. */

#define AFFINE_MAX_ITERS 65536u
#define AFFINE_MAX_IVS 8u

typedef struct AffineIv {
  uint32_t local;
  uint32_t type;
  LangIrOp step_op;
  CVal step;
  CVal init;
  int have_init;
  int multiply_derived; /* latch assignment is `local = base * k` */
  uint32_t derived_base;
  uint32_t derived_root; /* root canonical IV of a derived chain */
  CVal derived_k;
  CVal derived_total_k; /* product of chain multipliers from root */
  size_t upd_pos;
} AffineIv;

typedef struct AffineCand {
  size_t root_pos;
  size_t load_pos;
  size_t push_pos;
  uint32_t type;
  uint32_t var;
  uint32_t var_index;
  CVal k;
  int sym_mult_local; /* -1 for a literal multiplier, else invariant local */
  LangIrOp sym_delta_op; /* ADD/SUB recurrence op for symbolic multipliers */
  int temp_local; /* static path: local id; peel path unused */
  int group;      /* peel path: accumulator group, -1 when rejected */
  int is_first;   /* peel path: first candidate of this group in the body */
} AffineCand;

typedef struct AffineLoop {
  size_t h;
  size_t cond_start;
  size_t cond_end;
  size_t body_start;
  size_t inc_start;
  size_t latch;
  size_t pre_start;
  uint32_t iv;
  uint32_t t;
  uint32_t loop_label;
  uint32_t exit_label;
  LangIrOp cmp;
  LangIrOp cond_op;
  LangIrOp step_op;
  CVal limit;
  int limit_is_literal;
  uint32_t limit_local;
  CVal step;
  CVal init;
  int have_init;
  size_t n_ivs;
  AffineIv ivs[AFFINE_MAX_IVS];
} AffineLoop;

typedef struct AffineInstrBuf {
  LangIrInstr *items;
  size_t count;
  size_t cap;
} AffineInstrBuf;

static int affine_buf_push(AffineInstrBuf *b, const LangIrInstr *in) {
  if (b->count == b->cap) {
    size_t nc = b->cap == 0u ? 64u : b->cap * 2u;
    if (nc > SIZE_MAX / sizeof(LangIrInstr)) {
      return -1;
    }
    LangIrInstr *grown =
        (LangIrInstr *)realloc(b->items, nc * sizeof(LangIrInstr));
    if (grown == NULL) {
      return -1;
    }
    b->items = grown;
    b->cap = nc;
  }
  b->items[b->count++] = *in;
  return 0;
}

/* Recognize one canonical `u = u +/- literal;` update block. */
static int affine_parse_update(const LangIrFunction *fn, size_t bs,
                               uint32_t t, uint32_t *out_var, CVal *out_step,
                               LangIrOp *out_op) {
  const LangIrInstr *ld = &fn->instrs[bs];
  const LangIrInstr *push = &fn->instrs[bs + 1u];
  const LangIrInstr *op = &fn->instrs[bs + 2u];
  const LangIrInstr *dup = &fn->instrs[bs + 3u];
  const LangIrInstr *store = &fn->instrs[bs + 4u];
  const LangIrInstr *pop = &fn->instrs[bs + 5u];
  if (ld->op != LIR_LOAD_LOCAL || ld->a >= fn->n_locals ||
      fn->locals[ld->a].type != t || ld->type != t ||
      !unroll_int_literal(push, t, out_step) ||
      (op->op != LIR_ADD && op->op != LIR_SUB) || op->type != t ||
      dup->op != LIR_DUP ||
      store->op != LIR_STORE_LOCAL || store->a != ld->a ||
      store->type != t || pop->op != LIR_POP) {
    return 0;
  }
  *out_var = ld->a;
  *out_op = op->op;
  return 1;
}

/* Recognize one canonical multiply-derived `j = i * k;` update block, where
 * `k` is a literal and `i` is another local of the same integer type. The
 * assignment lowers to six instructions like canonical updates. */
static int affine_parse_derived_update(const LangIrFunction *fn, size_t bs,
                                       uint32_t t, uint32_t *out_var,
                                       uint32_t *out_base, CVal *out_k) {
  const LangIrInstr *ld = &fn->instrs[bs];
  const LangIrInstr *lit = &fn->instrs[bs + 1u];
  const LangIrInstr *mul = &fn->instrs[bs + 2u];
  const LangIrInstr *dup = &fn->instrs[bs + 3u];
  const LangIrInstr *store = &fn->instrs[bs + 4u];
  const LangIrInstr *pop = &fn->instrs[bs + 5u];
  uint32_t base = 0u;
  CVal k;
  memset(&k, 0, sizeof(k));
  if (ld->op == LIR_LOAD_LOCAL && lit->op != LIR_LOAD_LOCAL) {
    base = ld->a;
    if (!unroll_int_literal(lit, t, &k)) {
      return 0;
    }
  } else if (lit->op == LIR_LOAD_LOCAL && ld->op != LIR_LOAD_LOCAL) {
    base = lit->a;
    if (!unroll_int_literal(ld, t, &k)) {
      return 0;
    }
  } else {
    return 0;
  }
  if (base >= fn->n_locals || fn->locals[base].type != t) {
    return 0;
  }
  if (mul->op != LIR_MUL || mul->type != t ||
      dup->op != LIR_DUP ||
      store->op != LIR_STORE_LOCAL || store->a >= fn->n_locals ||
      fn->locals[store->a].type != t || store->type != t ||
      pop->op != LIR_POP || store->a == base) {
    return 0;
  }
  *out_var = store->a;
  *out_base = base;
  *out_k = k;
  return 1;
}

/* Prove that a derived latch variable `j` satisfies `j == base * k` at loop
 * entry by matching the preheader's last initialization of `j` to a literal
 * multiply of `base`, with no later writes to either local before the loop. */
static int affine_store_literal_value(const LangIrFunction *fn, size_t pre_start,
                                      size_t store, uint32_t t, CVal *out) {
  if (store > pre_start && unroll_int_literal(&fn->instrs[store - 1u], t,
                                              out)) {
    return 1;
  }
  if (store >= pre_start + 2u && store + 1u < fn->n_instrs &&
      fn->instrs[store + 1u].op == LIR_POP &&
      fn->instrs[store - 1u].op == LIR_DUP &&
      unroll_int_literal(&fn->instrs[store - 2u], t, out)) {
    return 1;
  }
  return 0;
}

static int affine_derived_relation_preheader(LangIrModule *m,
                                             const LangIrFunction *fn,
                                             size_t pre_start, size_t h,
                                             uint32_t t, uint32_t j,
                                             uint32_t base, const CVal *k) {
  size_t store_j = SIZE_MAX;
  size_t store_base = SIZE_MAX;
  for (size_t i = pre_start; i < h; i++) {
    if (fn->instrs[i].op == LIR_STORE_LOCAL && fn->instrs[i].a == j) {
      if (store_j != SIZE_MAX) {
        return 0;
      }
      store_j = i;
    }
    if (fn->instrs[i].op == LIR_STORE_LOCAL && fn->instrs[i].a == base) {
      store_base = i;
    }
  }
  if (store_j == SIZE_MAX) {
    return 0;
  }
  size_t mul_pos = SIZE_MAX;
  size_t op_a = SIZE_MAX;
  size_t op_b = SIZE_MAX;
  if (store_j >= pre_start + 4u &&
      fn->instrs[store_j - 1u].op == LIR_DUP &&
      fn->instrs[store_j - 2u].op == LIR_MUL &&
      fn->instrs[store_j - 2u].type == t) {
    mul_pos = store_j - 2u;
    op_a = store_j - 4u;
    op_b = store_j - 3u;
  } else if (store_j >= pre_start + 3u &&
             fn->instrs[store_j - 1u].op == LIR_MUL &&
             fn->instrs[store_j - 1u].type == t) {
    mul_pos = store_j - 1u;
    op_a = store_j - 3u;
    op_b = store_j - 2u;
  }
  if (mul_pos != SIZE_MAX) {
    const LangIrInstr *a = &fn->instrs[op_a];
    const LangIrInstr *b = &fn->instrs[op_b];
    size_t base_load_pos = SIZE_MAX;
    CVal got_k;
    memset(&got_k, 0, sizeof(got_k));
    if (a->op == LIR_LOAD_LOCAL && a->a == base && a->type == t &&
        unroll_int_literal(b, t, &got_k)) {
      base_load_pos = op_a;
    } else if (b->op == LIR_LOAD_LOCAL && b->a == base && b->type == t &&
               unroll_int_literal(a, t, &got_k)) {
      base_load_pos = op_b;
    }
    if (base_load_pos == SIZE_MAX || !cval_same_value(&got_k, k)) {
      return 0;
    }
    for (size_t i = base_load_pos + 1u; i < h; i++) {
      if (fn->instrs[i].op == LIR_STORE_LOCAL &&
          (fn->instrs[i].a == base || fn->instrs[i].a == j)) {
        return 0;
      }
    }
    return 1;
  }
  /* Constant-propagated form: both locals hold literals satisfying j == base*k. */
  if (store_base == SIZE_MAX || store_base >= h) {
    return 0;
  }
  CVal jv, bv, prod;
  memset(&jv, 0, sizeof(jv));
  memset(&bv, 0, sizeof(bv));
  memset(&prod, 0, sizeof(prod));
  if (!affine_store_literal_value(fn, pre_start, store_j, t, &jv) ||
      !affine_store_literal_value(fn, pre_start, store_base, t, &bv)) {
    return 0;
  }
  if (!unroll_eval_step(m, LIR_MUL, t, &bv, k, &prod) ||
      !cval_same_value(&prod, &jv)) {
    return 0;
  }
  size_t last = store_base > store_j ? store_base : store_j;
  for (size_t i = last + 1u; i < h; i++) {
    if (fn->instrs[i].op == LIR_STORE_LOCAL &&
        (fn->instrs[i].a == base || fn->instrs[i].a == j)) {
      return 0;
    }
  }
  return 1;
}

static int affine_find_iv(const AffineIv *ivs, size_t n_ivs, uint32_t local) {
  for (size_t i = 0; i < n_ivs; i++) {
    if (ivs[i].local == local) {
      return (int)i;
    }
  }
  return -1;
}

static int affine_step_unit_sign(const CVal *v, int *out_sign) {
  if (!v->known) {
    return 0;
  }
  if (v->type == LIR_T_I32 || v->type == LIR_T_I64) {
    int64_t x = cval_i64(v);
    if (x == 1) {
      *out_sign = 1;
      return 1;
    }
    if (x == -1) {
      *out_sign = -1;
      return 1;
    }
    return 0;
  }
  if (v->type == LIR_T_U32 || v->type == LIR_T_U64) {
    if (cval_u64(v) == 1u) {
      *out_sign = 1;
      return 1;
    }
    return 0;
  }
  return 0;
}

/* Exact `acc +/- m` recurrence op for a symbolic multiplier when the
 * induction variable's update magnitude is one. */
static int affine_symbolic_delta_op(const AffineIv *iv, LangIrOp *out_op) {
  int sign = 0;
  if (!affine_step_unit_sign(&iv->step, &sign)) {
    return 0;
  }
  int change = iv->step_op == LIR_ADD ? sign : -sign;
  if (change == 1) {
    *out_op = LIR_ADD;
    return 1;
  }
  if (change == -1) {
    *out_op = LIR_SUB;
    return 1;
  }
  return 0;
}

/* Match one canonical affine loop header at `h`. Returns 1 with `*out_cands`
 * allocated (caller frees), 0 when not eligible, -1 on allocation failure. */
static int affine_match_loop(LangIrModule *m, LangIrFunction *fn,
                             size_t h, AffineLoop *lp,
                             AffineCand **out_cands, size_t *out_n) {
  *out_cands = NULL;
  *out_n = 0;
  size_t n = fn->n_instrs;
  if (n < 8u || fn->n_labels == 0u || h + 7u >= n) {
    return 0;
  }
  const LangIrInstr *hdr = &fn->instrs[h];
  if (hdr->op != LIR_LABEL || hdr->a >= fn->n_labels) {
    return 0;
  }
  if (h == 0u || fn->instrs[h - 1u].op == LIR_JMP ||
      fn->instrs[h - 1u].op == LIR_RET) {
    return 0;
  }
  uint32_t loop_label = hdr->a;
  size_t nl = fn->n_locals;
  size_t p = h + 1u;
  if (fn->instrs[p].op != LIR_LOAD_LOCAL) {
    return 0;
  }
  uint32_t iv = fn->instrs[p].a;
  if (iv >= nl) {
    return 0;
  }
  uint32_t t = fn->locals[iv].type;
  if (!is_integer_type(t) || fn->instrs[p].type != t) {
    return 0;
  }
  CVal limit;
  int limit_is_literal = 0;
  uint32_t limit_local = LANG_IR_NO_INDEX;
  if (unroll_int_literal(&fn->instrs[p + 1u], t, &limit)) {
    limit_is_literal = 1;
  } else if (fn->instrs[p + 1u].op == LIR_LOAD_LOCAL &&
             fn->instrs[p + 1u].type == t &&
             fn->instrs[p + 1u].a < nl &&
             fn->locals[fn->instrs[p + 1u].a].type == t &&
             fn->instrs[p + 1u].a != iv) {
    limit_local = fn->instrs[p + 1u].a;
    memset(&limit, 0, sizeof(limit));
  } else {
    return 0;
  }
  LangIrOp cmp = fn->instrs[p + 2u].op;
  if ((cmp != LIR_LT && cmp != LIR_LE && cmp != LIR_GT &&
       cmp != LIR_GE && cmp != LIR_EQ && cmp != LIR_NE) ||
      fn->instrs[p + 2u].type != t) {
    return 0;
  }
  LangIrOp cond_op = fn->instrs[p + 3u].op;
  if (cond_op != LIR_JZ && cond_op != LIR_JNZ) {
    return 0;
  }
  uint32_t exit_label = fn->instrs[p + 3u].a;
  size_t cond_start = p;
  size_t cond_end = p + 3u;
  size_t body_start = cond_end + 1u;
  size_t latch = SIZE_MAX;
  for (size_t i = 0; i < n; i++) {
    LangIrOp op = fn->instrs[i].op;
    if ((op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ) &&
        fn->instrs[i].a == loop_label) {
      if (i < h + 1u || op != LIR_JMP || latch != SIZE_MAX) {
        return 0;
      }
      latch = i;
    }
  }
  if (latch == SIZE_MAX || latch <= cond_end + 6u) {
    return 0;
  }
  if (latch + 1u >= n || fn->instrs[latch + 1u].op != LIR_LABEL ||
      fn->instrs[latch + 1u].a != exit_label) {
    return 0;
  }
  size_t q = latch;
  while (q > body_start && fn->instrs[q - 1u].op == LIR_NOP) {
    q--;
  }
  if (q < body_start + 6u) {
    return 0;
  }
  AffineLoop local;
  memset(&local, 0, sizeof(local));
  size_t upd_start = q;
  while (upd_start >= body_start + 6u) {
    uint32_t u = 0;
    CVal step;
    LangIrOp step_op = LIR_NOP;
    uint32_t dbase = 0u;
    CVal dk;
    memset(&dk, 0, sizeof(dk));
    int is_canon =
        affine_parse_update(fn, upd_start - 6u, t, &u, &step, &step_op);
    int is_derived = 0;
    if (!is_canon) {
      is_derived = affine_parse_derived_update(fn, upd_start - 6u, t, &u,
                                               &dbase, &dk);
    }
    if (!is_canon && !is_derived) {
      break;
    }
    if (local.n_ivs >= AFFINE_MAX_IVS ||
        affine_find_iv(local.ivs, local.n_ivs, u) >= 0 ||
        (limit_local != LANG_IR_NO_INDEX && u == limit_local)) {
      return 0;
    }
    AffineIv *rec = &local.ivs[local.n_ivs++];
    rec->local = u;
    rec->type = t;
    rec->step_op = is_canon ? step_op : LIR_NOP;
    rec->step = is_canon ? step : dk;
    rec->multiply_derived = is_derived;
    rec->derived_base = dbase;
    rec->derived_root = dbase;
    rec->derived_k = dk;
    rec->derived_total_k = dk;
    rec->upd_pos = upd_start - 6u;
    upd_start -= 6u;
  }
  /* Locate preheader bounds before proving derived-IV invariants. */
  size_t pre_start = h;
  while (pre_start > 0) {
    LangIrOp op = fn->instrs[pre_start - 1u].op;
    if (op == LIR_LABEL || op == LIR_JMP || op == LIR_JZ ||
        op == LIR_JNZ || op == LIR_RET) {
      break;
    }
    pre_start--;
  }
  /* Resolve multiply-derived latch updates (including chains such as
   * `j = i * k1; h = j * k2`) in dependency order.  A derived variable becomes
   * a true additive induction variable whose exact step is the base's
   * already-resolved effective step times its literal multiplier.  The
   * preheader relation must hold for every link in the chain, and the
   * checked product `effective_step * k` must fit the declared type.  Any
   * unresolved cycle, reverse latch order, missing relation or overflowing
   * step leaves the loop untouched. */
  size_t pending = 0u;
  for (size_t k = 0u; k < local.n_ivs; k++) {
    if (local.ivs[k].multiply_derived) {
      pending++;
    }
  }
  while (pending > 0u) {
    int progress = 0;
    for (size_t k = 0; k < local.n_ivs; k++) {
      AffineIv *rec = &local.ivs[k];
      if (!rec->multiply_derived || rec->step_op != LIR_NOP) {
        continue;
      }
      int bidx = affine_find_iv(local.ivs, local.n_ivs, rec->derived_base);
      if (bidx < 0) {
        return 0;
      }
      AffineIv *base = &local.ivs[bidx];
      if (base->multiply_derived && base->step_op == LIR_NOP) {
        continue; /* resolve the base update first */
      }
      if (base->upd_pos >= rec->upd_pos) {
        return 0;
      }
      CVal prod;
      memset(&prod, 0, sizeof(prod));
      if (!unroll_eval_step(m, LIR_MUL, t, &base->step, &rec->derived_k,
                            &prod)) {
        return 0;
      }
      int relation_ok = affine_derived_relation_preheader(
          m, fn, pre_start, h, t, rec->local, rec->derived_base,
          &rec->derived_k);
      if (base->multiply_derived) {
        rec->derived_root = base->derived_root;
        CVal total_k;
        memset(&total_k, 0, sizeof(total_k));
        if (unroll_eval_step(m, LIR_MUL, t, &base->derived_total_k,
                             &rec->derived_k, &total_k)) {
          rec->derived_total_k = total_k;
          if (!relation_ok) {
            /* The intermediate derived local may be dead at loop entry after
             * dead-store cleanup; the transitive literal relation against
             * the chain root is equally exact. */
            relation_ok = affine_derived_relation_preheader(
                m, fn, pre_start, h, t, rec->local, rec->derived_root,
                &rec->derived_total_k);
          }
        }
      } else {
        rec->derived_root = rec->derived_base;
        rec->derived_total_k = rec->derived_k;
      }
      if (!relation_ok) {
        /* An intermediate derived local (or any derived local) whose entry
         * value is never read before its latch update has no entry relation
         * obligation; its own accumulator is only materialized if a body
         * candidate later reads it, and downstream chain links are proved
         * against the chain root instead. */
        int read_before = 0;
        for (size_t scan = cond_start; scan < rec->upd_pos; scan++) {
          if (fn->instrs[scan].op == LIR_LOAD_LOCAL &&
              fn->instrs[scan].a == rec->local) {
            read_before = 1;
            break;
          }
        }
        if (read_before) {
          return 0;
        }
      }
      rec->step = prod;
      rec->step_op = base->step_op;
      pending--;
      progress = 1;
    }
    if (!progress) {
      return 0;
    }
  }
  int cond_iv_idx = affine_find_iv(local.ivs, local.n_ivs, iv);
  if (cond_iv_idx < 0) {
    return 0;
  }
  size_t inc_start = upd_start;
  for (size_t i = body_start; i < inc_start; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    LangIrOp op = in->op;
    if (op == LIR_LABEL || op == LIR_JMP || op == LIR_JZ ||
        op == LIR_JNZ || op == LIR_RET || op == LIR_CALL ||
        op == LIR_CALL_BUILTIN || op == LIR_CALL_INDIRECT) {
      return 0;
    }
    if (op == LIR_STORE_LOCAL &&
        (affine_find_iv(local.ivs, local.n_ivs, in->a) >= 0 ||
         (limit_local != LANG_IR_NO_INDEX && in->a == limit_local))) {
      return 0;
    }
  }
  size_t max_cands = (inc_start - body_start) / 3u + 1u;
  AffineCand *cands =
      (AffineCand *)calloc(max_cands == 0u ? 1u : max_cands,
                           sizeof(AffineCand));
  if (cands == NULL) {
    return -1;
  }
  size_t n_cands = 0;
  for (size_t i = body_start; i + 2u < inc_start;) {
    const LangIrInstr *a = &fn->instrs[i];
    const LangIrInstr *b = &fn->instrs[i + 1u];
    const LangIrInstr *c = &fn->instrs[i + 2u];
    if (c->op != LIR_MUL || c->type != t) {
      i++;
      continue;
    }
    const LangIrInstr *vld = NULL;
    const LangIrInstr *other = NULL;
    size_t vpos = SIZE_MAX;
    if (a->op == LIR_LOAD_LOCAL && a->type == t && a->a < nl &&
        affine_find_iv(local.ivs, local.n_ivs, a->a) >= 0) {
      vld = a;
      other = b;
      vpos = i;
    } else if (b->op == LIR_LOAD_LOCAL && b->type == t && b->a < nl &&
               affine_find_iv(local.ivs, local.n_ivs, b->a) >= 0) {
      vld = b;
      other = a;
      vpos = i + 1u;
    }
    if (vld == NULL) {
      i++;
      continue;
    }
    int var_idx = affine_find_iv(local.ivs, local.n_ivs, vld->a);
    AffineCand *cd = &cands[n_cands];
    memset(cd, 0, sizeof(*cd));
    cd->k.type = t;
    int ok = 0;
    if (unroll_int_literal(other, t, &cd->k)) {
      cd->sym_mult_local = -1;
      ok = 1;
    } else if (other->op == LIR_LOAD_LOCAL && other->type == t &&
               other->a < nl && fn->locals[other->a].type == t &&
               affine_find_iv(local.ivs, local.n_ivs, other->a) < 0) {
      int stored = 0;
      for (size_t j = body_start; j < inc_start; j++) {
        if (fn->instrs[j].op == LIR_STORE_LOCAL &&
            fn->instrs[j].a == other->a) {
          stored = 1;
          break;
        }
      }
      LangIrOp delta_op = LIR_NOP;
      if (!stored &&
          affine_symbolic_delta_op(&local.ivs[var_idx], &delta_op)) {
        cd->sym_mult_local = (int)other->a;
        cd->sym_delta_op = delta_op;
        ok = 1;
      }
    }
    if (!ok) {
      i++;
      continue;
    }
    cd->root_pos = i + 2u;
    cd->load_pos = vpos;
    cd->push_pos = vpos == i ? i + 1u : i;
    cd->type = t;
    cd->var = vld->a;
    cd->var_index = (uint32_t)var_idx;
    cd->temp_local = -1;
    cd->group = -1;
    cd->is_first = 0;
    n_cands++;
    i += 3u;
  }
  if (n_cands == 0u) {
    free(cands);
    return 0;
  }
  for (size_t k = 0; k < local.n_ivs; k++) {
    uint32_t u = local.ivs[k].local;
    size_t sp = SIZE_MAX;
    for (size_t i = h; i > pre_start; i--) {
      const LangIrInstr *in_i = &fn->instrs[i - 1u];
      if (in_i->op == LIR_STORE_LOCAL && in_i->a == u) {
        sp = i - 1u;
        break;
      }
    }
    local.ivs[k].init.known = 0;
    local.ivs[k].init.type = t;
    local.ivs[k].have_init = 0;
    if (sp != SIZE_MAX) {
      if (sp > pre_start &&
          unroll_int_literal(&fn->instrs[sp - 1u], t, &local.ivs[k].init)) {
        local.ivs[k].have_init = 1;
      } else if (sp >= pre_start + 2u && sp + 1u < h &&
                 fn->instrs[sp - 1u].op == LIR_DUP &&
                 fn->instrs[sp + 1u].op == LIR_POP &&
                 unroll_int_literal(&fn->instrs[sp - 2u], t,
                                    &local.ivs[k].init)) {
        local.ivs[k].have_init = 1;
      }
    }
  }
  local.h = h;
  local.cond_start = cond_start;
  local.cond_end = cond_end;
  local.body_start = body_start;
  local.inc_start = inc_start;
  local.latch = latch;
  local.pre_start = pre_start;
  local.iv = iv;
  local.t = t;
  local.loop_label = loop_label;
  local.exit_label = exit_label;
  local.cmp = cmp;
  local.cond_op = cond_op;
  local.step_op = local.ivs[cond_iv_idx].step_op;
  local.limit = limit;
  local.limit_is_literal = limit_is_literal;
  local.limit_local = limit_local;
  local.step = local.ivs[cond_iv_idx].step;
  local.init = local.ivs[cond_iv_idx].init;
  local.have_init = local.ivs[cond_iv_idx].have_init;
  *lp = local;
  *out_cands = cands;
  *out_n = n_cands;
  return 1;
}

/* Exact constant increment `k * step` (or `-k * step` for a SUB latch) in
 * the induction variable's integer type. Returns 0 when the constant itself
 * overflows. */
static int affine_delta_for_iv(LangIrModule *m, const AffineIv *iv,
                               const CVal *k, CVal *delta) {
  CVal prod;
  if (!unroll_eval_step(m, LIR_MUL, iv->type, &iv->step, k, &prod)) {
    return 0;
  }
  if (iv->step_op == LIR_ADD) {
    *delta = prod;
    return 1;
  }
  CVal zero;
  memset(&zero, 0, sizeof(zero));
  zero.known = 1;
  zero.type = iv->type;
  return unroll_eval_step(m, LIR_SUB, iv->type, &zero, &prod, delta);
}

static int affine_cand_same_key(const AffineCand *a, const AffineCand *b) {
  if (a->var != b->var) {
    return 0;
  }
  if (a->sym_mult_local >= 0 || b->sym_mult_local >= 0) {
    return a->sym_mult_local == b->sym_mult_local;
  }
  return cval_same_value(&a->k, &b->k);
}

/* Emit one transformed copy of the straight-line body+latch (indices
 * [lp->body_start, lp->latch)). In peel mode the first occurrence of each
 * group computes the original checked MUL and saves it; later occurrences
 * load the saved value. In main-loop mode the first occurrence updates the
 * accumulator with a checked ADD/SUB at the original MUL site; later
 * occurrences load it. */
static int affine_emit_body(AffineInstrBuf *buf, const LangIrFunction *fn,
                            const AffineLoop *lp, const AffineCand *cands,
                            const ssize_t *at_load, const ssize_t *at_push,
                            const ssize_t *at_root, const CVal *deltas,
                            size_t old_nl, int peel) {
  for (size_t i = lp->body_start; i < lp->latch; i++) {
    if (at_load[i] >= 0 || at_push[i] >= 0) {
      continue;
    }
    if (at_root[i] < 0) {
      if (affine_buf_push(buf, &fn->instrs[i]) != 0) {
        return -1;
      }
      continue;
    }
    size_t ci = (size_t)at_root[i];
    const AffineCand *cd = &cands[ci];
    uint32_t temp = (uint32_t)(old_nl + (size_t)cd->group);
    const LangIrInstr *root = &fn->instrs[cd->root_pos];
    if (!cd->is_first) {
      LangIrInstr load;
      memset(&load, 0, sizeof(load));
      load.op = LIR_LOAD_LOCAL;
      load.type = lp->t;
      load.a = temp;
      load.line = root->line;
      load.col = root->col;
      if (affine_buf_push(buf, &load) != 0) {
        return -1;
      }
      continue;
    }
    if (peel) {
      const LangIrInstr *ld = &fn->instrs[cd->load_pos];
      const LangIrInstr *pu = &fn->instrs[cd->push_pos];
      if (affine_buf_push(buf, ld) != 0 ||
          affine_buf_push(buf, pu) != 0 ||
          affine_buf_push(buf, root) != 0) {
        return -1;
      }
      LangIrInstr dup;
      memset(&dup, 0, sizeof(dup));
      dup.op = LIR_DUP;
      dup.type = LANG_IR_NO_INDEX;
      dup.a = LANG_IR_NO_INDEX;
      dup.b = LANG_IR_NO_INDEX;
      dup.line = root->line;
      dup.col = root->col;
      LangIrInstr store;
      memset(&store, 0, sizeof(store));
      store.op = LIR_STORE_LOCAL;
      store.type = lp->t;
      store.a = temp;
      store.line = root->line;
      store.col = root->col;
      if (affine_buf_push(buf, &dup) != 0 ||
          affine_buf_push(buf, &store) != 0) {
        return -1;
      }
      continue;
    }
    LangIrInstr load;
    memset(&load, 0, sizeof(load));
    load.op = LIR_LOAD_LOCAL;
    load.type = lp->t;
    load.a = temp;
    load.line = root->line;
    load.col = root->col;
    if (affine_buf_push(buf, &load) != 0) {
      return -1;
    }
    if (cd->sym_mult_local >= 0) {
      LangIrInstr mload;
      memset(&mload, 0, sizeof(mload));
      mload.op = LIR_LOAD_LOCAL;
      mload.type = lp->t;
      mload.a = (uint32_t)cd->sym_mult_local;
      mload.line = root->line;
      mload.col = root->col;
      if (affine_buf_push(buf, &mload) != 0) {
        return -1;
      }
    } else {
      LangIrInstr push;
      set_const_instr(&push, &deltas[ci], root);
      if (affine_buf_push(buf, &push) != 0) {
        return -1;
      }
    }
    LangIrInstr add;
    memset(&add, 0, sizeof(add));
    add.op = cd->sym_mult_local >= 0 ? cd->sym_delta_op : LIR_ADD;
    add.type = lp->t;
    add.line = root->line;
    add.col = root->col;
    LangIrInstr dup;
    memset(&dup, 0, sizeof(dup));
    dup.op = LIR_DUP;
    dup.type = LANG_IR_NO_INDEX;
    dup.a = LANG_IR_NO_INDEX;
    dup.b = LANG_IR_NO_INDEX;
    dup.line = root->line;
    dup.col = root->col;
    LangIrInstr store;
    memset(&store, 0, sizeof(store));
    store.op = LIR_STORE_LOCAL;
    store.type = lp->t;
    store.a = temp;
    store.line = root->line;
    store.col = root->col;
    if (affine_buf_push(buf, &add) != 0 ||
        affine_buf_push(buf, &dup) != 0 ||
        affine_buf_push(buf, &store) != 0) {
      return -1;
    }
  }
  return 0;
}

/* Proof-gated path for literal initial values and limits: no code is
 * duplicated and each accumulator lives in a $aff temporary updated once at
 * the latch. Returns 1 when applied, 0 when this loop stays unchanged, -1 on
 * allocation failure. */
static int affine_static_loop(LangIrModule *m, LangIrFunction *fn,
                              const AffineLoop *lp, AffineCand *cands,
                              size_t n_cands, LangIrOptimizeStats *st) {
  uint32_t t = lp->t;
  CVal cur = lp->init;
  CVal final_iv;
  memset(&final_iv, 0, sizeof(final_iv));
  size_t count = 0u;
  int reject = 0;
  while (count <= AFFINE_MAX_ITERS) {
    int cmp_true = 0;
    if (!unroll_eval_cmp(m, lp->cmp, t, &cur, &lp->limit, &cmp_true)) {
      reject = 1;
      break;
    }
    int enter = lp->cond_op == LIR_JZ ? cmp_true : !cmp_true;
    if (!enter) {
      final_iv = cur;
      break;
    }
    if (count >= AFFINE_MAX_ITERS) {
      reject = 1;
      break;
    }
    CVal next;
    if (!unroll_eval_step(m, lp->step_op, t, &cur, &lp->step, &next)) {
      reject = 1;
      break;
    }
    cur = next;
    count++;
  }
  if (reject || count == 0u) {
    return 0;
  }
  (void)final_iv;
  size_t n_valid = 0;
  for (size_t ci = 0; ci < n_cands; ci++) {
    const AffineIv *civ = &lp->ivs[cands[ci].var_index];
    if (cands[ci].sym_mult_local >= 0 || !civ->have_init) {
      continue;
    }
    CVal k = cands[ci].k;
    CVal delta;
    CVal prod;
    if (!affine_delta_for_iv(m, civ, &k, &delta)) {
      continue;
    }
    (void)delta;
    CVal v = civ->init;
    int valid = 1;
    for (size_t it = 0; valid && it < count; it++) {
      if (!unroll_eval_step(m, LIR_MUL, civ->type, &v, &k, &prod)) {
        valid = 0;
        break;
      }
      CVal next;
      if (!unroll_eval_step(m, civ->step_op, civ->type, &v, &civ->step,
                            &next)) {
        valid = 0;
        break;
      }
      v = next;
    }
    if (valid && !unroll_eval_step(m, LIR_MUL, civ->type, &v, &k, &prod)) {
      valid = 0;
    }
    if (!valid) {
      continue;
    }
    cands[ci].temp_local = -2;
    n_valid++;
  }
  if (n_valid == 0u) {
    return 0;
  }
  uint32_t *temps = (uint32_t *)malloc(n_valid * sizeof(uint32_t));
  size_t *rep = (size_t *)malloc(n_valid * sizeof(size_t));
  if (temps == NULL || rep == NULL) {
    free(temps);
    free(rep);
    return -1;
  }
  size_t n_temps = 0;
  for (size_t ci = 0; ci < n_cands; ci++) {
    if (cands[ci].temp_local != -2) {
      continue;
    }
    int found = -1;
    for (size_t k = 0; k < n_temps; k++) {
      const AffineCand *r = &cands[rep[k]];
      if (affine_cand_same_key(r, &cands[ci])) {
        found = (int)k;
        break;
      }
    }
    if (found >= 0) {
      cands[ci].temp_local = (int)temps[found];
    } else {
      size_t old_nl = fn->n_locals;
      LangIrLocal *grown =
          (LangIrLocal *)realloc(fn->locals,
                                 (old_nl + 1u) * sizeof(LangIrLocal));
      if (grown == NULL) {
        free(temps);
        free(rep);
        return -1;
      }
      fn->locals = grown;
      char name[64];
      (void)snprintf(name, sizeof(name), "$aff%zu", old_nl);
      char *nm = inline_strdup(name);
      if (nm == NULL) {
        free(temps);
        free(rep);
        return -1;
      }
      fn->locals[old_nl].name = nm;
      fn->locals[old_nl].type = t;
      fn->n_locals = old_nl + 1u;
      temps[n_temps] = (uint32_t)old_nl;
      rep[n_temps] = ci;
      cands[ci].temp_local = (int)old_nl;
      n_temps++;
      if (st != NULL) {
        st->affine_temporaries++;
      }
    }
  }
  size_t n = fn->n_instrs;
  size_t init_count = n_temps * 4u;
  size_t update_count = n_temps * 4u;
  size_t n_nop = 0;
  for (size_t ci = 0; ci < n_cands; ci++) {
    if (cands[ci].temp_local >= 0) {
      n_nop += 2u;
    }
  }
  if (n > SIZE_MAX - init_count - update_count) {
    free(temps);
    free(rep);
    return -1;
  }
  size_t new_n = n - n_nop + init_count + update_count;
  LangIrInstr *ni = (LangIrInstr *)malloc(new_n * sizeof(LangIrInstr));
  if (ni == NULL) {
    free(temps);
    free(rep);
    return -1;
  }
  size_t outn = 0;
  ssize_t *at_load = (ssize_t *)malloc(n * sizeof(ssize_t));
  ssize_t *at_push = (ssize_t *)malloc(n * sizeof(ssize_t));
  ssize_t *at_root = (ssize_t *)malloc(n * sizeof(ssize_t));
  if (at_load == NULL || at_push == NULL || at_root == NULL) {
    free(at_load);
    free(at_push);
    free(at_root);
    free(ni);
    free(temps);
    free(rep);
    return -1;
  }
  for (size_t i = 0; i < n; i++) {
    at_load[i] = -1;
    at_push[i] = -1;
    at_root[i] = -1;
  }
  for (size_t ci = 0; ci < n_cands; ci++) {
    if (cands[ci].temp_local < 0) {
      continue;
    }
    at_load[cands[ci].load_pos] = (ssize_t)ci;
    at_push[cands[ci].push_pos] = (ssize_t)ci;
    at_root[cands[ci].root_pos] = (ssize_t)ci;
  }
  for (size_t i = 0; i < n && outn < new_n; i++) {
    if (i == lp->h) {
      for (size_t k = 0; k < n_temps; k++) {
        const AffineCand *r = &cands[rep[k]];
        LangIrInstr ld;
        memset(&ld, 0, sizeof(ld));
        ld.op = LIR_LOAD_LOCAL;
        ld.type = t;
        ld.a = r->var;
        ld.line = fn->instrs[i].line;
        ld.col = fn->instrs[i].col;
        ni[outn++] = ld;
        CVal kv = r->k;
        LangIrInstr push;
        set_const_instr(&push, &kv, &fn->instrs[i]);
        ni[outn++] = push;
        LangIrInstr mul;
        memset(&mul, 0, sizeof(mul));
        mul.op = LIR_MUL;
        mul.type = t;
        mul.line = fn->instrs[i].line;
        mul.col = fn->instrs[i].col;
        ni[outn++] = mul;
        LangIrInstr sto;
        memset(&sto, 0, sizeof(sto));
        sto.op = LIR_STORE_LOCAL;
        sto.type = t;
        sto.a = temps[k];
        sto.line = fn->instrs[i].line;
        sto.col = fn->instrs[i].col;
        ni[outn++] = sto;
      }
    }
    if (i == lp->latch) {
      for (size_t k = 0; k < n_temps; k++) {
        const AffineCand *r = &cands[rep[k]];
        CVal delta;
        CVal kv = r->k;
        if (!affine_delta_for_iv(m, &lp->ivs[r->var_index], &kv, &delta)) {
          free(at_load);
          free(at_push);
          free(at_root);
          free(ni);
          free(temps);
          free(rep);
          return -1;
        }
        LangIrInstr ld;
        memset(&ld, 0, sizeof(ld));
        ld.op = LIR_LOAD_LOCAL;
        ld.type = t;
        ld.a = temps[k];
        ld.line = fn->instrs[i].line;
        ld.col = fn->instrs[i].col;
        ni[outn++] = ld;
        LangIrInstr push;
        set_const_instr(&push, &delta, &fn->instrs[i]);
        ni[outn++] = push;
        LangIrInstr add;
        memset(&add, 0, sizeof(add));
        add.op = LIR_ADD;
        add.type = t;
        add.line = fn->instrs[i].line;
        add.col = fn->instrs[i].col;
        ni[outn++] = add;
        LangIrInstr sto;
        memset(&sto, 0, sizeof(sto));
        sto.op = LIR_STORE_LOCAL;
        sto.type = t;
        sto.a = temps[k];
        sto.line = fn->instrs[i].line;
        sto.col = fn->instrs[i].col;
        ni[outn++] = sto;
      }
    }
    if (at_load[i] >= 0 || at_push[i] >= 0) {
      continue;
    }
    if (at_root[i] >= 0) {
      const LangIrInstr *orig = &fn->instrs[i];
      LangIrInstr ld;
      memset(&ld, 0, sizeof(ld));
      ld.op = LIR_LOAD_LOCAL;
      ld.type = t;
      ld.a = (uint32_t)cands[at_root[i]].temp_local;
      ld.line = orig->line;
      ld.col = orig->col;
      ni[outn++] = ld;
      continue;
    }
    ni[outn++] = fn->instrs[i];
  }
  free(at_load);
  free(at_push);
  free(at_root);
  if (outn != new_n) {
    free(ni);
    free(temps);
    free(rep);
    return -1;
  }
  free(fn->instrs);
  fn->instrs = ni;
  fn->n_instrs = new_n;
  size_t replaced = 0;
  for (size_t ci = 0; ci < n_cands; ci++) {
    if (cands[ci].temp_local >= 0) {
      replaced++;
    }
  }
  if (st != NULL) {
    st->affine_strength_reductions += replaced;
    for (size_t ci = 0; ci < n_cands; ci++) {
      if (cands[ci].temp_local < 0) {
        continue;
      }
      if (cands[ci].var != lp->iv) {
        st->affine_derived_reductions++;
      }
      if (cands[ci].sym_mult_local >= 0) {
        st->affine_symbolic_reductions++;
      }
    }
    for (size_t k = 0; k < lp->n_ivs; k++) {
      if (lp->ivs[k].multiply_derived) {
        st->affine_multiply_derived_ivs++;
        int bidx = affine_find_iv(lp->ivs, lp->n_ivs,
                                  lp->ivs[k].derived_base);
        if (bidx >= 0 && lp->ivs[bidx].multiply_derived) {
          st->affine_derived_chains++;
        }
      }
    }
  }
  free(temps);
  free(rep);
  return 1;
}

static int affine_static_eligible(const AffineLoop *lp,
                                  const AffineCand *cands, size_t n_cands) {
  if (!lp->limit_is_literal || !lp->have_init) {
    return 0;
  }
  for (size_t ci = 0; ci < n_cands; ci++) {
    if (cands[ci].sym_mult_local >= 0 ||
        !lp->ivs[cands[ci].var_index].have_init) {
      return 0;
    }
  }
  return 1;
}

/* Literal-bounded affine loops use the proof-gated latch recurrence path. */
static int affine_sr_once(LangIrModule *m, size_t fi, LangIrFunction *fn,
                          LangIrOptimizeStats *st) {
  (void)fi;
  for (size_t h = 0; h < fn->n_instrs; h++) {
    if (fn->instrs[h].op != LIR_LABEL) {
      continue;
    }
    AffineLoop lp;
    AffineCand *cands = NULL;
    size_t n_cands = 0;
    int mr = affine_match_loop(m, fn, h, &lp, &cands, &n_cands);
    if (mr < 0) {
      return -1;
    }
    if (mr == 0) {
      continue;
    }
    if (!affine_static_eligible(&lp, cands, n_cands)) {
      free(cands);
      continue;
    }
    int rc = affine_static_loop(m, fn, &lp, cands, n_cands, st);
    free(cands);
    if (rc != 0) {
      return rc;
    }
  }
  return 0;
}

/* Exact peeled path for loops with a non-literal initial value or limit. */
static int affine_peel_once(LangIrModule *m, size_t fi, LangIrFunction *fn,
                            LangIrOptimizeStats *st) {
  (void)fi;
  for (size_t h = 0; h < fn->n_instrs; h++) {
    if (fn->instrs[h].op != LIR_LABEL) {
      continue;
    }
    AffineLoop lp;
    AffineCand *cands = NULL;
    size_t n_cands = 0;
    int mr = affine_match_loop(m, fn, h, &lp, &cands, &n_cands);
    if (mr < 0) {
      return -1;
    }
    if (mr == 0) {
      continue;
    }
    if (affine_static_eligible(&lp, cands, n_cands)) {
      free(cands);
      continue;
    }
    if (!is_signed_type(lp.t)) {
      free(cands);
      continue;
    }
    CVal *deltas = (CVal *)calloc(n_cands == 0u ? 1u : n_cands,
                                  sizeof(CVal));
    if (deltas == NULL) {
      free(cands);
      return -1;
    }
    size_t n_valid = 0;
    for (size_t ci = 0; ci < n_cands; ci++) {
      if (cands[ci].sym_mult_local >= 0) {
        cands[ci].group = -2;
        n_valid++;
      } else if (affine_delta_for_iv(m, &lp.ivs[cands[ci].var_index],
                                      &cands[ci].k, &deltas[ci])) {
        cands[ci].group = -2;
        n_valid++;
      } else {
        cands[ci].group = -1;
      }
    }
    if (n_valid == 0u) {
      free(deltas);
      free(cands);
      continue;
    }
    size_t *rep = (size_t *)malloc(n_valid * sizeof(size_t));
    if (rep == NULL) {
      free(deltas);
      free(cands);
      return -1;
    }
    size_t n_temps = 0;
    for (size_t ci = 0; ci < n_cands; ci++) {
      if (cands[ci].group != -2) {
        continue;
      }
      int found = -1;
      for (size_t k = 0; k < n_temps; k++) {
        if (affine_cand_same_key(&cands[rep[k]], &cands[ci])) {
          found = (int)k;
          break;
        }
      }
      if (found >= 0) {
        cands[ci].group = found;
      } else {
        cands[ci].group = (int)n_temps;
        rep[n_temps] = ci;
        n_temps++;
      }
    }
    unsigned char *group_first = (unsigned char *)calloc(n_temps, 1u);
    if (group_first == NULL) {
      free(rep);
      free(deltas);
      free(cands);
      return -1;
    }
    for (size_t ci = 0; ci < n_cands; ci++) {
      if (cands[ci].group < 0) {
        continue;
      }
      size_t g = (size_t)cands[ci].group;
      if (group_first[g] == 0u) {
        cands[ci].is_first = 1;
        group_first[g] = 1u;
      }
    }
    size_t old_nl = fn->n_locals;
    size_t new_nl = old_nl + n_temps;
    if (n_temps > SIZE_MAX / sizeof(LangIrLocal) - old_nl) {
      free(group_first);
      free(rep);
      free(deltas);
      free(cands);
      return -1;
    }
    LangIrLocal *new_locals =
        (LangIrLocal *)malloc((new_nl == 0u ? 1u : new_nl) *
                              sizeof(LangIrLocal));
    if (new_locals == NULL) {
      free(group_first);
      free(rep);
      free(deltas);
      free(cands);
      return -1;
    }
    if (old_nl > 0u) {
      memcpy(new_locals, fn->locals, old_nl * sizeof(LangIrLocal));
    }
    size_t named = 0;
    for (size_t k = 0; k < n_temps; k++) {
      char name[64];
      (void)snprintf(name, sizeof(name), "$aff%zu", old_nl + k);
      char *nm = inline_strdup(name);
      if (nm == NULL) {
        for (size_t j = 0; j < named; j++) {
          free(new_locals[old_nl + j].name);
        }
        free(new_locals);
        free(group_first);
        free(rep);
        free(deltas);
        free(cands);
        return -1;
      }
      new_locals[old_nl + k].name = nm;
      new_locals[old_nl + k].type = lp.t;
      named++;
    }
    size_t n = fn->n_instrs;
    ssize_t *at_load = (ssize_t *)malloc(n * sizeof(ssize_t));
    ssize_t *at_push = (ssize_t *)malloc(n * sizeof(ssize_t));
    ssize_t *at_root = (ssize_t *)malloc(n * sizeof(ssize_t));
    if (at_load == NULL || at_push == NULL || at_root == NULL) {
      free(at_load);
      free(at_push);
      free(at_root);
      for (size_t j = 0; j < named; j++) {
        free(new_locals[old_nl + j].name);
      }
      free(new_locals);
      free(group_first);
      free(rep);
      free(deltas);
      free(cands);
      return -1;
    }
    for (size_t i = 0; i < n; i++) {
      at_load[i] = -1;
      at_push[i] = -1;
      at_root[i] = -1;
    }
    for (size_t ci = 0; ci < n_cands; ci++) {
      if (cands[ci].group < 0) {
        continue;
      }
      at_load[cands[ci].load_pos] = (ssize_t)ci;
      at_push[cands[ci].push_pos] = (ssize_t)ci;
      at_root[cands[ci].root_pos] = (ssize_t)ci;
    }
    AffineInstrBuf buf;
    memset(&buf, 0, sizeof(buf));
    int oom = 0;
    for (size_t i = 0; i < lp.h && !oom; i++) {
      oom = affine_buf_push(&buf, &fn->instrs[i]) != 0;
    }
    for (size_t i = lp.cond_start; i <= lp.cond_end && !oom; i++) {
      oom = affine_buf_push(&buf, &fn->instrs[i]) != 0;
    }
    if (!oom) {
      oom = affine_emit_body(&buf, fn, &lp, cands, at_load, at_push, at_root,
                             deltas, old_nl, 1) != 0;
    }
    if (!oom) {
      oom = affine_buf_push(&buf, &fn->instrs[lp.latch]) != 0;
    }
    if (!oom) {
      oom = affine_buf_push(&buf, &fn->instrs[lp.h]) != 0;
    }
    for (size_t i = lp.cond_start; i <= lp.cond_end && !oom; i++) {
      oom = affine_buf_push(&buf, &fn->instrs[i]) != 0;
    }
    if (!oom) {
      oom = affine_emit_body(&buf, fn, &lp, cands, at_load, at_push, at_root,
                             deltas, old_nl, 0) != 0;
    }
    if (!oom) {
      oom = affine_buf_push(&buf, &fn->instrs[lp.latch]) != 0;
    }
    for (size_t i = lp.latch + 1u; i < n && !oom; i++) {
      oom = affine_buf_push(&buf, &fn->instrs[i]) != 0;
    }
    free(at_load);
    free(at_push);
    free(at_root);
    free(group_first);
    free(rep);
    if (oom) {
      free(buf.items);
      for (size_t j = 0; j < named; j++) {
        free(new_locals[old_nl + j].name);
      }
      free(new_locals);
      free(deltas);
      free(cands);
      return -1;
    }
    free(fn->instrs);
    fn->instrs = buf.items;
    fn->n_instrs = buf.count;
    free(fn->locals);
    fn->locals = new_locals;
    fn->n_locals = new_nl;
    if (st != NULL) {
      st->affine_temporaries += n_temps;
      st->affine_strength_reductions += n_valid;
      st->affine_peeled_loops++;
      for (size_t ci = 0; ci < n_cands; ci++) {
        if (cands[ci].group < 0) {
          continue;
        }
        if (cands[ci].var != lp.iv) {
          st->affine_derived_reductions++;
        }
        if (cands[ci].sym_mult_local >= 0) {
          st->affine_symbolic_reductions++;
        }
      }
      for (size_t k = 0; k < lp.n_ivs; k++) {
        if (lp.ivs[k].multiply_derived) {
          st->affine_multiply_derived_ivs++;
          int bidx = affine_find_iv(lp.ivs, lp.n_ivs,
                                    lp.ivs[k].derived_base);
          if (bidx >= 0 && lp.ivs[bidx].multiply_derived) {
            st->affine_derived_chains++;
          }
        }
      }
    }
    free(deltas);
    free(cands);
    return 1;
  }
  return 0;
}

static int affine_sr_pass(LangIrModule *mod, LangIrOptimizeStats *st) {
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn_has_alias_ops(fn)) {
      continue;
    }
    for (int attempt = 0; attempt < 32; attempt++) {
      int rc = affine_sr_once(mod, fi, fn, st);
      if (rc < 0) {
        return -1;
      }
      if (rc == 0) {
        rc = affine_peel_once(mod, fi, fn, st);
        if (rc < 0) {
          return -1;
        }
      }
      if (rc == 0) {
        break;
      }
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* 2x partial counted-loop unrolling (-O2/-O3)                            */
/* ---------------------------------------------------------------------- */

/* Loops whose trip count is a literal constant too large for full unrolling
 * are unrolled by a factor of two instead. The transformation clones the
 * straight-line body and latch increment twice and keeps one header
 * comparison per pair (an odd prologue iteration is peeled before the loop
 * header). Every intermediate increment remains present at its original
 * position, so exact R0002/R0003 trap order is preserved; only provably true
 * intermediate loop conditions are removed. */

#define LOOP_UNROLL2_MAX_TRIP 1024u

/* Returns 1 and applies 2x unrolling, 0 when no eligible loop, -1 on OOM. */
static int loop_unroll2_once(LangIrModule *m, LangIrFunction *fn,
                             LangIrOptimizeStats *st) {
  size_t n = fn->n_instrs;
  if (n < 8u || fn->n_labels == 0u) {
    return 0;
  }
  size_t nl = fn->n_locals;
  for (size_t h = 0; h < n; h++) {
    const LangIrInstr *hdr = &fn->instrs[h];
    if (hdr->op != LIR_LABEL || hdr->a >= fn->n_labels) {
      continue;
    }
    uint32_t loop_label = hdr->a;
    if (h + 7u >= n) {
      continue;
    }
    size_t p = h + 1u;
    if (fn->instrs[p].op != LIR_LOAD_LOCAL) {
      continue;
    }
    uint32_t iv = fn->instrs[p].a;
    if (iv >= nl) {
      continue;
    }
    uint32_t t = fn->locals[iv].type;
    if (!is_integer_type(t) || fn->instrs[p].type != t) {
      continue;
    }
    CVal limit;
    if (!unroll_int_literal(&fn->instrs[p + 1u], t, &limit)) {
      continue;
    }
    LangIrOp cmp = fn->instrs[p + 2u].op;
    if ((cmp != LIR_LT && cmp != LIR_LE && cmp != LIR_GT &&
         cmp != LIR_GE && cmp != LIR_EQ && cmp != LIR_NE) ||
        fn->instrs[p + 2u].type != t) {
      continue;
    }
    LangIrOp cond_op = fn->instrs[p + 3u].op;
    if (cond_op != LIR_JZ && cond_op != LIR_JNZ) {
      continue;
    }
    uint32_t exit_label = fn->instrs[p + 3u].a;
    size_t cond_end = p + 3u;
    size_t body_start = cond_end + 1u;
    size_t latch = SIZE_MAX;
    int bad_backedge = 0;
    for (size_t i = 0; i < n; i++) {
      LangIrOp op = fn->instrs[i].op;
      if ((op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ) &&
          fn->instrs[i].a == loop_label && i != latch) {
        if (latch != SIZE_MAX || i <= h) {
          bad_backedge = 1;
          break;
        }
        if (op != LIR_JMP) {
          bad_backedge = 1;
          break;
        }
        latch = i;
      }
    }
    if (bad_backedge || latch == SIZE_MAX) {
      continue;
    }
    for (size_t i = h + 1u; i < latch; i++) {
      LangIrOp op = fn->instrs[i].op;
      if ((op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ) &&
          fn->instrs[i].a == loop_label) {
        bad_backedge = 1;
        break;
      }
    }
    if (bad_backedge || latch <= cond_end + 6u) {
      continue;
    }
    if (latch + 1u >= n || fn->instrs[latch + 1u].op != LIR_LABEL ||
        fn->instrs[latch + 1u].a != exit_label) {
      continue;
    }
    size_t q = latch;
    while (q > body_start && fn->instrs[q - 1u].op == LIR_NOP) {
      q--;
    }
    if (q < body_start + 6u) {
      continue;
    }
    size_t inc_start = q - 6u;
    const LangIrInstr *inc = &fn->instrs[inc_start];
    const LangIrInstr *step_push = &fn->instrs[inc_start + 1u];
    const LangIrInstr *step_op = &fn->instrs[inc_start + 2u];
    const LangIrInstr *dup = &fn->instrs[inc_start + 3u];
    const LangIrInstr *store = &fn->instrs[inc_start + 4u];
    const LangIrInstr *pop = &fn->instrs[inc_start + 5u];
    CVal step;
    if (inc->op != LIR_LOAD_LOCAL || inc->a != iv || inc->type != t ||
        !unroll_int_literal(step_push, t, &step) ||
        (step_op->op != LIR_ADD && step_op->op != LIR_SUB) ||
        step_op->type != t || dup->op != LIR_DUP ||
        store->op != LIR_STORE_LOCAL || store->a != iv || store->type != t ||
        pop->op != LIR_POP) {
      continue;
    }
    int body_ok = 1;
    size_t per_iter = 0u;
    for (size_t i = body_start; i < inc_start; i++) {
      LangIrOp op = fn->instrs[i].op;
      if (op == LIR_LABEL || op == LIR_JMP || op == LIR_JZ ||
          op == LIR_JNZ || op == LIR_RET) {
        body_ok = 0;
        break;
      }
      if (op == LIR_STORE_LOCAL && fn->instrs[i].a == iv) {
        body_ok = 0;
        break;
      }
      if (op != LIR_NOP) {
        per_iter++;
      }
    }
    if (!body_ok || per_iter == 0u || per_iter > LOOP_UNROLL_MAX_BODY) {
      continue;
    }
    size_t pre_start = h;
    while (pre_start > 0) {
      LangIrOp op = fn->instrs[pre_start - 1u].op;
      if (op == LIR_LABEL || op == LIR_JMP || op == LIR_JZ ||
          op == LIR_JNZ || op == LIR_RET) {
        break;
      }
      pre_start--;
    }
    if (pre_start >= h) {
      continue;
    }
    size_t sp = SIZE_MAX;
    for (size_t i = h; i > pre_start; i--) {
      const LangIrInstr *in_i = &fn->instrs[i - 1u];
      if (in_i->op == LIR_STORE_LOCAL && in_i->a == iv) {
        sp = i - 1u;
        break;
      }
    }
    if (sp == SIZE_MAX) {
      continue;
    }
    CVal init;
    int have_init = 0;
    if (sp > pre_start && unroll_int_literal(&fn->instrs[sp - 1u], t, &init)) {
      have_init = 1;
    } else if (sp >= pre_start + 2u && sp + 1u < h &&
               fn->instrs[sp - 1u].op == LIR_DUP &&
               fn->instrs[sp + 1u].op == LIR_POP &&
               unroll_int_literal(&fn->instrs[sp - 2u], t, &init)) {
      have_init = 1;
    }
    if (!have_init) {
      continue;
    }
    CVal cur = init;
    size_t count = 0u;
    int reject = 0;
    for (;;) {
      int cmp_true = 0;
      if (!unroll_eval_cmp(m, cmp, t, &cur, &limit, &cmp_true)) {
        reject = 1;
        break;
      }
      int enter = cond_op == LIR_JZ ? cmp_true : !cmp_true;
      if (!enter) {
        break;
      }
      if (count >= LOOP_UNROLL2_MAX_TRIP) {
        reject = 1;
        break;
      }
      CVal next;
      if (!unroll_eval_step(m, step_op->op, t, &cur, &step, &next)) {
        reject = 1;
        break;
      }
      count++;
      cur = next;
    }
    if (reject || count <= LOOP_UNROLL_MAX_ITERS || count < 2u) {
      continue;
    }
    size_t peel = count & 1u;
    size_t pairs = count / 2u;
    size_t peeled_len = peel != 0u ? per_iter + 6u : 0u;
    size_t pair_body_len = per_iter * 2u + 12u;
    size_t kept_cond = cond_end - h + 1u;
    size_t repl_len = peeled_len + kept_cond + pair_body_len + 1u;
    size_t removed = latch - h + 1u;
    if (removed > n || n - removed > SIZE_MAX - repl_len) {
      continue;
    }
    size_t new_n = n - removed + repl_len;
    if (new_n > LOOP_UNROLL_MAX_FUNC) {
      continue;
    }
    LangIrInstr *ni =
        (LangIrInstr *)malloc(new_n * sizeof(LangIrInstr));
    if (ni == NULL) {
      return -1;
    }
    size_t out = 0u;
    for (size_t i = 0; i < h; i++) {
      ni[out++] = fn->instrs[i];
    }
    /* Peel one leading iteration when the trip count is odd. The header
     * comparison is statically true here and has no side effects. */
    if (peel != 0u) {
      for (size_t i = body_start; i < inc_start; i++) {
        if (fn->instrs[i].op != LIR_NOP) {
          ni[out++] = fn->instrs[i];
        }
      }
      for (size_t i = inc_start; i < inc_start + 6u; i++) {
        ni[out++] = fn->instrs[i];
      }
    }
    for (size_t i = h; i <= cond_end; i++) {
      ni[out++] = fn->instrs[i];
    }
    for (int pair_half = 0; pair_half < 2; pair_half++) {
      for (size_t i = body_start; i < inc_start; i++) {
        if (fn->instrs[i].op != LIR_NOP) {
          ni[out++] = fn->instrs[i];
        }
      }
      for (size_t i = inc_start; i < inc_start + 6u; i++) {
        ni[out++] = fn->instrs[i];
      }
    }
    ni[out++] = fn->instrs[latch];
    for (size_t i = latch + 1u; i < n; i++) {
      ni[out++] = fn->instrs[i];
    }
    if (out != new_n) {
      free(ni);
      return -1;
    }
    free(fn->instrs);
    fn->instrs = ni;
    fn->n_instrs = new_n;
    if (st != NULL) {
      st->loops_partially_unrolled++;
      st->loop_partial_unroll_pairs += pairs;
      if (new_n > n) {
        st->loop_partial_unroll_instrs_added += new_n - n;
      }
    }
    return 1;
  }
  return 0;
}

static int loop_unroll2_pass(LangIrModule *mod, LangIrOptimizeStats *st) {
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn_has_alias_ops(fn)) {
      continue;
    }
    for (int attempt = 0; attempt < 16; attempt++) {
      int rc = loop_unroll2_once(mod, fn, st);
      if (rc < 0) {
        return -1;
      }
      if (rc == 0) {
        break;
      }
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Safe loop-invariant pure-expression hoisting (-O2/-O3)                 */
/* ---------------------------------------------------------------------- */

#define HOIST_STACK_MAX 512

typedef struct HoistNode {
  int valid;
  size_t start;
  size_t end;
  int invariant;
  uint32_t type;
} HoistNode;

typedef struct HoistStack {
  HoistNode nodes[HOIST_STACK_MAX];
  size_t depth;
} HoistStack;

static HoistNode hoist_invalid_node(void) {
  HoistNode n;
  memset(&n, 0, sizeof(n));
  return n;
}

static HoistNode hoist_pop(HoistStack *s) {
  if (s->depth == 0) {
    return hoist_invalid_node();
  }
  s->depth--;
  return s->nodes[s->depth];
}

static void hoist_push(HoistStack *s, HoistNode n) {
  if (s->depth >= HOIST_STACK_MAX) {
    s->depth = 0;
    return;
  }
  s->nodes[s->depth++] = n;
}

static int is_nontrap_compare_type(uint32_t t) {
  return t == LIR_T_BOOL || is_integer_type(t) || t == LIR_T_F64 ||
         t == LIR_T_STR;
}

static int is_nontrap_pure_binop(LangIrOp op, uint32_t t) {
  switch (op) {
    case LIR_BITAND:
    case LIR_BITOR:
    case LIR_BITXOR:
      return is_integer_type(t);
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
      return is_nontrap_compare_type(t);
    default:
      return 0;
  }
}

/* Scan region (header_pos, region_end] for the earliest contiguous
 * self-contained pure non-trapping loop-invariant expression of >= 2
 * instructions. Returns 1 and fills out params when found. */
static int hoist_find_candidate(const LangIrFunction *fn,
                                const unsigned char *written, size_t header_pos,
                                size_t region_end, size_t *out_start,
                                size_t *out_end, uint32_t *out_type) {
  HoistStack st;
  memset(&st, 0, sizeof(st));
  for (size_t i = header_pos + 1u; i <= region_end && i < fn->n_instrs;
       i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_NOP) {
      continue;
    }
    if (in->op == LIR_LABEL) {
      st.depth = 0;
      continue;
    }
    if (is_literal_push(in->op)) {
      HoistNode node;
      memset(&node, 0, sizeof(node));
      node.valid = 1;
      node.start = i;
      node.end = i;
      node.invariant = 1;
      node.type = in->type;
      hoist_push(&st, node);
      continue;
    }
    if (in->op == LIR_LOAD_LOCAL) {
      HoistNode node;
      memset(&node, 0, sizeof(node));
      if (in->a < fn->n_locals) {
        node.valid = 1;
        node.start = i;
        node.end = i;
        node.invariant = written[in->a] == 0;
        node.type = in->type;
      }
      hoist_push(&st, node);
      continue;
    }
    if (in->op == LIR_NOT || in->op == LIR_BITNOT) {
      HoistNode child = hoist_pop(&st);
      HoistNode node;
      memset(&node, 0, sizeof(node));
      int ok = child.valid && child.end + 1u == i && child.invariant;
      if (in->op == LIR_BITNOT && !is_integer_type(in->type)) {
        ok = 0;
      }
      if (in->op == LIR_NOT && in->type != LIR_T_BOOL) {
        ok = 0;
      }
      if (ok) {
        node.valid = 1;
        node.start = child.start;
        node.end = i;
        node.invariant = 1;
        node.type = in->type;
        if (node.end > node.start && node.start > header_pos &&
            node.type != LANG_IR_NO_INDEX && node.type != LIR_T_VOID) {
          *out_start = node.start;
          *out_end = node.end;
          *out_type = node.type;
          return 1;
        }
      }
      hoist_push(&st, node);
      continue;
    }
    if (is_nontrap_pure_binop(in->op, in->type)) {
      HoistNode right = hoist_pop(&st);
      HoistNode left = hoist_pop(&st);
      HoistNode node;
      memset(&node, 0, sizeof(node));
      int ok = left.valid && right.valid && left.invariant &&
               right.invariant && left.end + 1u == right.start &&
               right.end + 1u == i && left.type == right.type &&
               left.type != LANG_IR_NO_INDEX && left.type != LIR_T_VOID;
      if (ok) {
        int is_cmp = in->op == LIR_EQ || in->op == LIR_NE ||
                     in->op == LIR_LT || in->op == LIR_LE ||
                     in->op == LIR_GT || in->op == LIR_GE;
        node.valid = 1;
        node.start = left.start;
        node.end = i;
        node.invariant = 1;
        node.type = is_cmp ? LIR_T_BOOL : in->type;
        if (node.end > node.start && node.start > header_pos &&
            node.type != LANG_IR_NO_INDEX && node.type != LIR_T_VOID) {
          *out_start = node.start;
          *out_end = node.end;
          *out_type = node.type;
          return 1;
        }
      }
      hoist_push(&st, node);
      continue;
    }
    if (in->op == LIR_DUP) {
      uint32_t ty = LANG_IR_NO_INDEX;
      if (st.depth > 0) {
        ty = st.nodes[st.depth - 1u].type;
        st.nodes[st.depth - 1u].valid = 0;
        st.nodes[st.depth - 1u].invariant = 0;
      }
      HoistNode node;
      memset(&node, 0, sizeof(node));
      node.type = ty;
      hoist_push(&st, node);
      continue;
    }
    /* Any other instruction may consume/produce an unknown stack shape or
     * have side effects; break the expression chain conservatively. */
    st.depth = 0;
  }
  return 0;
}

/* Apply one hoist: insert a fresh preheader label, copied expression and
 * temporary store before the loop header, replace the body slice with a load
 * of the temporary, and retarget external jumps to the header at the new
 * preheader label (backedges keep targeting the header itself). */
static int hoist_apply(LangIrFunction *fn, size_t header_pos,
                       uint32_t header_label, size_t slice_start,
                       size_t slice_end, uint32_t type) {
  size_t n = fn->n_instrs;
  if (fn->n_labels == UINT32_MAX || n > SIZE_MAX - 3u) {
    return -1;
  }
  uint32_t new_label = fn->n_labels;
  size_t temp_idx = fn->n_locals;
  size_t new_n = n + 3u;
  LangIrInstr *ni = (LangIrInstr *)malloc(new_n * sizeof(LangIrInstr));
  if (ni == NULL) {
    return -1;
  }
  size_t out = 0;
  for (size_t i = 0; i < header_pos; i++) {
    LangIrInstr copy = fn->instrs[i];
    if ((copy.op == LIR_JMP || copy.op == LIR_JZ || copy.op == LIR_JNZ) &&
        copy.a == header_label) {
      copy.a = new_label;
    }
    ni[out++] = copy;
  }
  LangIrInstr label;
  memset(&label, 0, sizeof(label));
  label.op = LIR_LABEL;
  label.type = LANG_IR_NO_INDEX;
  label.a = new_label;
  label.line = fn->instrs[header_pos].line;
  label.col = fn->instrs[header_pos].col;
  ni[out++] = label;
  for (size_t i = slice_start; i <= slice_end; i++) {
    ni[out++] = fn->instrs[i];
  }
  LangIrInstr store;
  memset(&store, 0, sizeof(store));
  store.op = LIR_STORE_LOCAL;
  store.type = type;
  store.a = (uint32_t)temp_idx;
  store.line = fn->instrs[slice_end].line;
  store.col = fn->instrs[slice_end].col;
  ni[out++] = store;
  for (size_t i = header_pos; i < slice_start; i++) {
    ni[out++] = fn->instrs[i];
  }
  LangIrInstr load;
  memset(&load, 0, sizeof(load));
  load.op = LIR_LOAD_LOCAL;
  load.type = type;
  load.a = (uint32_t)temp_idx;
  load.line = fn->instrs[slice_start].line;
  load.col = fn->instrs[slice_start].col;
  ni[out++] = load;
  for (size_t i = slice_end + 1u; i < n; i++) {
    ni[out++] = fn->instrs[i];
  }
  if (out != new_n) {
    free(ni);
    return -1;
  }
  char *name = (char *)malloc(32u);
  if (name == NULL) {
    free(ni);
    return -1;
  }
  (void)snprintf(name, 32u, "$licm%zu", temp_idx);
  LangIrLocal *nloc = (LangIrLocal *)realloc(
      fn->locals, (fn->n_locals + 1u) * sizeof(LangIrLocal));
  if (nloc == NULL) {
    free(name);
    free(ni);
    return -1;
  }
  nloc[fn->n_locals].name = name;
  nloc[fn->n_locals].type = type;
  fn->locals = nloc;
  fn->n_locals++;
  free(fn->instrs);
  fn->instrs = ni;
  fn->n_instrs = new_n;
  fn->n_labels++;
  return 0;
}

/* Returns 1 when a hoist was applied, 0 when none found, -1 on allocation
 * failure. */
static int loop_hoist_once(LangIrFunction *fn, LangIrOptimizeStats *st) {
  size_t n = fn->n_instrs;
  size_t nl = fn->n_locals;
  if (n == 0 || fn->n_labels == 0 || nl > 4096u) {
    return 0;
  }
  size_t nlabs = (size_t)fn->n_labels;
  uint32_t *label_pos = (uint32_t *)malloc(nlabs * sizeof(uint32_t));
  unsigned char *written = (unsigned char *)calloc(nl == 0 ? 1u : nl, 1u);
  if (label_pos == NULL || written == NULL) {
    free(label_pos);
    free(written);
    return -1;
  }
  for (size_t l = 0; l < nlabs; l++) {
    label_pos[l] = LANG_IR_NO_INDEX;
  }
  for (size_t i = 0; i < n; i++) {
    if (fn->instrs[i].op == LIR_LABEL &&
        fn->instrs[i].a < fn->n_labels) {
      label_pos[fn->instrs[i].a] = (uint32_t)i;
    }
  }
  int result = 0;
  for (uint32_t l = 0; l < fn->n_labels && result == 0; l++) {
    uint32_t h = label_pos[l];
    if (h == LANG_IR_NO_INDEX || h >= n) {
      continue;
    }
    int has_backedge = 0;
    size_t region_end = 0;
    for (size_t p = (size_t)h + 1u; p < n; p++) {
      LangIrOp op = fn->instrs[p].op;
      if ((op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ) &&
          fn->instrs[p].a == l) {
        has_backedge = 1;
        if (p > region_end) {
          region_end = p;
        }
      }
    }
    if (!has_backedge) {
      continue;
    }
    int external_entry = 0;
    for (size_t p = 0; p < n && !external_entry; p++) {
      LangIrOp op = fn->instrs[p].op;
      if (op != LIR_JMP && op != LIR_JZ && op != LIR_JNZ) {
        continue;
      }
      uint32_t tgt = fn->instrs[p].a;
      if (tgt >= fn->n_labels) {
        continue;
      }
      uint32_t tp = label_pos[tgt];
      if (tp == LANG_IR_NO_INDEX) {
        continue;
      }
      if (tp > h && tp <= region_end && (p < h || p > region_end)) {
        external_entry = 1;
      }
    }
    if (external_entry) {
      continue;
    }
    memset(written, 0, nl == 0 ? 1u : nl);
    for (size_t p = h; p <= region_end; p++) {
      const LangIrInstr *in = &fn->instrs[p];
      if (in->op == LIR_STORE_LOCAL && in->a < fn->n_locals) {
        written[in->a] = 1;
      }
    }
    size_t cs = 0;
    size_t ce = 0;
    uint32_t ctype = LANG_IR_NO_INDEX;
    if (hoist_find_candidate(fn, written, (size_t)h, region_end, &cs, &ce,
                             &ctype)) {
      int rc = hoist_apply(fn, (size_t)h, l, cs, ce, ctype);
      if (rc != 0) {
        free(label_pos);
        free(written);
        return -1;
      }
      if (st != NULL) {
        st->loop_invariant_hoisted++;
      }
      result = 1;
    }
  }
  free(label_pos);
  free(written);
  return result;
}

static int loop_hoist_pass(LangIrModule *mod, LangIrOptimizeStats *st) {
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn_has_alias_ops(fn)) {
      continue;
    }
    for (int attempt = 0; attempt < 64; attempt++) {
      int rc = loop_hoist_once(fn, st);
      if (rc < 0) {
        return -1;
      }
      if (rc == 0) {
        break;
      }
    }
  }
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

/* ---------------------------------------------------------------------- */
/* Scalar replacement of local struct aggregates                          */
/* ---------------------------------------------------------------------- */

static int sra_scalar_field_type(const LangIrModule *mod, uint32_t t) {
  if (t >= mod->n_types) {
    return 0;
  }
  switch (mod->types[t].kind) {
    case LIR_T_BOOL:
    case LIR_T_I32:
    case LIR_T_I64:
    case LIR_T_U32:
    case LIR_T_U64:
    case LIR_T_F64:
    case LIR_T_STR:
    case LIR_T_FN:
      return 1;
    default:
      return 0;
  }
}

static int sra_const_index(const LangIrInstr *in, int64_t *out) {
  switch (in->op) {
    case LIR_PUSH_I32:
      *out = (int64_t)(int32_t)in->i64;
      return 1;
    case LIR_PUSH_I64:
      *out = in->i64;
      return 1;
    case LIR_PUSH_U32:
      *out = (int64_t)(uint32_t)in->u64;
      return 1;
    case LIR_PUSH_U64:
      if (in->u64 > (uint64_t)INT64_MAX) {
        return 0;
      }
      *out = (int64_t)in->u64;
      return 1;
    default:
      return 0;
  }
}

/* Recursively validate that a local aggregate can eventually be split into
 * scalar leaf locals. Rejects recursive/cyclic shapes and caps the total
 * number of scalar leaves so the fixed-size pass stays bounded. */
static int sra_type_ok(const LangIrModule *mod, uint32_t t, unsigned depth,
                       const uint32_t *stack, unsigned nstack,
                       size_t *leaves) {
  if (t >= mod->n_types || depth > 8u || *leaves > 16u) {
    return 0;
  }
  if (sra_scalar_field_type(mod, t)) {
    (*leaves)++;
    return *leaves <= 16u;
  }
  const LangIrType *ty = &mod->types[t];
  if (ty->kind != LIR_T_STRUCT && ty->kind != LIR_T_ARRAY) {
    return 0;
  }
  for (unsigned i = 0; i < nstack; i++) {
    if (stack[i] == t) {
      return 0;
    }
  }
  if (nstack >= 16u) {
    return 0;
  }
  uint32_t next[16];
  for (unsigned i = 0; i < nstack; i++) {
    next[i] = stack[i];
  }
  next[nstack] = t;
  if (ty->kind == LIR_T_ARRAY) {
    if (ty->len <= 0 || ty->len > 16) {
      return 0;
    }
    for (int64_t k = 0; k < ty->len; k++) {
      if (!sra_type_ok(mod, ty->elem, depth + 1u, next, nstack + 1u,
                       leaves)) {
        return 0;
      }
    }
    return 1;
  }
  if (ty->fields == NULL || ty->n_fields == 0u || ty->n_fields > 16u) {
    return 0;
  }
  for (uint32_t f = 0; f < ty->n_fields; f++) {
    if (!sra_type_ok(mod, ty->fields[f].type, depth + 1u, next, nstack + 1u,
                     leaves)) {
      return 0;
    }
  }
  return 1;
}

/* Stack arity helper used by the bounded write-expression matcher below. */
static int sra_stack_io(const LangIrModule *mod, const LangIrFunction *fn,
                        const LangIrInstr *in, int *in_n, int *out_n) {
  (void)fn;
  *in_n = 0;
  *out_n = 0;
  switch (in->op) {
    case LIR_NOP:
    case LIR_LABEL:
    case LIR_JMP:
      return 1;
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
    case LIR_LADDR_LOCAL:
    case LIR_LADDR_GLOBAL:
      *out_n = 1;
      return 1;
    case LIR_DUP:
      *out_n = 1;
      return 1;
    case LIR_STORE_LOCAL:
    case LIR_STORE_GLOBAL:
    case LIR_JZ:
    case LIR_JNZ:
    case LIR_POP:
    case LIR_BOX_FREE:
      *in_n = 1;
      return 1;
    case LIR_ARRAY_NEW:
      *in_n = (int)in->a;
      *out_n = 1;
      return 1;
    case LIR_ARRAY_GET:
    case LIR_STR_GET:
    case LIR_STRUCT_SET:
    case LIR_LARRAY_ADDR:
    case LIR_PTR_STORE:
    case LIR_VIEW_SET:
    case LIR_VIEW_INDEX_ADDR:
    case LIR_VIEW_INDEX_GET:
      *in_n = 2;
      *out_n = 1;
      return 1;
    case LIR_STRUCT_NEW:
      *in_n = (int)in->a;
      *out_n = 1;
      return 1;
    case LIR_ARRAY_SET:
    case LIR_VIEW_INDEX_SET:
      *in_n = 3;
      *out_n = 1;
      return 1;
    case LIR_ENUM_NEW:
      *in_n = (int)in->b;
      *out_n = 1;
      return 1;
    case LIR_ENUM_TAG:
    case LIR_ENUM_PAYLOAD:
    case LIR_BOX_NEW:
    case LIR_BOX_GET:
    case LIR_BOX_SET:
    case LIR_STRUCT_GET:
    case LIR_LFIELD_ADDR:
    case LIR_PTR_LOAD:
    case LIR_VIEW_GET:
    case LIR_VIEW_TARGET:
    case LIR_STR_LEN:
    case LIR_CAST:
    case LIR_NEG:
    case LIR_NOT:
    case LIR_BITNOT:
      *in_n = 1;
      *out_n = 1;
      return 1;
    case LIR_VIEW_NEW:
      *in_n = 2;
      *out_n = 1;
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
      *in_n = 2;
      *out_n = 1;
      return 1;
    case LIR_CALL:
      if (in->a >= mod->n_funcs) {
        return 0;
      }
      *in_n = (int)mod->funcs[in->a].n_params;
      *out_n = mod->funcs[in->a].ret_type != LIR_T_VOID ? 1 : 0;
      return 1;
    case LIR_CALL_BUILTIN:
      if (in->a >= (uint32_t)LIR_B_COUNT) {
        return 0;
      }
      *in_n = (int)in->b;
      *out_n = lang_ir_builtin_ret_type(in->a) != LIR_T_VOID ? 1 : 0;
      return 1;
    case LIR_CALL_INDIRECT:
      if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
        return 0;
      }
      *in_n = (int)in->b + 1;
      *out_n = mod->types[in->a].fn_ret != LIR_T_VOID ? 1 : 0;
      return 1;
    default:
      return 0;
  }
}

/* Match a direct field/constant-index write:
 *   LOAD_LOCAL local; [const-index;] <value-stack-expr>; SET; STORE_LOCAL local
 * The value expression is scanned with stack arity tracking; control flow,
 * local/global stores and escaping operations reject the match. */
static int sra_match_write(const LangIrModule *mod, const LangIrFunction *fn,
                           size_t li, size_t load_pos, int is_array,
                           const LangIrType *sty, size_t *out_set,
                           uint32_t *out_field, size_t *out_store) {
  const LangIrInstr *load = &fn->instrs[load_pos];
  int depth = 1;
  size_t j = load_pos + 1u;
  int64_t const_idx = 0;
  if (is_array) {
    if (j >= fn->n_instrs || !sra_const_index(&fn->instrs[j], &const_idx) ||
        const_idx < 0 || const_idx >= sty->len) {
      return 0;
    }
    depth = 2;
    j++;
  }
  for (; j < fn->n_instrs; j++) {
    const LangIrInstr *in = &fn->instrs[j];
    if (in->op == LIR_LABEL || in->op == LIR_JMP || in->op == LIR_JZ ||
        in->op == LIR_JNZ || in->op == LIR_RET || in->op == LIR_STORE_LOCAL ||
        in->op == LIR_STORE_GLOBAL || in->op == LIR_LADDR_LOCAL ||
        in->op == LIR_LADDR_GLOBAL || in->op == LIR_LARRAY_ADDR) {
      return 0;
    }
    int in_n = 0, out_n = 0;
    if (!sra_stack_io(mod, fn, in, &in_n, &out_n)) {
      return 0;
    }
    if (in->op == LIR_DUP && depth < 1) {
      return 0;
    }
    if (in_n > depth) {
      return 0;
    }
    depth = depth - in_n + out_n;
    if (is_array) {
      if (in->op == LIR_ARRAY_SET && in->type == load->type) {
        if (depth != 1 || j + 1u >= fn->n_instrs) {
          return 0;
        }
        const LangIrInstr *st = &fn->instrs[j + 1u];
        if (st->op != LIR_STORE_LOCAL || st->a != (uint32_t)li ||
            st->type != load->type) {
          return 0;
        }
        *out_set = j;
        *out_field = (uint32_t)const_idx;
        *out_store = j + 1u;
        return 1;
      }
    } else if (in->op == LIR_STRUCT_SET && in->type == load->type) {
      if (depth != 1 || j + 1u >= fn->n_instrs || in->a >= sty->n_fields) {
        return 0;
      }
      const LangIrInstr *st = &fn->instrs[j + 1u];
      if (st->op != LIR_STORE_LOCAL || st->a != (uint32_t)li ||
          st->type != load->type) {
        return 0;
      }
      *out_set = j;
      *out_field = in->a;
      *out_store = j + 1u;
      return 1;
    }
  }
  return 0;
}

/* Local aggregate SRA eligibility: scalar, fixed-array, or nested
 * struct/array of scalar leaves with constant field/index access, initialized
 * by a matching NEW and never address-taken/escaped. */
static int sra_local_eligible(const LangIrModule *mod,
                              const LangIrFunction *fn, size_t li) {
  if (li < fn->n_params || li >= fn->n_locals) {
    return 0;
  }
  uint32_t st = fn->locals[li].type;
  if (st >= mod->n_types) {
    return 0;
  }
  const LangIrType *sty = &mod->types[st];
  int is_array = sty->kind == LIR_T_ARRAY;
  if (!is_array && sty->kind != LIR_T_STRUCT) {
    return 0;
  }
  size_t leaves = 0u;
  if (!sra_type_ok(mod, st, 0u, NULL, 0u, &leaves) || leaves == 0u) {
    return 0;
  }
  int uses = 0;
  int write_stores = 0;
  int derived_stores = 0;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_LADDR_LOCAL && in->a == (uint32_t)li) {
      return 0;
    }
    if (in->op == LIR_LARRAY_ADDR && in->type == st) {
      return 0;
    }
    if (in->op == LIR_STORE_LOCAL && in->a == (uint32_t)li) {
      if (in->type != st || i == 0u) {
        return 0;
      }
      const LangIrInstr *prev = &fn->instrs[i - 1u];
      if (is_array) {
        if (prev->op == LIR_ARRAY_NEW && prev->type == st &&
            (int64_t)prev->a == sty->len) {
          uses++;
          continue;
        }
        if (prev->op == LIR_ARRAY_SET && prev->type == st) {
          derived_stores++;
          uses++;
          continue;
        }
        return 0;
      } else {
        if (prev->op == LIR_STRUCT_NEW && prev->type == st &&
            prev->a == sty->n_fields) {
          uses++;
          continue;
        }
        if (prev->op == LIR_STRUCT_SET && prev->type == st) {
          derived_stores++;
          uses++;
          continue;
        }
        return 0;
      }
      uses++;
    } else if (in->op == LIR_LOAD_LOCAL && in->a == (uint32_t)li) {
      if (in->type != st) {
        return 0;
      }
      if (is_array) {
        int64_t idx = 0;
        if (i + 1u < fn->n_instrs &&
            sra_const_index(&fn->instrs[i + 1u], &idx) && idx >= 0 &&
            idx < sty->len && i + 2u < fn->n_instrs &&
            fn->instrs[i + 2u].op == LIR_ARRAY_GET &&
            fn->instrs[i + 2u].type == st) {
          uses++;
          continue;
        }
        size_t set_pos = 0, store_pos = 0;
        uint32_t idx_field = 0;
        if (!sra_match_write(mod, fn, li, i, 1, sty, &set_pos, &idx_field,
                             &store_pos)) {
          return 0;
        }
        write_stores++;
        uses++;
      } else {
        if (i + 1u < fn->n_instrs &&
            fn->instrs[i + 1u].op == LIR_STRUCT_GET &&
            fn->instrs[i + 1u].type == st &&
            fn->instrs[i + 1u].a < sty->n_fields) {
          uses++;
          continue;
        }
        size_t set_pos = 0, store_pos = 0;
        uint32_t field = 0;
        if (!sra_match_write(mod, fn, li, i, 0, sty, &set_pos, &field,
                             &store_pos)) {
          return 0;
        }
        write_stores++;
        uses++;
      }
    } else if (in->op == LIR_LOAD_LOCAL || in->op == LIR_STORE_LOCAL) {
      continue;
    }
  }
  return uses > 0 && write_stores == derived_stores;
}

static int sra_pass(const LangIrModule *mod, size_t fi, LangIrFunction *fn,
                    LangIrOptimizeStats *st) {
  (void)fi;
  size_t orig_locals = fn->n_locals;
  size_t *base = NULL;   /* first new local for each replaced field */
  size_t *nfields = NULL;
  int *eligible = NULL;
  size_t added = 0;
  int any = 0;
  if (orig_locals == 0u) {
    return 0;
  }
  base = (size_t *)calloc(orig_locals, sizeof(size_t));
  nfields = (size_t *)calloc(orig_locals, sizeof(size_t));
  eligible = (int *)calloc(orig_locals, sizeof(int));
  if (base == NULL || nfields == NULL || eligible == NULL) {
    free(base); free(nfields); free(eligible);
    return -1;
  }
  for (size_t li = 0; li < orig_locals; li++) {
    if (!sra_local_eligible(mod, fn, li)) {
      continue;
    }
    const LangIrType *sty = &mod->types[fn->locals[li].type];
    eligible[li] = 1;
    nfields[li] = sty->kind == LIR_T_ARRAY ? (size_t)sty->len
                                           : (size_t)sty->n_fields;
    base[li] = orig_locals + added;
    added += nfields[li];
    any = 1;
  }
  if (!any) {
    free(base); free(nfields); free(eligible);
    return 0;
  }
  LangIrLocal *nl = (LangIrLocal *)realloc(
      fn->locals, (orig_locals + added) * sizeof(LangIrLocal));
  if (nl == NULL) {
    free(base); free(nfields); free(eligible);
    return -1;
  }
  fn->locals = nl;
  for (size_t li = 0; li < orig_locals; li++) {
    if (!eligible[li]) {
      continue;
    }
    const LangIrType *sty = &mod->types[nl[li].type];
    const char *lname = nl[li].name != NULL ? nl[li].name : "agg";
    if (sty->kind == LIR_T_ARRAY) {
      for (size_t f = 0; f < nfields[li]; f++) {
        size_t dst = base[li] + f;
        size_t ln = strlen(lname) + 32u;
        char *nm = (char *)malloc(ln);
        if (nm == NULL) {
          free(base); free(nfields); free(eligible);
          return -1;
        }
        snprintf(nm, ln, "%s$%zu", lname, f);
        nl[dst].name = nm;
        nl[dst].type = sty->elem;
      }
    } else {
      for (uint32_t f = 0; f < sty->n_fields; f++) {
        size_t dst = base[li] + f;
        const char *fname = sty->fields[f].name != NULL
                                ? sty->fields[f].name : "f";
        size_t ln = strlen(lname) + strlen(fname) + 3u;
        char *nm = (char *)malloc(ln);
        if (nm == NULL) {
          free(base); free(nfields); free(eligible);
          return -1;
        }
        snprintf(nm, ln, "%s$%s", lname, fname);
        nl[dst].name = nm;
        nl[dst].type = sty->fields[f].type;
      }
    }
  }
  fn->n_locals = orig_locals + added;
  /* Upper bound after expansion: each eligible struct/array store expands
   * to n_fields local stores, and every other instruction maps to at most one. */
  size_t cap = fn->n_instrs + 8u;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_STORE_LOCAL && in->a < orig_locals && eligible[in->a]) {
      cap += nfields[in->a];
    }
  }
  cap += 8u;
  LangIrInstr *ni = (LangIrInstr *)malloc(cap * sizeof(LangIrInstr));
  uint32_t *set_leaf = (uint32_t *)malloc(
      (fn->n_instrs == 0u ? 1u : fn->n_instrs) * sizeof(uint32_t));
  uint32_t *set_type = (uint32_t *)malloc(
      (fn->n_instrs == 0u ? 1u : fn->n_instrs) * sizeof(uint32_t));
  uint8_t *drop = (uint8_t *)calloc(
      fn->n_instrs == 0u ? 1u : fn->n_instrs, sizeof(uint8_t));
  if (ni == NULL || set_leaf == NULL || set_type == NULL || drop == NULL) {
    free(ni); free(set_leaf); free(set_type); free(drop);
    free(base); free(nfields); free(eligible);
    return -1;
  }
  size_t orig_n_instrs = fn->n_instrs;
  for (size_t i = 0; i < orig_n_instrs; i++) {
    set_leaf[i] = LANG_IR_NO_INDEX;
    set_type[i] = LANG_IR_NO_INDEX;
  }
  size_t out = 0;
  for (size_t i = 0; i < orig_n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (drop[i]) {
      continue;
    }
    if (set_leaf[i] != LANG_IR_NO_INDEX) {
      LangIrInstr ins = *in;
      ins.op = LIR_STORE_LOCAL;
      ins.a = set_leaf[i];
      ins.type = set_type[i];
      ni[out++] = ins;
      continue;
    }
    if (in->op == LIR_STORE_LOCAL && in->a < orig_locals &&
        eligible[in->a]) {
      /* Preceding STRUCT_NEW/ARRAY_NEW was already expanded, direct writes
       * were expanded at their STRUCT_SET/ARRAY_SET, and whole local copies
       * are rejected by eligibility. */
      continue;
    }
    if (in->op == LIR_ARRAY_NEW && i + 1u < orig_n_instrs &&
        fn->instrs[i + 1u].op == LIR_STORE_LOCAL &&
        fn->instrs[i + 1u].a < orig_locals &&
        eligible[fn->instrs[i + 1u].a] &&
        mod->types[fn->locals[fn->instrs[i + 1u].a].type].kind ==
            LIR_T_ARRAY) {
      size_t li = fn->instrs[i + 1u].a;
      size_t nf = nfields[li];
      uint32_t elem = mod->types[fn->locals[li].type].elem;
      if (out + nf > cap) {
        size_t nc = (out + nf) * 2u + 8u;
        LangIrInstr *g = (LangIrInstr *)realloc(ni, nc * sizeof(LangIrInstr));
        if (g == NULL) {
          free(ni); free(set_leaf); free(set_type); free(drop);
          free(base); free(nfields); free(eligible);
          return -1;
        }
        ni = g;
        cap = nc;
      }
      for (size_t k = nf; k > 0u; k--) {
        LangIrInstr ins = fn->instrs[i + 1u];
        ins.op = LIR_STORE_LOCAL;
        ins.a = (uint32_t)(base[li] + (k - 1u));
        ins.type = elem;
        ni[out++] = ins;
      }
      i++;
      continue;
    }
    if (in->op == LIR_LOAD_LOCAL && in->a < orig_locals &&
        eligible[in->a]) {
      size_t li = in->a;
      const LangIrType *sty = &mod->types[fn->locals[li].type];
      if (sty->kind == LIR_T_ARRAY) {
        int64_t idx = 0;
        if (i + 1u < orig_n_instrs &&
            sra_const_index(&fn->instrs[i + 1u], &idx) && idx >= 0 &&
            idx < sty->len && i + 2u < orig_n_instrs &&
            fn->instrs[i + 2u].op == LIR_ARRAY_GET &&
            fn->instrs[i + 2u].type == in->type) {
          LangIrInstr ins = *in;
          ins.a = (uint32_t)(base[li] + (size_t)idx);
          ins.type = sty->elem;
          ni[out++] = ins;
          i += 2u;
          continue;
        }
        size_t set_pos = 0, store_pos = 0;
        uint32_t idx_field = 0;
        if (!sra_match_write(mod, fn, li, i, 1, sty, &set_pos, &idx_field,
                             &store_pos)) {
          free(ni); free(set_leaf); free(set_type); free(drop);
          free(base); free(nfields); free(eligible);
          return -1;
        }
        drop[i] = 1;
        drop[i + 1u] = 1;
        drop[store_pos] = 1;
        set_leaf[set_pos] = (uint32_t)(base[li] + idx_field);
        set_type[set_pos] = sty->elem;
        continue;
      }
      if (i + 1u < orig_n_instrs &&
          fn->instrs[i + 1u].op == LIR_STRUCT_GET &&
          fn->instrs[i + 1u].type == in->type &&
          fn->instrs[i + 1u].a < sty->n_fields) {
        uint32_t field = fn->instrs[i + 1u].a;
        LangIrInstr ins = *in;
        ins.a = (uint32_t)(base[li] + field);
        ins.type = sty->fields[field].type;
        ni[out++] = ins;
        i++;
        continue;
      }
      size_t set_pos = 0, store_pos = 0;
      uint32_t field = 0;
      if (!sra_match_write(mod, fn, li, i, 0, sty, &set_pos, &field,
                           &store_pos)) {
        free(ni); free(set_leaf); free(set_type); free(drop);
        free(base); free(nfields); free(eligible);
        return -1;
      }
      drop[i] = 1;
      drop[store_pos] = 1;
      set_leaf[set_pos] = (uint32_t)(base[li] + field);
      set_type[set_pos] = sty->fields[field].type;
      continue;
    }
    if (in->op == LIR_STRUCT_NEW) {
      if (i + 1u < orig_n_instrs &&
          fn->instrs[i + 1u].op == LIR_STORE_LOCAL &&
          fn->instrs[i + 1u].a < orig_locals &&
          eligible[fn->instrs[i + 1u].a]) {
        size_t li = fn->instrs[i + 1u].a;
        size_t nf = nfields[li];
        const LangIrType *sty = &mod->types[in->type];
        if (out + nf > cap) {
          size_t nc = (out + nf) * 2u + 8u;
          LangIrInstr *g = (LangIrInstr *)realloc(ni, nc * sizeof(LangIrInstr));
          if (g == NULL) {
            free(ni); free(set_leaf); free(set_type); free(drop);
            free(base); free(nfields); free(eligible);
            return -1;
          }
          ni = g;
          cap = nc;
        }
        for (size_t k = 0; k < nf; k++) {
          size_t f = nf - 1u - k;
          LangIrInstr ins = fn->instrs[i + 1u];
          ins.op = LIR_STORE_LOCAL;
          ins.a = (uint32_t)(base[li] + f);
          ins.type = sty->fields[f].type;
          ni[out++] = ins;
        }
        i++;
        continue;
      }
    }
    ni[out++] = *in;
  }
  free(set_leaf);
  free(set_type);
  free(drop);
  free(fn->instrs);
  fn->instrs = ni;
  fn->n_instrs = out;
  if (st != NULL) {
    for (size_t li = 0; li < orig_locals; li++) {
      if (eligible[li]) {
        st->scalar_replacements++;
        st->scalar_locals_added += nfields[li];
      }
    }
  }
  free(base);
  free(nfields);
  free(eligible);
  return 1;
}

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
        int cyclic = fn_has_alias_ops(callee)
                         ? 0
                         : fn_in_call_cycle(st->mod, (size_t)c.a);
        if (cyclic < 0) {
          return -1;
        }
        if (fn_has_alias_ops(callee)) {
          st->st->inline_rejected_budget++;
        } else if (cyclic) {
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
    if (fn->is_extern || fn_has_alias_ops(fn)) {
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
                              LangIrOptimizeStats *local, int max_rounds,
                              int keep_labels) {
  for (int round = 0; round < max_rounds; round++) {
    int round_change = 0;
    for (size_t fi = 0; fi < mod->n_funcs; fi++) {
      LangIrFunction *fn = &mod->funcs[fi];
      if (fn->is_extern || fn_has_alias_ops(fn)) {
        continue;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      int changed = 0;
      int sra_rc = sra_pass(mod, fi, fn, local);
      if (sra_rc < 0) {
        (void)lang_ir_issue_add(issues, "E0000",
                                fn->name != NULL ? fn->name : "?", SIZE_MAX,
                                "out of memory in optimizer scalar replacement");
        return 1;
      }
      if (sra_rc > 0) {
        round_change = 1;
        if (verify_pass_boundary(mod, issues) != 0) {
          return 1;
        }
      }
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
      changed = 0;
      rc = cross_block_prop_pass(mod, fi, fn, issues, &changed, local);
      if (rc != 0) {
        return 1;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      round_change |= changed;
      changed = 0;
      rc = cse_pass(mod, fi, fn, issues, &changed, local);
      if (rc != 0) {
        if (verify_pass_boundary(mod, issues) == 0 && issues->count == 0) {
          (void)lang_ir_issue_add(issues, "E0000",
                                  fn->name != NULL ? fn->name : "?", SIZE_MAX,
                                  "out of memory in optimizer CSE pass");
        }
        return 1;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      round_change |= changed;
      changed = 0;
      rc = dead_store_pass(fn, &changed, local);
      if (rc != 0) {
        (void)lang_ir_issue_add(issues, "E0000",
                                fn->name != NULL ? fn->name : "?", SIZE_MAX,
                                "out of memory in optimizer dead store pass");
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
      rc = strength_pass(fn, &changed, local);
      if (rc != 0) {
        (void)lang_ir_issue_add(issues, "E0000",
                                fn->name != NULL ? fn->name : "?", SIZE_MAX,
                                "out of memory in optimizer strength pass");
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
      rc = jump_cleanup_pass(fn, &changed, local, keep_labels);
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

/* Lower assert/contract checks whose condition the shared range proof shows
 * to be always true to a POP of that condition. The condition itself is still
 * evaluated, so traps and side effects inside it are preserved. Returns the
 * number of removed checks through `removed`; nonzero on allocation failure. */
static int range_check_elision_pass(LangIrModule *mod, LangIrOptimizeStats *st,
                                    size_t *removed) {
  *removed = 0;
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn_has_alias_ops(fn)) {
      continue;
    }
    int has_check = 0;
    for (size_t i = 0; i < fn->n_instrs && !has_check; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      has_check = in->op == LIR_CALL_BUILTIN && in->b == 1u &&
                  (in->a == (uint32_t)LIR_B_ASSERT ||
                   in->a == (uint32_t)LIR_B_CONTRACT);
    }
    if (!has_check) {
      continue;
    }
    LangIrRangeProof proof;
    if (lang_ir_range_proof_compute(mod, fn, &proof) != 0) {
      return 1;
    }
    for (size_t i = 0; i < proof.n_instrs; i++) {
      LangIrInstr *in = &fn->instrs[i];
      if (in->op != LIR_CALL_BUILTIN || in->b != 1u) {
        continue;
      }
      unsigned want = 0u;
      if (in->a == (uint32_t)LIR_B_ASSERT) {
        want = LANG_IR_PROOF_ASSERT_TRUE;
      } else if (in->a == (uint32_t)LIR_B_CONTRACT) {
        want = LANG_IR_PROOF_CONTRACT_TRUE;
      }
      if (((unsigned)proof.flags[i] & want) != 0u) {
        set_pop(in);
        st->checks_elided++;
        (*removed)++;
      }
    }
    lang_ir_range_proof_free(&proof);
  }
  return 0;
}

int lang_ir_optimize_module_stats(LangIrModule *mod, int opt_level,
                                  LangIrIssueList *issues,
                                  LangIrOptimizeStats *stats) {
  return lang_ir_optimize_module_profile(mod, opt_level, NULL, issues, stats);
}

int lang_ir_optimize_module_profile_opts(LangIrModule *mod, int opt_level,
                                         const LangIrProfile *profile,
                                         LangIrIssueList *issues,
                                         LangIrOptimizeStats *stats,
                                         int preserve_labels) {
  if (stats != NULL) {
    memset(stats, 0, sizeof(*stats));
  }
  if (issues == NULL) {
    return 1;
  }
  int keep_labels = preserve_labels || profile != NULL;
  if (profile != NULL && opt_level <= 0) {
    (void)lang_ir_issue_add(issues, "E0372", NULL, SIZE_MAX,
                            "profile-guided IR layout requires -O1..-O3");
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
  if (run_cleanup_rounds(mod, issues, &local, 6, keep_labels) != 0) {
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
      if (run_cleanup_rounds(mod, issues, &local, 6, keep_labels) != 0) {
        return 1;
      }
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    size_t tail_before = local.self_tail_calls;
    for (size_t fi = 0; fi < mod->n_funcs; fi++) {
      LangIrFunction *fn = &mod->funcs[fi];
      if (fn->is_extern) {
        continue;
      }
      int trc = self_tail_call_pass(mod, fi, fn, &local);
      if (trc < 0) {
        (void)lang_ir_issue_add(issues, "E0000",
                                fn->name != NULL ? fn->name : "?", SIZE_MAX,
                                "out of memory in optimizer tail-call pass");
        return 1;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
    }
    if (local.self_tail_calls != tail_before) {
      if (run_cleanup_rounds(mod, issues, &local, 6, keep_labels) != 0) {
        return 1;
      }
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    for (int uround = 0; uround < 8; uround++) {
      size_t unroll_before = local.loops_unrolled;
      if (loop_unroll_pass(mod, &local) != 0) {
        (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                                "out of memory in optimizer loop unrolling");
        return 1;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
      if (local.loops_unrolled == unroll_before) {
        break;
      }
      if (run_cleanup_rounds(mod, issues, &local, 6, keep_labels) != 0) {
        return 1;
      }
      if (verify_pass_boundary(mod, issues) != 0) {
        return 1;
      }
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    size_t affine_before = local.affine_strength_reductions;
    if (affine_sr_pass(mod, &local) != 0) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "out of memory in optimizer affine strength "
                              "reduction");
      return 1;
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    if (local.affine_strength_reductions != affine_before) {
      if (run_cleanup_rounds(mod, issues, &local, 6, keep_labels) != 0) {
        return 1;
      }
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    size_t partial_before = local.loops_partially_unrolled;
    if (loop_unroll2_pass(mod, &local) != 0) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "out of memory in optimizer 2x loop unrolling");
      return 1;
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    if (local.loops_partially_unrolled != partial_before) {
      if (run_cleanup_rounds(mod, issues, &local, 6, keep_labels) != 0) {
        return 1;
      }
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    size_t hoist_before = local.loop_invariant_hoisted;
    if (loop_hoist_pass(mod, &local) != 0) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "out of memory in optimizer loop hoisting");
      return 1;
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    if (local.loop_invariant_hoisted != hoist_before) {
      if (run_cleanup_rounds(mod, issues, &local, 6, keep_labels) != 0) {
        return 1;
      }
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
    int tail_rc = tail_call_pass(mod, &local);
    if (tail_rc < 0) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "out of memory in optimizer tail-call trampoline");
      return 1;
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
  }
  size_t range_removed = 0;
  if (range_check_elision_pass(mod, &local, &range_removed) != 0) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "out of memory in optimizer range check elision");
    return 1;
  }
  if (range_removed != 0u) {
    if (verify_pass_boundary(mod, issues) != 0 ||
        run_cleanup_rounds(mod, issues, &local, 6, keep_labels) != 0 ||
        verify_pass_boundary(mod, issues) != 0) {
      return 1;
    }
  }
  if (profile != NULL) {
    if (lang_ir_profile_layout_module(mod, profile, issues, &local) != 0) {
      return 1;
    }
    if (verify_pass_boundary(mod, issues) != 0) {
      return 1;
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

int lang_ir_optimize_module_profile(LangIrModule *mod, int opt_level,
                                    const LangIrProfile *profile,
                                    LangIrIssueList *issues,
                                    LangIrOptimizeStats *stats) {
  return lang_ir_optimize_module_profile_opts(
      mod, opt_level, profile, issues, stats, profile != NULL);
}

int lang_ir_optimize_module(LangIrModule *mod, int opt_level,
                            LangIrIssueList *issues) {
  return lang_ir_optimize_module_profile(mod, opt_level, NULL, issues, NULL);
}
