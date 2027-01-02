/* Contract / refinement verifier for the Lang scaffold.
 *
 * No external solver: obligations are discharged by a small residual
 * symbolic/interval analysis over integers, floats and booleans.
 *
 * See verify.h for the obligation model and exit codes. */
#include "verify.h"

#include "../tools/waiver.h"

#include "frontend/frontend.h"

#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__extension__ typedef __int128 lang_i128;
__extension__ typedef unsigned __int128 lang_u128;

/* ------------------------------------------------------------------ */
/* Boolean abstract masks                                              */
/* ------------------------------------------------------------------ */

#define BM_FALSE 1u
#define BM_TRUE 2u
#define BM_BOTH 3u

static unsigned bm_not(unsigned m) {
  return ((m & BM_FALSE) ? BM_TRUE : 0u) | ((m & BM_TRUE) ? BM_FALSE : 0u);
}

/* ------------------------------------------------------------------ */
/* Expression representation                                           */
/* ------------------------------------------------------------------ */

typedef enum VExprKind {
  VE_INT,
  VE_FLOAT,
  VE_BOOL,
  VE_IDENT,
  VE_UNARY,
  VE_BINARY,
  VE_UNKNOWN
} VExprKind;

typedef struct VExpr {
  VExprKind kind;
  const char *name;
  LangUnaryOp uop;
  LangBinaryOp bop;
  lang_i128 ival;
  LangIntSuffix isuf;
  double fval;
  int bval;
  struct VExpr *lhs;
  struct VExpr *rhs;
} VExpr;

typedef struct VArena {
  VExpr **items;
  size_t count;
  size_t cap;
}
VArena;

static void varena_init(VArena *a) {
  a->items = NULL;
  a->count = 0;
  a->cap = 0;
}

static void varena_free(VArena *a) {
  for (size_t i = 0; i < a->count; i++) {
    free(a->items[i]);
  }
  free(a->items);
  a->items = NULL;
  a->count = 0;
  a->cap = 0;
}

static VExpr *vnew(VArena *a, VExprKind kind) {
  if (a->count == a->cap) {
    size_t nc = a->cap == 0 ? 32u : a->cap * 2u;
    VExpr **ni = (VExpr **)realloc(a->items, nc * sizeof(*ni));
    if (ni == NULL) {
      return NULL;
    }
    a->items = ni;
    a->cap = nc;
  }
  VExpr *e = (VExpr *)calloc(1u, sizeof(*e));
  if (e == NULL) {
    return NULL;
  }
  e->kind = kind;
  a->items[a->count++] = e;
  return e;
}

static const char *vstrdup(VArena *a, const char *s, size_t n) {
  char *p = (char *)malloc(n + 1u);
  if (p == NULL) {
    return NULL;
  }
  memcpy(p, s, n);
  p[n] = '\0';
  /* Stored as an arena item so it is freed with the expression arena. */
  if (a->count == a->cap) {
    size_t nc = a->cap == 0 ? 32u : a->cap * 2u;
    VExpr **ni = (VExpr **)realloc(a->items, nc * sizeof(*ni));
    if (ni == NULL) {
      free(p);
      return NULL;
    }
    a->items = ni;
    a->cap = nc;
  }
  a->items[a->count++] = (VExpr *)p;
  return p;
}

static VExpr *vint(VArena *a, lang_i128 v) {
  VExpr *e = vnew(a, VE_INT);
  if (e != NULL) {
    e->ival = v;
  }
  return e;
}

static VExpr *vbool(VArena *a, int v) {
  VExpr *e = vnew(a, VE_BOOL);
  if (e != NULL) {
    e->bval = v ? 1 : 0;
  }
  return e;
}

static VExpr *vident(VArena *a, const char *name) {
  VExpr *e = vnew(a, VE_IDENT);
  if (e != NULL) {
    e->name = name;
  }
  return e;
}

static VExpr *vbin(VArena *a, LangBinaryOp op, VExpr *lhs, VExpr *rhs) {
  if (lhs == NULL || rhs == NULL) {
    return NULL;
  }
  VExpr *e = vnew(a, VE_BINARY);
  if (e != NULL) {
    e->bop = op;
    e->lhs = lhs;
    e->rhs = rhs;
  }
  return e;
}

static int is_ord_cmp(LangBinaryOp op) {
  return op == LANG_BIN_LT || op == LANG_BIN_LE || op == LANG_BIN_GT ||
         op == LANG_BIN_GE;
}

static int is_cmp_op(LangBinaryOp op) {
  return is_ord_cmp(op) || op == LANG_BIN_EQ || op == LANG_BIN_NE;
}

/* ---- conversion from frontend AST expressions --------------------- */

static VExpr *conv_ast(VArena *a, const LangExpr *e);

static int collect_cmp_ast(const LangExpr *e, const LangExpr **operands,
                           LangBinaryOp *ops, size_t *nops, size_t cap) {
  if (e->kind == LANG_EXPR_BINARY && is_ord_cmp(e->as.binary.op) &&
      e->as.binary.lhs->kind == LANG_EXPR_BINARY &&
      is_ord_cmp(e->as.binary.lhs->as.binary.op)) {
    if (!collect_cmp_ast(e->as.binary.lhs, operands, ops, nops, cap)) {
      return 0;
    }
    if (*nops >= cap) {
      return 0;
    }
    ops[*nops] = e->as.binary.op;
    (*nops)++;
    operands[*nops] = e->as.binary.rhs;
    return 1;
  }
  if (e->kind == LANG_EXPR_BINARY && is_ord_cmp(e->as.binary.op)) {
    if (cap < 2u) {
      return 0;
    }
    operands[0] = e->as.binary.lhs;
    ops[0] = e->as.binary.op;
    operands[1] = e->as.binary.rhs;
    *nops = 1u;
    return 1;
  }
  return 0;
}

static VExpr *conv_ast_binary(VArena *a, const LangExpr *e) {
  LangBinaryOp op = e->as.binary.op;
  if (is_ord_cmp(op) && e->as.binary.lhs->kind == LANG_EXPR_BINARY &&
      is_ord_cmp(e->as.binary.lhs->as.binary.op)) {
    const LangExpr *operands[33];
    LangBinaryOp ops[32];
    size_t nops = 0;
    if (!collect_cmp_ast(e, operands, ops, &nops, 32u)) {
      return vnew(a, VE_UNKNOWN);
    }
    VExpr *acc = NULL;
    for (size_t i = 0; i < nops; i++) {
      VExpr *lo = conv_ast(a, operands[i]);
      VExpr *ro = conv_ast(a, operands[i + 1u]);
      VExpr *pair = vbin(a, ops[i], lo, ro);
      if (pair == NULL) {
        return NULL;
      }
      if (acc == NULL) {
        acc = pair;
      } else {
        acc = vbin(a, LANG_BIN_AND, acc, pair);
        if (acc == NULL) {
          return NULL;
        }
      }
    }
    return acc != NULL ? acc : vnew(a, VE_UNKNOWN);
  }
  return vbin(a, op, conv_ast(a, e->as.binary.lhs),
              conv_ast(a, e->as.binary.rhs));
}

static VExpr *conv_ast(VArena *a, const LangExpr *e) {
  if (e == NULL) {
    return vnew(a, VE_UNKNOWN);
  }
  switch (e->kind) {
    case LANG_EXPR_INT: {
      VExpr *v = vnew(a, VE_INT);
      if (v != NULL) {
        v->ival = (lang_i128)e->as.int_lit.value;
        v->isuf = e->as.int_lit.suffix;
      }
      return v;
    }
    case LANG_EXPR_FLOAT: {
      VExpr *v = vnew(a, VE_FLOAT);
      if (v != NULL) {
        v->fval = e->as.float_lit.value;
        v->bval = 1;
      }
      return v;
    }
    case LANG_EXPR_BOOL:
      return vbool(a, e->as.bool_lit.value);
    case LANG_EXPR_IDENT: {
      VExpr *v = vnew(a, VE_IDENT);
      if (v != NULL) {
        v->name = e->as.ident.name;
      }
      return v;
    }
    case LANG_EXPR_UNARY: {
      if (e->as.unary.op == LANG_UN_MOVE) {
        return conv_ast(a, e->as.unary.operand);
      }
      VExpr *v = vnew(a, VE_UNARY);
      if (v != NULL) {
        v->uop = e->as.unary.op;
        v->lhs = conv_ast(a, e->as.unary.operand);
      }
      return v;
    }
    case LANG_EXPR_BINARY:
      return conv_ast_binary(a, e);
    default:
      return vnew(a, VE_UNKNOWN);
  }
}

/* ------------------------------------------------------------------ */
/* Dedicated parser for refinement predicates recovered from source    */
/* ------------------------------------------------------------------ */

typedef enum MTokKind { MT_EOF, MT_INT, MT_FLOAT, MT_IDENT, MT_OP } MTokKind;

typedef struct MTok {
  MTokKind kind;
  lang_i128 ival;
  double fval;
  char text[24];
  uint32_t line;
  uint32_t col;
} MTok;

typedef struct MiniParser {
  const char *s;
  size_t len;
  size_t pos;
  uint32_t line;
  uint32_t col;
  MTok cur;
  int error;
  int depth;
  VArena *arena;
} MiniParser;

static void mp_advance(MiniParser *m) {
  if (m->pos >= m->len) {
    return;
  }
  char c = m->s[m->pos++];
  if (c == '\n') {
    m->line++;
    m->col = 1u;
  } else {
    m->col++;
  }
}

static void mp_skip_ws(MiniParser *m) {
  for (;;) {
    while (m->pos < m->len) {
      unsigned char c = (unsigned char)m->s[m->pos];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        mp_advance(m);
      } else {
        break;
      }
    }
    if (m->pos + 1u < m->len && m->s[m->pos] == '/' &&
        m->s[m->pos + 1u] == '/') {
      while (m->pos < m->len && m->s[m->pos] != '\n') {
        mp_advance(m);
      }
      continue;
    }
    if (m->pos + 1u < m->len && m->s[m->pos] == '/' &&
        m->s[m->pos + 1u] == '*') {
      mp_advance(m);
      mp_advance(m);
      while (m->pos + 1u < m->len &&
             !(m->s[m->pos] == '*' && m->s[m->pos + 1u] == '/')) {
        mp_advance(m);
      }
      if (m->pos + 1u < m->len) {
        mp_advance(m);
        mp_advance(m);
      }
      continue;
    }
    break;
  }
}

static int mp_is_ident_start(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int mp_is_ident_cont(unsigned char c) {
  return mp_is_ident_start(c) || (c >= '0' && c <= '9');
}

static int mp_digit_val(unsigned char c) {
  if (c >= '0' && c <= '9') {
    return (int)(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return 10 + (int)(c - 'a');
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + (int)(c - 'A');
  }
  return -1;
}

static void mp_next(MiniParser *m) {
  memset(&m->cur, 0, sizeof(m->cur));
  mp_skip_ws(m);
  m->cur.line = m->line;
  m->cur.col = m->col;
  if (m->pos >= m->len) {
    m->cur.kind = MT_EOF;
    return;
  }
  unsigned char c = (unsigned char)m->s[m->pos];
  if ((c >= '0' && c <= '9') ||
      (c == '.' && m->pos + 1u < m->len &&
       (unsigned char)m->s[m->pos + 1u] >= '0' &&
       (unsigned char)m->s[m->pos + 1u] <= '9')) {
    size_t start = m->pos;
    int is_float = 0;
    int base = 10;
    if (c == '0' && m->pos + 1u < m->len &&
        (m->s[m->pos + 1u] == 'x' || m->s[m->pos + 1u] == 'X')) {
      base = 16;
      mp_advance(m);
      mp_advance(m);
    } else if (c == '0' && m->pos + 1u < m->len &&
               (m->s[m->pos + 1u] == 'b' || m->s[m->pos + 1u] == 'B')) {
      base = 2;
      mp_advance(m);
      mp_advance(m);
    }
    lang_i128 acc = 0;
    int any = 0;
    int overflow = 0;
    while (m->pos < m->len) {
      unsigned char d = (unsigned char)m->s[m->pos];
      if (d == '_') {
        mp_advance(m);
        continue;
      }
      if (base == 10 && d == '.' && !is_float) {
        is_float = 1;
        mp_advance(m);
        continue;
      }
      if (base == 10 && (d == 'e' || d == 'E')) {
        is_float = 1;
        mp_advance(m);
        if (m->pos < m->len &&
            (m->s[m->pos] == '+' || m->s[m->pos] == '-')) {
          mp_advance(m);
        }
        continue;
      }
      int dv = base == 10 ? ((d >= '0' && d <= '9') ? (int)(d - '0') : -1)
                          : mp_digit_val(d);
      if (dv < 0 || dv >= base) {
        break;
      }
      any = 1;
      if (acc > ((((lang_i128)1) << 120) - 1)) {
        overflow = 1;
      } else {
        acc = acc * (lang_i128)base + (lang_i128)dv;
      }
      mp_advance(m);
    }
    if (!any) {
      m->error = 1;
      m->cur.kind = MT_EOF;
      return;
    }
    /* Skip numeric type suffix (u8, i32, f64, ...). */
    while (m->pos < m->len &&
           mp_is_ident_cont((unsigned char)m->s[m->pos])) {
      mp_advance(m);
    }
    if (is_float) {
      char buf[128];
      size_t n = m->pos - start;
      if (n >= sizeof(buf)) {
        n = sizeof(buf) - 1u;
      }
      for (size_t i = 0; i < n; i++) {
        char ch = m->s[start + i];
        buf[i] = ch == '_' ? '\0' : ch;
      }
      /* rebuild without underscores */
      size_t j = 0;
      for (size_t i = 0; i < n; i++) {
        char ch = m->s[start + i];
        if (ch != '_') {
          buf[j++] = ch;
        }
      }
      buf[j] = '\0';
      m->cur.kind = MT_FLOAT;
      m->cur.fval = strtod(buf, NULL);
      return;
    }
    m->cur.kind = MT_INT;
    m->cur.ival = overflow ? 0 : acc;
    if (overflow) {
      m->error = 1;
    }
    return;
  }
  if (mp_is_ident_start(c)) {
    size_t n = 0;
    while (m->pos < m->len &&
           mp_is_ident_cont((unsigned char)m->s[m->pos])) {
      if (n + 1u < sizeof(m->cur.text)) {
        m->cur.text[n++] = m->s[m->pos];
      }
      mp_advance(m);
    }
    m->cur.text[n] = '\0';
    m->cur.kind = MT_IDENT;
    return;
  }
  /* Operators (two-char first). */
  char a = m->s[m->pos];
  char b = m->pos + 1u < m->len ? m->s[m->pos + 1u] : '\0';
  const char *two = NULL;
  if (a == '<' && (b == '=' || b == '<')) {
    two = b == '=' ? "<=" : "<<";
  } else if (a == '>' && (b == '=' || b == '>')) {
    two = b == '=' ? ">=" : ">>";
  } else if (a == '=' && b == '=') {
    two = "==";
  } else if (a == '!' && b == '=') {
    two = "!=";
  } else if (a == '&' && b == '&') {
    two = "&&";
  } else if (a == '|' && b == '|') {
    two = "||";
  }
  if (two != NULL) {
    m->cur.text[0] = two[0];
    m->cur.text[1] = two[1];
    m->cur.text[2] = '\0';
    mp_advance(m);
    mp_advance(m);
    m->cur.kind = MT_OP;
    return;
  }
  if (strchr("+-*/%!~&|^<>()", a) != NULL) {
    m->cur.text[0] = a;
    m->cur.text[1] = '\0';
    mp_advance(m);
    m->cur.kind = MT_OP;
    return;
  }
  m->error = 1;
  m->cur.kind = MT_EOF;
}

static int mp_is_op(MiniParser *m, const char *op) {
  return m->cur.kind == MT_OP && strcmp(m->cur.text, op) == 0;
}

static VExpr *mp_parse_or(MiniParser *m);

static VExpr *mp_parse_primary(MiniParser *m) {
  if (m->error) {
    return NULL;
  }
  if (m->cur.kind == MT_INT) {
    lang_i128 v = m->cur.ival;
    mp_next(m);
    return vint(m->arena, v);
  }
  if (m->cur.kind == MT_FLOAT) {
    double fv = m->cur.fval;
    mp_next(m);
    VExpr *v = vnew(m->arena, VE_FLOAT);
    if (v != NULL) {
      v->fval = fv;
      v->bval = 1;
    }
    return v;
  }
  if (m->cur.kind == MT_IDENT) {
    char text[24];
    memcpy(text, m->cur.text, sizeof(text));
    mp_next(m);
    if (strcmp(text, "true") == 0) {
      return vbool(m->arena, 1);
    }
    if (strcmp(text, "false") == 0) {
      return vbool(m->arena, 0);
    }
    VExpr *v = vnew(m->arena, VE_IDENT);
    if (v != NULL) {
      v->name = vstrdup(m->arena, text, strlen(text));
    }
    return v;
  }
  if (mp_is_op(m, "(")) {
    mp_next(m);
    VExpr *e = mp_parse_or(m);
    if (e == NULL || m->error) {
      return NULL;
    }
    if (!mp_is_op(m, ")")) {
      m->error = 1;
      return NULL;
    }
    mp_next(m);
    return e;
  }
  m->error = 1;
  return NULL;
}

static VExpr *mp_parse_unary(MiniParser *m) {
  if (m->error) {
    return NULL;
  }
  if (m->depth > 256) {
    m->error = 1;
    return NULL;
  }
  if (mp_is_op(m, "!")) {
    mp_next(m);
    m->depth++;
    VExpr *o = mp_parse_unary(m);
    m->depth--;
    if (o == NULL) {
      return NULL;
    }
    VExpr *v = vnew(m->arena, VE_UNARY);
    if (v != NULL) {
      v->uop = LANG_UN_NOT;
      v->lhs = o;
    }
    return v;
  }
  if (mp_is_op(m, "~")) {
    mp_next(m);
    m->depth++;
    VExpr *o = mp_parse_unary(m);
    m->depth--;
    if (o == NULL) {
      return NULL;
    }
    VExpr *v = vnew(m->arena, VE_UNARY);
    if (v != NULL) {
      v->uop = LANG_UN_BITNOT;
      v->lhs = o;
    }
    return v;
  }
  if (mp_is_op(m, "-")) {
    mp_next(m);
    m->depth++;
    VExpr *o = mp_parse_unary(m);
    m->depth--;
    if (o == NULL) {
      return NULL;
    }
    VExpr *v = vnew(m->arena, VE_UNARY);
    if (v != NULL) {
      v->uop = LANG_UN_NEG;
      v->lhs = o;
    }
    return v;
  }
  if (mp_is_op(m, "+")) {
    mp_next(m);
    m->depth++;
    VExpr *o = mp_parse_unary(m);
    m->depth--;
    return o;
  }
  return mp_parse_primary(m);
}

typedef VExpr *(*MParseFn)(MiniParser *m);

static VExpr *mp_parse_left(MiniParser *m, MParseFn sub,
                            const char *const *ops, const LangBinaryOp *bops,
                            size_t nops) {
  VExpr *lhs = sub(m);
  if (lhs == NULL) {
    return NULL;
  }
  while (!m->error && m->cur.kind == MT_OP) {
    int found = -1;
    for (size_t i = 0; i < nops; i++) {
      if (strcmp(m->cur.text, ops[i]) == 0) {
        found = (int)i;
        break;
      }
    }
    if (found < 0) {
      break;
    }
    mp_next(m);
    VExpr *rhs = sub(m);
    if (rhs == NULL) {
      return NULL;
    }
    lhs = vbin(m->arena, bops[found], lhs, rhs);
    if (lhs == NULL) {
      return NULL;
    }
  }
  return lhs;
}

static VExpr *mp_parse_mul(MiniParser *m) {
  static const char *const ops[] = {"*", "/", "%"};
  static const LangBinaryOp bops[] = {LANG_BIN_MUL, LANG_BIN_DIV,
                                      LANG_BIN_MOD};
  return mp_parse_left(m, mp_parse_unary, ops, bops, 3u);
}

static VExpr *mp_parse_add(MiniParser *m) {
  static const char *const ops[] = {"+", "-"};
  static const LangBinaryOp bops[] = {LANG_BIN_ADD, LANG_BIN_SUB};
  return mp_parse_left(m, mp_parse_mul, ops, bops, 2u);
}

static VExpr *mp_parse_shift(MiniParser *m) {
  static const char *const ops[] = {"<<", ">>"};
  static const LangBinaryOp bops[] = {LANG_BIN_SHL, LANG_BIN_SHR};
  return mp_parse_left(m, mp_parse_add, ops, bops, 2u);
}

static VExpr *mp_parse_rel(MiniParser *m) {
  VExpr *first = mp_parse_shift(m);
  if (first == NULL) {
    return NULL;
  }
  if (!(m->cur.kind == MT_OP &&
        (strcmp(m->cur.text, "<") == 0 || strcmp(m->cur.text, "<=") == 0 ||
         strcmp(m->cur.text, ">") == 0 || strcmp(m->cur.text, ">=") == 0))) {
    return first;
  }
  VExpr *operands[33];
  LangBinaryOp ops[32];
  size_t nops = 0;
  operands[0] = first;
  while (!m->error && m->cur.kind == MT_OP) {
    LangBinaryOp bo;
    if (strcmp(m->cur.text, "<") == 0) {
      bo = LANG_BIN_LT;
    } else if (strcmp(m->cur.text, "<=") == 0) {
      bo = LANG_BIN_LE;
    } else if (strcmp(m->cur.text, ">") == 0) {
      bo = LANG_BIN_GT;
    } else if (strcmp(m->cur.text, ">=") == 0) {
      bo = LANG_BIN_GE;
    } else {
      break;
    }
    mp_next(m);
    VExpr *rhs = mp_parse_shift(m);
    if (rhs == NULL) {
      return NULL;
    }
    if (nops >= 32u) {
      m->error = 1;
      return NULL;
    }
    ops[nops++] = bo;
    operands[nops] = rhs;
  }
  VExpr *acc = NULL;
  for (size_t i = 0; i < nops; i++) {
    VExpr *pair = vbin(m->arena, ops[i], operands[i], operands[i + 1u]);
    if (pair == NULL) {
      return NULL;
    }
    if (acc == NULL) {
      acc = pair;
    } else {
      acc = vbin(m->arena, LANG_BIN_AND, acc, pair);
      if (acc == NULL) {
        return NULL;
      }
    }
  }
  return acc;
}

static VExpr *mp_parse_eq(MiniParser *m) {
  static const char *const ops[] = {"==", "!="};
  static const LangBinaryOp bops[] = {LANG_BIN_EQ, LANG_BIN_NE};
  return mp_parse_left(m, mp_parse_rel, ops, bops, 2u);
}

static VExpr *mp_parse_band(MiniParser *m) {
  static const char *const ops[] = {"&"};
  static const LangBinaryOp bops[] = {LANG_BIN_BITAND};
  return mp_parse_left(m, mp_parse_eq, ops, bops, 1u);
}

static VExpr *mp_parse_bxor(MiniParser *m) {
  static const char *const ops[] = {"^"};
  static const LangBinaryOp bops[] = {LANG_BIN_BITXOR};
  return mp_parse_left(m, mp_parse_band, ops, bops, 1u);
}

static VExpr *mp_parse_bor(MiniParser *m) {
  static const char *const ops[] = {"|"};
  static const LangBinaryOp bops[] = {LANG_BIN_BITOR};
  return mp_parse_left(m, mp_parse_bxor, ops, bops, 1u);
}

static VExpr *mp_parse_and(MiniParser *m) {
  static const char *const ops[] = {"&&"};
  static const LangBinaryOp bops[] = {LANG_BIN_AND};
  return mp_parse_left(m, mp_parse_bor, ops, bops, 1u);
}

static VExpr *mp_parse_or(MiniParser *m) {
  static const char *const ops[] = {"||"};
  static const LangBinaryOp bops[] = {LANG_BIN_OR};
  return mp_parse_left(m, mp_parse_and, ops, bops, 1u);
}

static VExpr *parse_predicate(VArena *arena, const char *text, size_t len,
                              uint32_t line, uint32_t col) {
  MiniParser m;
  memset(&m, 0, sizeof(m));
  m.s = text;
  m.len = len;
  m.line = line;
  m.col = col;
  m.arena = arena;
  mp_next(&m);
  VExpr *e = mp_parse_or(&m);
  if (e == NULL || m.error || m.cur.kind != MT_EOF) {
    return NULL;
  }
  return e;
}

/* ------------------------------------------------------------------ */
/* Abstract values, environments and the interval analysis             */
/* ------------------------------------------------------------------ */

typedef enum VKind { VK_UNKNOWN, VK_INT, VK_FLOAT, VK_BOOL } VKind;

typedef struct Val {
  VKind kind;
  lang_i128 lo;
  lang_i128 hi;
  double flo;
  double fhi;
  unsigned mask;
} Val;

static Val val_unknown(void) {
  Val v;
  memset(&v, 0, sizeof(v));
  v.kind = VK_UNKNOWN;
  return v;
}

static Val val_int(lang_i128 lo, lang_i128 hi) {
  Val v = val_unknown();
  v.kind = VK_INT;
  v.lo = lo;
  v.hi = hi;
  return v;
}

static Val val_bool(unsigned mask) {
  Val v = val_unknown();
  v.kind = VK_BOOL;
  v.mask = mask;
  return v;
}

static Val val_float(double lo, double hi) {
  Val v = val_unknown();
  v.kind = VK_FLOAT;
  v.flo = lo;
  v.fhi = hi;
  return v;
}

static unsigned val_bool_mask(Val v) {
  if (v.kind == VK_BOOL) {
    return v.mask;
  }
  return BM_BOTH;
}

static int i128_add(lang_i128 a, lang_i128 b, lang_i128 *out) {
  return !__builtin_add_overflow(a, b, out);
}

static int i128_sub(lang_i128 a, lang_i128 b, lang_i128 *out) {
  return !__builtin_sub_overflow(a, b, out);
}

static int i128_mul(lang_i128 a, lang_i128 b, lang_i128 *out) {
  return !__builtin_mul_overflow(a, b, out);
}

#define MAX_VARS 64
#define MAX_FACTS 96

typedef struct EnvVar {
  const char *name;
  Val val;
} EnvVar;

typedef struct VFact {
  const VExpr *expr;
  int truth;
  const char *self_alias;
} VFact;

typedef struct Env {
  EnvVar vars[MAX_VARS];
  size_t count;
  int impossible;
  VFact facts[MAX_FACTS];
  size_t n_facts;
  const char *self_alias;
} Env;

static int vexpr_mentions_name(const VExpr *e, const char *name, int depth) {
  if (e == NULL || name == NULL || depth > 128) {
    return 0;
  }
  switch (e->kind) {
    case VE_IDENT:
      return e->name != NULL && strcmp(e->name, name) == 0;
    case VE_UNARY:
      return vexpr_mentions_name(e->lhs, name, depth + 1);
    case VE_BINARY:
      return vexpr_mentions_name(e->lhs, name, depth + 1) ||
             vexpr_mentions_name(e->rhs, name, depth + 1);
    default:
      return 0;
  }
}

static void env_init(Env *e) {
  memset(e, 0, sizeof(*e));
}

static EnvVar *env_find(Env *e, const char *name) {
  for (size_t i = 0; i < e->count; i++) {
    if (strcmp(e->vars[i].name, name) == 0) {
      return &e->vars[i];
    }
  }
  return NULL;
}

static const EnvVar *env_find_const(const Env *e, const char *name) {
  for (size_t i = 0; i < e->count; i++) {
    if (strcmp(e->vars[i].name, name) == 0) {
      return &e->vars[i];
    }
  }
  return NULL;
}

static void env_set(Env *e, const char *name, Val v) {
  EnvVar *slot = env_find(e, name);
  if (slot != NULL) {
    slot->val = v;
    return;
  }
  if (e->count < MAX_VARS) {
    e->vars[e->count].name = name;
    e->vars[e->count].val = v;
    e->count++;
  }
}

/* Drop symbolic facts that mention a variable whose value changed. Keeping a
 * stale fact after assignment would be unsound, so mutation conservatively
 * invalidates every fact referring to the assigned name. */
static void env_invalidate_facts(Env *e, const char *name) {
  size_t w = 0;
  for (size_t i = 0; i < e->n_facts; i++) {
    const VFact *f = &e->facts[i];
    int stale = vexpr_mentions_name(f->expr, name, 0);
    if (!stale && f->self_alias != NULL &&
        strcmp(f->self_alias, name) == 0) {
      stale = 1;
    }
    if (!stale) {
      if (w != i) {
        e->facts[w] = e->facts[i];
      }
      w++;
    }
  }
  e->n_facts = w;
}

static void env_assign(Env *e, const char *name, Val v) {
  env_set(e, name, v);
  env_invalidate_facts(e, name);
}


static void env_add_fact(Env *e, const VExpr *expr, int truth) {
  if (expr == NULL || e->n_facts >= MAX_FACTS) {
    return;
  }
  for (size_t i = 0; i < e->n_facts; i++) {
    const VFact *f = &e->facts[i];
    if (f->expr == expr && f->truth == (truth ? 1 : 0) &&
        f->self_alias == e->self_alias) {
      return;
    }
  }
  VFact *f = &e->facts[e->n_facts++];
  f->expr = expr;
  f->truth = truth ? 1 : 0;
  f->self_alias = e->self_alias;
}

static Val val_join(Val a, Val b) {
  if (a.kind != b.kind) {
    return val_unknown();
  }
  switch (a.kind) {
    case VK_INT: {
      lang_i128 lo = a.lo < b.lo ? a.lo : b.lo;
      lang_i128 hi = a.hi > b.hi ? a.hi : b.hi;
      return val_int(lo, hi);
    }
    case VK_FLOAT: {
      double lo = a.flo < b.flo ? a.flo : b.flo;
      double hi = a.fhi > b.fhi ? a.fhi : b.fhi;
      return val_float(lo, hi);
    }
    case VK_BOOL:
      return val_bool(a.mask | b.mask);
    case VK_UNKNOWN:
    default:
      return val_unknown();
  }
}

static void env_join(Env *out, const Env *a, const Env *b) {
  Env res;
  env_init(&res);
  for (size_t i = 0; i < a->count; i++) {
    const EnvVar *bv = env_find_const(b, a->vars[i].name);
    Val v = bv != NULL ? val_join(a->vars[i].val, bv->val) : val_unknown();
    env_set(&res, a->vars[i].name, v);
  }
  for (size_t i = 0; i < b->count; i++) {
    if (env_find(&res, b->vars[i].name) == NULL) {
      env_set(&res, b->vars[i].name, val_unknown());
    }
  }
  /* Keep only facts present on both incoming paths. */
  for (size_t i = 0; i < a->n_facts && res.n_facts < MAX_FACTS; i++) {
    const VFact *fa = &a->facts[i];
    for (size_t j = 0; j < b->n_facts; j++) {
      const VFact *fb = &b->facts[j];
      if (fa->expr == fb->expr && fa->truth == fb->truth &&
          fa->self_alias == fb->self_alias) {
        res.facts[res.n_facts++] = *fa;
        break;
      }
    }
  }
  res.impossible = a->impossible && b->impossible;
  *out = res;
}

static unsigned cmp_int_mask(lang_i128 alo, lang_i128 ahi, lang_i128 blo,
                             lang_i128 bhi, LangBinaryOp op) {
  switch (op) {
    case LANG_BIN_LT:
      if (ahi < blo) {
        return BM_TRUE;
      }
      if (alo >= bhi) {
        return BM_FALSE;
      }
      return BM_BOTH;
    case LANG_BIN_LE:
      if (ahi <= blo) {
        return BM_TRUE;
      }
      if (alo > bhi) {
        return BM_FALSE;
      }
      return BM_BOTH;
    case LANG_BIN_GT:
      if (alo > bhi) {
        return BM_TRUE;
      }
      if (ahi <= blo) {
        return BM_FALSE;
      }
      return BM_BOTH;
    case LANG_BIN_GE:
      if (alo >= bhi) {
        return BM_TRUE;
      }
      if (ahi < blo) {
        return BM_FALSE;
      }
      return BM_BOTH;
    case LANG_BIN_EQ:
      if (ahi < blo || bhi < alo) {
        return BM_FALSE;
      }
      if (alo == ahi && blo == bhi) {
        return BM_TRUE;
      }
      return BM_BOTH;
    case LANG_BIN_NE: {
      unsigned eq = cmp_int_mask(alo, ahi, blo, bhi, LANG_BIN_EQ);
      return bm_not(eq);
    }
    default:
      return BM_BOTH;
  }
}

static unsigned cmp_float_mask(double alo, double ahi, double blo, double bhi,
                               LangBinaryOp op) {
  switch (op) {
    case LANG_BIN_LT:
      if (ahi < blo) {
        return BM_TRUE;
      }
      if (alo >= bhi) {
        return BM_FALSE;
      }
      return BM_BOTH;
    case LANG_BIN_LE:
      if (ahi <= blo) {
        return BM_TRUE;
      }
      if (alo > bhi) {
        return BM_FALSE;
      }
      return BM_BOTH;
    case LANG_BIN_GT:
      if (alo > bhi) {
        return BM_TRUE;
      }
      if (ahi <= blo) {
        return BM_FALSE;
      }
      return BM_BOTH;
    case LANG_BIN_GE:
      if (alo >= bhi) {
        return BM_TRUE;
      }
      if (ahi < blo) {
        return BM_FALSE;
      }
      return BM_BOTH;
    case LANG_BIN_EQ:
      if (ahi < blo || bhi < alo) {
        return BM_FALSE;
      }
      if (alo == ahi && blo == bhi) {
        return BM_TRUE;
      }
      return BM_BOTH;
    case LANG_BIN_NE: {
      unsigned eq = cmp_float_mask(alo, ahi, blo, bhi, LANG_BIN_EQ);
      return bm_not(eq);
    }
    default:
      return BM_BOTH;
  }
}

static unsigned cmp_val_mask(Val a, Val b, LangBinaryOp op) {
  if (a.kind == VK_UNKNOWN || b.kind == VK_UNKNOWN) {
    return BM_BOTH;
  }
  if (a.kind == VK_INT && b.kind == VK_INT) {
    return cmp_int_mask(a.lo, a.hi, b.lo, b.hi, op);
  }
  if (a.kind == VK_FLOAT && b.kind == VK_FLOAT) {
    /* Opaque AST float literals carry bval=0; comparisons stay unknown. */
    if (a.fhi == 0.0 && b.fhi == 0.0 && a.flo == 0.0 && b.flo == 0.0) {
      /* indistinguishable from exact 0.0; safe to compare normally */
    }
    return cmp_float_mask(a.flo, a.fhi, b.flo, b.fhi, op);
  }
  if (a.kind == VK_BOOL && b.kind == VK_BOOL &&
      (op == LANG_BIN_EQ || op == LANG_BIN_NE)) {
    unsigned true_possible = ((a.mask & BM_FALSE) && (b.mask & BM_FALSE)) ||
                             ((a.mask & BM_TRUE) && (b.mask & BM_TRUE));
    unsigned false_possible = ((a.mask & BM_FALSE) && (b.mask & BM_TRUE)) ||
                              ((a.mask & BM_TRUE) && (b.mask & BM_FALSE));
    unsigned m = 0;
    if (false_possible) {
      m |= BM_FALSE;
    }
    if (true_possible) {
      m |= BM_TRUE;
    }
    if (m == 0) {
      m = BM_BOTH;
    }
    return op == LANG_BIN_EQ ? m : bm_not(m);
  }
  return BM_BOTH;
}

static Val eval_vexpr(const VExpr *e, const Env *env);

/* ---- small linear form analysis (handles x+1 > x etc.) ------------- */

#define LIN_MAX_TERMS 16

typedef struct LinForm {
  const char *names[LIN_MAX_TERMS];
  lang_i128 coeff[LIN_MAX_TERMS];
  size_t n;
  lang_i128 c;
} LinForm;

static void lin_zero(LinForm *f) {
  memset(f, 0, sizeof(*f));
  f->n = 0;
  f->c = 0;
}

static int lin_add_term(LinForm *f, const char *name, lang_i128 coeff) {
  for (size_t i = 0; i < f->n; i++) {
    if (strcmp(f->names[i], name) == 0) {
      lang_i128 nc;
      if (!i128_add(f->coeff[i], coeff, &nc)) {
        return 0;
      }
      f->coeff[i] = nc;
      return 1;
    }
  }
  if (f->n >= LIN_MAX_TERMS) {
    return 0;
  }
  f->names[f->n] = name;
  f->coeff[f->n] = coeff;
  f->n++;
  return 1;
}

static int lin_combine(const LinForm *a, const LinForm *b, int subtract,
                       LinForm *out) {
  lin_zero(out);
  for (size_t i = 0; i < a->n; i++) {
    if (!lin_add_term(out, a->names[i], a->coeff[i])) {
      return 0;
    }
  }
  for (size_t i = 0; i < b->n; i++) {
    lang_i128 cb = subtract ? -b->coeff[i] : b->coeff[i];
    if (!lin_add_term(out, b->names[i], cb)) {
      return 0;
    }
  }
  lang_i128 cc;
  if (!i128_add(a->c, subtract ? -b->c : b->c, &cc)) {
    return 0;
  }
  out->c = cc;
  return 1;
}

static int lin_scale(LinForm *f, lang_i128 k) {
  lang_i128 nc;
  if (!i128_mul(f->c, k, &nc)) {
    return 0;
  }
  f->c = nc;
  for (size_t i = 0; i < f->n; i++) {
    if (!i128_mul(f->coeff[i], k, &nc)) {
      return 0;
    }
    f->coeff[i] = nc;
  }
  return 1;
}

static int linearize(const VExpr *e, const Env *env, LinForm *out, int depth,
                     const char *self_alias) {
  if (e == NULL || depth > 64) {
    return 0;
  }
  switch (e->kind) {
    case VE_INT:
      lin_zero(out);
      out->c = e->ival;
      return 1;
    case VE_BOOL:
      lin_zero(out);
      out->c = e->bval ? 1 : 0;
      return 1;
    case VE_IDENT: {
      lin_zero(out);
      if (e->name == NULL) {
        return 0;
      }
      const char *name = e->name;
      if (self_alias != NULL && strcmp(name, "self") == 0) {
        name = self_alias;
      }
      const EnvVar *v = env_find_const(env, name);
      if (v != NULL && v->val.kind == VK_FLOAT) {
        return 0;
      }
      if (!lin_add_term(out, name, 1)) {
        return 0;
      }
      return 1;
    }
    case VE_UNARY: {
      if (e->uop != LANG_UN_NEG) {
        return 0;
      }
      if (!linearize(e->lhs, env, out, depth + 1, self_alias)) {
        return 0;
      }
      return lin_scale(out, -1);
    }
    case VE_BINARY: {
      if (e->bop == LANG_BIN_ADD || e->bop == LANG_BIN_SUB) {
        LinForm a;
        LinForm b;
        if (!linearize(e->lhs, env, &a, depth + 1, self_alias) ||
            !linearize(e->rhs, env, &b, depth + 1, self_alias)) {
          return 0;
        }
        return lin_combine(&a, &b, e->bop == LANG_BIN_SUB, out);
      }
      if (e->bop == LANG_BIN_MUL) {
        LinForm a;
        LinForm b;
        if (!linearize(e->lhs, env, &a, depth + 1, self_alias) ||
            !linearize(e->rhs, env, &b, depth + 1, self_alias)) {
          return 0;
        }
        if (a.n == 0) {
          *out = b;
          return lin_scale(out, a.c);
        }
        if (b.n == 0) {
          *out = a;
          return lin_scale(out, b.c);
        }
        return 0;
      }
      return 0;
    }
    default:
      return 0;
  }
}

static int try_linear_cmp(const VExpr *lhs, const VExpr *rhs, const Env *env,
                          LangBinaryOp op, unsigned *out_mask) {
  LinForm a;
  LinForm b;
  if (!linearize(lhs, env, &a, 0, NULL) ||
      !linearize(rhs, env, &b, 0, NULL)) {
    return 0;
  }
  LinForm d;
  if (!lin_combine(&a, &b, 1, &d)) {
    return 0;
  }
  lang_i128 lo = d.c;
  lang_i128 hi = d.c;
  for (size_t i = 0; i < d.n; i++) {
    const EnvVar *v = env_find_const(env, d.names[i]);
    if (v == NULL || v->val.kind != VK_INT) {
      return 0;
    }
    lang_i128 p1;
    lang_i128 p2;
    if (!i128_mul(d.coeff[i], v->val.lo, &p1) ||
        !i128_mul(d.coeff[i], v->val.hi, &p2)) {
      return 0;
    }
    lang_i128 tlo = p1 < p2 ? p1 : p2;
    lang_i128 thi = p1 > p2 ? p1 : p2;
    lang_i128 nlo;
    lang_i128 nhi;
    if (!i128_add(lo, tlo, &nlo) || !i128_add(hi, thi, &nhi)) {
      return 0;
    }
    lo = nlo;
    hi = nhi;
  }
  *out_mask = cmp_int_mask(lo, hi, 0, 0, op);
  return 1;
}

/* ------------------------------------------------------------------ */
/* Bounded exact linear/boolean obligation solver                      */
/* ------------------------------------------------------------------ */

#define SOLVER_MAX_VARS 12
#define SOLVER_MAX_CONS 160
#define SOLVER_MAX_BRANCHES 24
#define SOLVER_MAX_LITS 48

typedef struct LinCon {
  lang_i128 c[SOLVER_MAX_VARS];
  lang_i128 rhs;
} LinCon;

typedef struct Solver {
  const Env *env;
  const char *names[SOLVER_MAX_VARS];
  size_t nvars;
} Solver;

static int i128_neg(lang_i128 x, lang_i128 *out) {
  return !__builtin_sub_overflow((lang_i128)0, x, out);
}

static int i128_abs_safe(lang_i128 x, lang_i128 *out) {
  if (x < 0) {
    return i128_neg(x, out);
  }
  *out = x;
  return 1;
}

static lang_i128 i128_gcd(lang_i128 a, lang_i128 b) {
  while (b != 0) {
    lang_i128 t = a % b;
    a = b;
    b = t;
  }
  return a;
}

static int solver_var(Solver *sv, const char *name, int *out_idx) {
  if (name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < sv->nvars; i++) {
    if (strcmp(sv->names[i], name) == 0) {
      *out_idx = (int)i;
      return 1;
    }
  }
  if (sv->nvars >= SOLVER_MAX_VARS) {
    return 0;
  }
  sv->names[sv->nvars] = name;
  *out_idx = (int)sv->nvars;
  sv->nvars++;
  return 1;
}

static int con_push(LinCon *cons, size_t *ncons, const lang_i128 *coeff,
                    size_t nvars, lang_i128 rhs) {
  if (*ncons >= SOLVER_MAX_CONS) {
    return 0;
  }
  LinCon *c = &cons[(*ncons)++];
  memset(c, 0, sizeof(*c));
  for (size_t i = 0; i < nvars && i < SOLVER_MAX_VARS; i++) {
    c->c[i] = coeff[i];
  }
  c->rhs = rhs;
  return 1;
}

static int con_all_zero(const LinCon *c, size_t nvars) {
  for (size_t i = 0; i < nvars; i++) {
    if (c->c[i] != 0) {
      return 0;
    }
  }
  return 1;
}

static int con_single_var(LinCon *cons, size_t *ncons, size_t var,
                          lang_i128 coeff, lang_i128 rhs) {
  lang_i128 coeffs[SOLVER_MAX_VARS];
  memset(coeffs, 0, sizeof(coeffs));
  if (var >= SOLVER_MAX_VARS) {
    return 0;
  }
  coeffs[var] = coeff;
  return con_push(cons, ncons, coeffs, var + 1u, rhs);
}

/* Initialize variable table and domain bounds for every integer/boolean
 * variable in the environment. */
static int solver_init(Solver *sv, const Env *env, LinCon *cons,
                       size_t *ncons) {
  memset(sv, 0, sizeof(*sv));
  sv->env = env;
  *ncons = 0;
  for (size_t i = 0; i < env->count; i++) {
    const EnvVar *v = &env->vars[i];
    if (v->val.kind == VK_FLOAT) {
      continue;
    }
    int idx = -1;
    if (!solver_var(sv, v->name, &idx)) {
      return 0;
    }
    if (v->val.kind == VK_INT) {
      lang_i128 nlo;
      if (!i128_neg(v->val.lo, &nlo)) {
        return 0;
      }
      if (!con_single_var(cons, ncons, (size_t)idx, -1, nlo)) {
        return 0;
      }
      if (!con_single_var(cons, ncons, (size_t)idx, 1, v->val.hi)) {
        return 0;
      }
    } else if (v->val.kind == VK_BOOL) {
      if (v->val.mask == BM_TRUE) {
        if (!con_single_var(cons, ncons, (size_t)idx, -1, -1) ||
            !con_single_var(cons, ncons, (size_t)idx, 1, 1)) {
          return 0;
        }
      } else if (v->val.mask == BM_FALSE) {
        if (!con_single_var(cons, ncons, (size_t)idx, -1, 0) ||
            !con_single_var(cons, ncons, (size_t)idx, 1, 0)) {
          return 0;
        }
      } else {
        if (!con_single_var(cons, ncons, (size_t)idx, -1, 0) ||
            !con_single_var(cons, ncons, (size_t)idx, 1, 1)) {
          return 0;
        }
      }
    }
  }
  return 1;
}

static LangBinaryOp solver_invert_cmp(LangBinaryOp op) {
  switch (op) {
    case LANG_BIN_EQ:
      return LANG_BIN_NE;
    case LANG_BIN_NE:
      return LANG_BIN_EQ;
    case LANG_BIN_LT:
      return LANG_BIN_GE;
    case LANG_BIN_LE:
      return LANG_BIN_GT;
    case LANG_BIN_GT:
      return LANG_BIN_LE;
    case LANG_BIN_GE:
      return LANG_BIN_LT;
    default:
      return op;
  }
}

/* Emit the linear constraint(s) for `lhs op rhs` (already substituted with
 * self_alias). Returns 0 when outside the supported linear fragment. */
static int solver_emit_cmp(Solver *sv, LinCon *cons, size_t *ncons,
                           const VExpr *lhs, const VExpr *rhs,
                           LangBinaryOp op, const char *self_alias) {
  LinForm a;
  LinForm b;
  LinForm d;
  if (!linearize(lhs, sv->env, &a, 0, self_alias) ||
      !linearize(rhs, sv->env, &b, 0, self_alias)) {
    return 0;
  }
  if (!lin_combine(&a, &b, 1, &d)) {
    return 0;
  }
  /* Map all LinForm terms into solver variable indices. */
  size_t nv = sv->nvars;
  lang_i128 coeff[SOLVER_MAX_VARS];
  memset(coeff, 0, sizeof(coeff));
  for (size_t i = 0; i < d.n; i++) {
    int idx = -1;
    if (!solver_var(sv, d.names[i], &idx)) {
      return 0;
    }
    if (idx >= SOLVER_MAX_VARS) {
      return 0;
    }
    lang_i128 nv_coeff;
    if (!i128_add(coeff[idx], d.coeff[i], &nv_coeff)) {
      return 0;
    }
    coeff[idx] = nv_coeff;
  }
  if (sv->nvars > nv) {
    nv = sv->nvars;
  }
  lang_i128 neg_c;
  if (!i128_neg(d.c, &neg_c)) {
    return 0;
  }
  if (op == LANG_BIN_EQ) {
    /* d <= 0 and -d <= 0 */
    if (!con_push(cons, ncons, coeff, nv, neg_c)) {
      return 0;
    }
    lang_i128 ncoeff[SOLVER_MAX_VARS];
    for (size_t i = 0; i < nv; i++) {
      if (!i128_neg(coeff[i], &ncoeff[i])) {
        return 0;
      }
    }
    return con_push(cons, ncons, ncoeff, nv, d.c);
  }
  if (op == LANG_BIN_LE || op == LANG_BIN_LT) {
    lang_i128 bound = neg_c;
    if (op == LANG_BIN_LT) {
      if (!i128_sub(bound, (lang_i128)1, &bound)) {
        return 0;
      }
    }
    return con_push(cons, ncons, coeff, nv, bound);
  }
  if (op == LANG_BIN_GE || op == LANG_BIN_GT) {
    lang_i128 bound = d.c;
    if (op == LANG_BIN_GT) {
      if (!i128_sub(bound, (lang_i128)1, &bound)) {
        return 0;
      }
    }
    lang_i128 ncoeff[SOLVER_MAX_VARS];
    for (size_t i = 0; i < nv; i++) {
      if (!i128_neg(coeff[i], &ncoeff[i])) {
        return 0;
      }
    }
    return con_push(cons, ncons, ncoeff, nv, bound);
  }
  return 0;
}

static int solver_emit_literal(Solver *sv, LinCon *cons, size_t *ncons,
                               const VExpr *e, int truth,
                               const char *self_alias) {
  if (e == NULL) {
    return 0;
  }
  switch (e->kind) {
    case VE_BOOL: {
      int want = truth ? 1 : 0;
      if ((e->bval ? 1 : 0) != want) {
        lang_i128 coeff[SOLVER_MAX_VARS];
        memset(coeff, 0, sizeof(coeff));
        if (!con_push(cons, ncons, coeff, sv->nvars, -1)) {
          return 0;
        }
      }
      return 1;
    }
    case VE_IDENT: {
      const char *name = e->name;
      if (name == NULL) {
        return 0;
      }
      if (self_alias != NULL && strcmp(name, "self") == 0) {
        name = self_alias;
      }
      const EnvVar *v = sv->env != NULL ? env_find_const(sv->env, name) : NULL;
      if (v != NULL && v->val.kind == VK_FLOAT) {
        return 0;
      }
      int idx = -1;
      if (!solver_var(sv, name, &idx)) {
        return 0;
      }
      if (idx >= SOLVER_MAX_VARS) {
        return 0;
      }
      lang_i128 target = truth ? 1 : 0;
      if (!con_single_var(cons, ncons, (size_t)idx, 1, target) ||
          !con_single_var(cons, ncons, (size_t)idx, -1, -target)) {
        return 0;
      }
      return 1;
    }
    case VE_UNARY:
      if (e->uop == LANG_UN_NOT) {
        return solver_emit_literal(sv, cons, ncons, e->lhs, !truth,
                                   self_alias);
      }
      return 0;
    case VE_BINARY: {
      if (e->bop == LANG_BIN_AND || e->bop == LANG_BIN_OR ||
          !is_cmp_op(e->bop)) {
        return 0;
      }
      LangBinaryOp op = e->bop;
      if (!truth) {
        op = solver_invert_cmp(op);
      }
      if (op == LANG_BIN_NE) {
        /* Caller expands NE into LT/GT branches. */
        return 0;
      }
      return solver_emit_cmp(sv, cons, ncons, e->lhs, e->rhs, op,
                             self_alias);
    }
    default:
      return 0;
  }
}

/* Exact bounded Fourier-Motzkin refutation over integer linear inequalities.
 * Returns 1 only when the rational (hence integer) system is infeasible. */
static int fm_unsat(LinCon *input, size_t ncons, size_t nvars) {
  if (ncons == 0) {
    return 0;
  }
  LinCon a[SOLVER_MAX_CONS];
  LinCon b[SOLVER_MAX_CONS];
  for (size_t i = 0; i < ncons; i++) {
    a[i] = input[i];
    if (con_all_zero(&a[i], nvars) && a[i].rhs < 0) {
      return 1;
    }
  }
  LinCon *cur = a;
  LinCon *nxt = b;
  size_t ncur = ncons;
  for (size_t elim = 0; elim < nvars; elim++) {
    size_t npos = 0;
    size_t nneg = 0;
    size_t nnext = 0;
    for (size_t i = 0; i < ncur; i++) {
      if (cur[i].c[elim] > 0) {
        npos++;
      } else if (cur[i].c[elim] < 0) {
        nneg++;
      } else {
        if (nnext >= SOLVER_MAX_CONS) {
          return 0;
        }
        nxt[nnext++] = cur[i];
        if (con_all_zero(&cur[i], nvars) && cur[i].rhs < 0) {
          return 1;
        }
      }
    }
    if (npos == 0 || nneg == 0) {
      /* Variable is unbounded in the needed direction; drop its constraints. */
      ncur = nnext;
      LinCon *tmp = cur;
      cur = nxt;
      nxt = tmp;
      if (ncur == 0) {
        return 0;
      }
      continue;
    }
    if (npos > SOLVER_MAX_CONS || nneg > SOLVER_MAX_CONS ||
        npos > SOLVER_MAX_CONS / nneg) {
      return 0;
    }
    if (nnext + npos * nneg > SOLVER_MAX_CONS) {
      return 0;
    }
    for (size_t pi = 0; pi < ncur; pi++) {
      if (cur[pi].c[elim] <= 0) {
        continue;
      }
      for (size_t ni = 0; ni < ncur; ni++) {
        if (cur[ni].c[elim] >= 0) {
          continue;
        }
        lang_i128 fpos;
        lang_i128 fneg;
        if (!i128_neg(cur[ni].c[elim], &fpos) ||
            !i128_abs_safe(cur[pi].c[elim], &fneg)) {
          return 0;
        }
        LinCon out;
        memset(&out, 0, sizeof(out));
        int overflow = 0;
        lang_i128 gcd = 0;
        for (size_t k = 0; k < nvars; k++) {
          lang_i128 p1;
          lang_i128 p2;
          if (!i128_mul(fpos, cur[pi].c[k], &p1) ||
              !i128_mul(fneg, cur[ni].c[k], &p2)) {
            overflow = 1;
            break;
          }
          if (k == elim) {
            /* Exact cancellation; verify rather than assume. */
            out.c[k] = 0;
            continue;
          }
          if (!i128_add(p1, p2, &out.c[k])) {
            overflow = 1;
            break;
          }
          lang_i128 ab;
          if (!i128_abs_safe(out.c[k], &ab)) {
            overflow = 1;
            break;
          }
          gcd = i128_gcd(gcd, ab);
        }
        if (overflow) {
          return 0;
        }
        lang_i128 r1;
        lang_i128 r2;
        if (!i128_mul(fpos, cur[pi].rhs, &r1) ||
            !i128_mul(fneg, cur[ni].rhs, &r2) ||
            !i128_add(r1, r2, &out.rhs)) {
          return 0;
        }
        lang_i128 abr;
        if (!i128_abs_safe(out.rhs, &abr)) {
          return 0;
        }
        gcd = i128_gcd(gcd, abr);
        if (gcd > 1) {
          for (size_t k = 0; k < nvars; k++) {
            out.c[k] /= gcd;
          }
          out.rhs /= gcd;
        }
        if (con_all_zero(&out, nvars)) {
          if (out.rhs < 0) {
            return 1;
          }
          continue;
        }
        if (nnext >= SOLVER_MAX_CONS) {
          return 0;
        }
        nxt[nnext++] = out;
      }
    }
    ncur = nnext;
    LinCon *tmp = cur;
    cur = nxt;
    nxt = tmp;
    if (ncur == 0) {
      return 0;
    }
  }
  for (size_t i = 0; i < ncur; i++) {
    if (con_all_zero(&cur[i], nvars) && cur[i].rhs < 0) {
      return 1;
    }
  }
  return 0;
}

typedef struct SolverLit {
  const VExpr *e;
  const char *alias;
  int truth;
} SolverLit;

typedef struct SolverBranch {
  SolverLit lits[SOLVER_MAX_LITS];
  size_t n;
} SolverBranch;

typedef struct SolverDnf {
  SolverBranch br[SOLVER_MAX_BRANCHES];
  size_t n;
} SolverDnf;

static int dnf_cross(const SolverDnf *a, const SolverDnf *b, SolverDnf *out) {
  out->n = 0;
  for (size_t i = 0; i < a->n; i++) {
    for (size_t j = 0; j < b->n; j++) {
      if (a->br[i].n + b->br[j].n > SOLVER_MAX_LITS) {
        return 0;
      }
      if (out->n >= SOLVER_MAX_BRANCHES) {
        return 0;
      }
      SolverBranch *dst = &out->br[out->n++];
      dst->n = 0;
      for (size_t k = 0; k < a->br[i].n; k++) {
        dst->lits[dst->n++] = a->br[i].lits[k];
      }
      for (size_t k = 0; k < b->br[j].n; k++) {
        dst->lits[dst->n++] = b->br[j].lits[k];
      }
    }
  }
  return 1;
}

static int dnf_union(const SolverDnf *a, const SolverDnf *b, SolverDnf *out) {
  out->n = 0;
  for (size_t i = 0; i < a->n; i++) {
    if (out->n >= SOLVER_MAX_BRANCHES) {
      return 0;
    }
    out->br[out->n++] = a->br[i];
  }
  for (size_t i = 0; i < b->n; i++) {
    if (out->n >= SOLVER_MAX_BRANCHES) {
      return 0;
    }
    out->br[out->n++] = b->br[i];
  }
  return 1;
}

static int dnf_expr(const VExpr *e, int truth, const char *alias, int depth,
                    SolverDnf *out) {
  if (e == NULL || depth > 24) {
    return 0;
  }
  if (e->kind == VE_UNARY && e->uop == LANG_UN_NOT) {
    return dnf_expr(e->lhs, !truth, alias, depth + 1, out);
  }
  if (e->kind == VE_BINARY &&
      (e->bop == LANG_BIN_AND || e->bop == LANG_BIN_OR)) {
    int is_and = e->bop == LANG_BIN_AND;
    int split_cross = truth ? is_and : !is_and;
    SolverDnf l;
    SolverDnf r;
    int lt = is_and ? truth : truth;
    if (!dnf_expr(e->lhs, lt, alias, depth + 1, &l) ||
        !dnf_expr(e->rhs, lt, alias, depth + 1, &r)) {
      return 0;
    }
    if (split_cross) {
      return dnf_cross(&l, &r, out);
    }
    return dnf_union(&l, &r, out);
  }
  out->n = 1;
  out->br[0].n = 1;
  out->br[0].lits[0].e = e;
  out->br[0].lits[0].alias = alias;
  out->br[0].lits[0].truth = truth ? 1 : 0;
  return 1;
}

static int branch_unsat(const Env *env, const SolverLit *lits, size_t nlits,
                        int depth) {
  if (depth > 8) {
    return 0;
  }
  /* Split integer `!=` literals into `<` and `>`; both must be infeasible. */
  for (size_t i = 0; i < nlits; i++) {
    const SolverLit *l = &lits[i];
    int ne_split = 0;
    if (l->e != NULL && l->e->kind == VE_BINARY) {
      if (l->truth == 1 && l->e->bop == LANG_BIN_NE) {
        ne_split = 1;
      } else if (l->truth == 0 && l->e->bop == LANG_BIN_EQ) {
        ne_split = 1;
      }
    }
    if (ne_split) {
      VExpr lt = *l->e;
      VExpr gt = *l->e;
      lt.bop = LANG_BIN_LT;
      gt.bop = LANG_BIN_GT;
      SolverLit tmp[SOLVER_MAX_LITS];
      if (nlits > SOLVER_MAX_LITS) {
        return 0;
      }
      for (size_t k = 0; k < nlits; k++) {
        tmp[k] = lits[k];
      }
      tmp[i].e = &lt;
      tmp[i].truth = 1;
      if (!branch_unsat(env, tmp, nlits, depth + 1)) {
        return 0;
      }
      tmp[i].e = &gt;
      return branch_unsat(env, tmp, nlits, depth + 1);
    }
  }
  Solver sv;
  LinCon cons[SOLVER_MAX_CONS];
  size_t ncons = 0;
  if (!solver_init(&sv, env, cons, &ncons)) {
    return 0;
  }
  for (size_t i = 0; i < nlits; i++) {
    if (!solver_emit_literal(&sv, cons, &ncons, lits[i].e, lits[i].truth,
                             lits[i].alias)) {
      return 0;
    }
  }
  return fm_unsat(cons, ncons, sv.nvars);
}

static int entail_unsat(const Env *env, const VExpr *goal, int goal_truth) {
  SolverDnf acc;
  acc.n = 1;
  acc.br[0].n = 0;
  for (size_t i = 0; i < env->n_facts; i++) {
    SolverDnf f;
    if (!dnf_expr(env->facts[i].expr, env->facts[i].truth,
                  env->facts[i].self_alias, 0, &f)) {
      return 0;
    }
    SolverDnf next;
    if (!dnf_cross(&acc, &f, &next)) {
      return 0;
    }
    acc = next;
  }
  SolverDnf g;
  if (!dnf_expr(goal, goal_truth, NULL, 0, &g)) {
    return 0;
  }
  SolverDnf fin;
  if (!dnf_cross(&acc, &g, &fin)) {
    return 0;
  }
  for (size_t i = 0; i < fin.n; i++) {
    if (!branch_unsat(env, fin.br[i].lits, fin.br[i].n, 0)) {
      return 0;
    }
  }
  return 1;
}

typedef enum VDecision { VD_UNKNOWN, VD_PROVED, VD_FAILED } VDecision;

static VDecision decide_formula(const VExpr *goal, const Env *env,
                                const char **out_method) {
  if (out_method != NULL) {
    *out_method = "unsupported";
  }
  if (goal == NULL) {
    return VD_UNKNOWN;
  }
  Val v = eval_vexpr(goal, env);
  unsigned m = val_bool_mask(v);
  if (m == BM_TRUE) {
    if (out_method != NULL) {
      *out_method = "interval";
    }
    return VD_PROVED;
  }
  if (m == BM_FALSE) {
    if (out_method != NULL) {
      *out_method = "interval";
    }
    return VD_FAILED;
  }
  if (entail_unsat(env, goal, 0)) {
    if (out_method != NULL) {
      *out_method = "linear-dnf";
    }
    return VD_PROVED;
  }
  if (entail_unsat(env, goal, 1)) {
    if (out_method != NULL) {
      *out_method = "linear-dnf";
    }
    return VD_FAILED;
  }
  if (out_method != NULL) {
    *out_method = "residual";
  }
  return VD_UNKNOWN;
}

static Val eval_unary(const VExpr *e, const Env *env) {
  if (e->uop == LANG_UN_ADDR || e->uop == LANG_UN_ADDR_MUT ||
      e->uop == LANG_UN_DEREF || e->uop == LANG_UN_MUT ||
      e->uop == LANG_UN_MOVE) {
    return val_unknown();
  }
  Val o = eval_vexpr(e->lhs, env);
  if (e->uop == LANG_UN_NEG) {
    if (o.kind == VK_INT) {
      lang_i128 nlo;
      lang_i128 nhi;
      if (i128_sub(0, o.hi, &nlo) && i128_sub(0, o.lo, &nhi)) {
        return val_int(nlo, nhi);
      }
      return val_unknown();
    }
    if (o.kind == VK_FLOAT) {
      return val_float(-o.fhi, -o.flo);
    }
    return val_unknown();
  }
  if (e->uop == LANG_UN_NOT) {
    return val_bool(bm_not(val_bool_mask(o)));
  }
  if (e->uop == LANG_UN_BITNOT) {
    if (o.kind == VK_INT && o.lo == o.hi) {
      return val_int(~o.lo, ~o.lo);
    }
    return val_unknown();
  }
  return val_unknown();
}

static Val eval_binary(const VExpr *e, const Env *env) {
  LangBinaryOp op = e->bop;
  Val a = eval_vexpr(e->lhs, env);
  Val b = eval_vexpr(e->rhs, env);
  if (op == LANG_BIN_AND || op == LANG_BIN_OR) {
    if (a.kind == VK_INT && b.kind == VK_INT) {
      if (op == LANG_BIN_AND && a.lo == a.hi && b.lo == b.hi) {
        lang_i128 v = a.lo & b.lo;
        return val_int(v, v);
      }
      if (op == LANG_BIN_OR && a.lo == a.hi && b.lo == b.hi) {
        lang_i128 v = a.lo | b.lo;
        return val_int(v, v);
      }
      return val_unknown();
    }
    unsigned am = val_bool_mask(a);
    unsigned bm = val_bool_mask(b);
    if (op == LANG_BIN_AND) {
      unsigned false_p = (am & BM_FALSE) || (bm & BM_FALSE);
      unsigned true_p = (am & BM_TRUE) && (bm & BM_TRUE);
      return val_bool((false_p ? BM_FALSE : 0u) | (true_p ? BM_TRUE : 0u));
    } else {
      unsigned false_p = (am & BM_FALSE) && (bm & BM_FALSE);
      unsigned true_p = (am & BM_TRUE) || (bm & BM_TRUE);
      return val_bool((false_p ? BM_FALSE : 0u) | (true_p ? BM_TRUE : 0u));
    }
  }
  if (is_cmp_op(op)) {
    unsigned lm;
    if (try_linear_cmp(e->lhs, e->rhs, env, op, &lm)) {
      return val_bool(lm);
    }
    return val_bool(cmp_val_mask(a, b, op));
  }
  if (op == LANG_BIN_BITAND || op == LANG_BIN_BITOR ||
      op == LANG_BIN_BITXOR) {
    if (a.kind == VK_INT && b.kind == VK_INT && a.lo == a.hi &&
        b.lo == b.hi) {
      lang_i128 v = op == LANG_BIN_BITAND
                        ? (a.lo & b.lo)
                        : (op == LANG_BIN_BITOR ? (a.lo | b.lo)
                                                : (a.lo ^ b.lo));
      return val_int(v, v);
    }
    return val_unknown();
  }
  if (op == LANG_BIN_SHL || op == LANG_BIN_SHR) {
    if (a.kind == VK_INT && b.kind == VK_INT && a.lo == a.hi &&
        b.lo == b.hi && b.lo >= 0 && b.lo < 127) {
      int sh = (int)b.lo;
      lang_i128 v = op == LANG_BIN_SHL ? (a.lo << sh) : (a.lo >> sh);
      return val_int(v, v);
    }
    return val_unknown();
  }
  if (a.kind == VK_FLOAT && b.kind == VK_FLOAT) {
    double alo = a.flo;
    double ahi = a.fhi;
    double blo = b.flo;
    double bhi = b.fhi;
    if (op == LANG_BIN_ADD) {
      return val_float(alo + blo, ahi + bhi);
    }
    if (op == LANG_BIN_SUB) {
      return val_float(alo - bhi, ahi - blo);
    }
    if (op == LANG_BIN_MUL) {
      double p1 = alo * blo, p2 = alo * bhi, p3 = ahi * blo, p4 = ahi * bhi;
      double lo = p1 < p2 ? p1 : p2;
      lo = lo < p3 ? lo : p3;
      lo = lo < p4 ? lo : p4;
      double hi = p1 > p2 ? p1 : p2;
      hi = hi > p3 ? hi : p3;
      hi = hi > p4 ? hi : p4;
      return val_float(lo, hi);
    }
    if (op == LANG_BIN_DIV) {
      if (blo <= 0.0 && bhi >= 0.0) {
        return val_unknown();
      }
      double q1 = alo / blo, q2 = alo / bhi, q3 = ahi / blo, q4 = ahi / bhi;
      double lo = q1 < q2 ? q1 : q2;
      lo = lo < q3 ? lo : q3;
      lo = lo < q4 ? lo : q4;
      double hi = q1 > q2 ? q1 : q2;
      hi = hi > q3 ? hi : q3;
      hi = hi > q4 ? hi : q4;
      return val_float(lo, hi);
    }
    return val_unknown();
  }
  if (a.kind != VK_INT || b.kind != VK_INT) {
    return val_unknown();
  }
  if (op == LANG_BIN_ADD) {
    lang_i128 lo, hi;
    if (i128_add(a.lo, b.lo, &lo) && i128_add(a.hi, b.hi, &hi)) {
      return val_int(lo, hi);
    }
    return val_unknown();
  }
  if (op == LANG_BIN_SUB) {
    lang_i128 lo, hi;
    if (i128_sub(a.lo, b.hi, &lo) && i128_sub(a.hi, b.lo, &hi)) {
      return val_int(lo, hi);
    }
    return val_unknown();
  }
  if (op == LANG_BIN_MUL) {
    lang_i128 p[4];
    if (!i128_mul(a.lo, b.lo, &p[0]) || !i128_mul(a.lo, b.hi, &p[1]) ||
        !i128_mul(a.hi, b.lo, &p[2]) || !i128_mul(a.hi, b.hi, &p[3])) {
      return val_unknown();
    }
    lang_i128 lo = p[0], hi = p[0];
    for (int i = 1; i < 4; i++) {
      if (p[i] < lo) {
        lo = p[i];
      }
      if (p[i] > hi) {
        hi = p[i];
      }
    }
    return val_int(lo, hi);
  }
  if (op == LANG_BIN_DIV || op == LANG_BIN_MOD) {
    if (b.lo == b.hi && b.lo != 0) {
      if (a.lo == a.hi) {
        lang_i128 v = op == LANG_BIN_DIV ? (a.lo / b.lo) : (a.lo % b.lo);
        return val_int(v, v);
      }
      if (op == LANG_BIN_DIV) {
        lang_i128 q1 = a.lo / b.lo, q2 = a.hi / b.lo;
        lang_i128 lo = q1 < q2 ? q1 : q2;
        lang_i128 hi = q1 < q2 ? q2 : q1;
        return val_int(lo, hi);
      }
    }
    return val_unknown();
  }
  return val_unknown();
}

static Val eval_vexpr(const VExpr *e, const Env *env) {
  if (e == NULL) {
    return val_unknown();
  }
  switch (e->kind) {
    case VE_INT:
      return val_int(e->ival, e->ival);
    case VE_FLOAT:
      if (e->bval == 0) {
        return val_unknown();
      }
      return val_float(e->fval, e->fval);
    case VE_BOOL:
      return val_bool(e->bval ? BM_TRUE : BM_FALSE);
    case VE_IDENT: {
      if (e->name == NULL) {
        return val_unknown();
      }
      const EnvVar *v = env_find_const(env, e->name);
      return v != NULL ? v->val : val_unknown();
    }
    case VE_UNARY:
      return eval_unary(e, env);
    case VE_BINARY:
      return eval_binary(e, env);
    case VE_UNKNOWN:
    default:
      return val_unknown();
  }
}

/* ---- condition refinement ----------------------------------------- */

static LangBinaryOp invert_cmp(LangBinaryOp op) {
  switch (op) {
    case LANG_BIN_EQ:
      return LANG_BIN_NE;
    case LANG_BIN_NE:
      return LANG_BIN_EQ;
    case LANG_BIN_LT:
      return LANG_BIN_GE;
    case LANG_BIN_LE:
      return LANG_BIN_GT;
    case LANG_BIN_GT:
      return LANG_BIN_LE;
    case LANG_BIN_GE:
      return LANG_BIN_LT;
    default:
      return op;
  }
}

static LangBinaryOp swap_cmp(LangBinaryOp op) {
  switch (op) {
    case LANG_BIN_LT:
      return LANG_BIN_GT;
    case LANG_BIN_LE:
      return LANG_BIN_GE;
    case LANG_BIN_GT:
      return LANG_BIN_LT;
    case LANG_BIN_GE:
      return LANG_BIN_LE;
    default:
      return op;
  }
}

static void refine_ident_cmp(Env *env, const char *name, LangBinaryOp op,
                             Val c, int truth) {
  EnvVar *var = env_find(env, name);
  if (var == NULL) {
    return;
  }
  if (!truth) {
    op = invert_cmp(op);
  }
  if (var->val.kind == VK_INT && c.kind == VK_INT && c.lo == c.hi) {
    lang_i128 k = c.lo;
    lang_i128 lo = var->val.lo;
    lang_i128 hi = var->val.hi;
    switch (op) {
      case LANG_BIN_LT:
        if (k - 1 < hi) {
          hi = k - 1;
        }
        break;
      case LANG_BIN_LE:
        if (k < hi) {
          hi = k;
        }
        break;
      case LANG_BIN_GT:
        if (k + 1 > lo) {
          lo = k + 1;
        }
        break;
      case LANG_BIN_GE:
        if (k > lo) {
          lo = k;
        }
        break;
      case LANG_BIN_EQ:
        if (k > lo) {
          lo = k;
        }
        if (k < hi) {
          hi = k;
        }
        break;
      case LANG_BIN_NE:
        if (lo == hi && lo == k) {
          env->impossible = 1;
          return;
        }
        if (lo == k) {
          lo = k + 1;
        }
        if (hi == k) {
          hi = k - 1;
        }
        break;
      default:
        return;
    }
    if (lo > hi) {
      env->impossible = 1;
      return;
    }
    var->val.lo = lo;
    var->val.hi = hi;
    return;
  }
  if (var->val.kind == VK_FLOAT && c.kind == VK_FLOAT &&
      c.flo == c.fhi) {
    double k = c.flo;
    double lo = var->val.flo;
    double hi = var->val.fhi;
    switch (op) {
      case LANG_BIN_LT:
      case LANG_BIN_LE:
        if (k < hi) {
          hi = k;
        }
        break;
      case LANG_BIN_GT:
      case LANG_BIN_GE:
        if (k > lo) {
          lo = k;
        }
        break;
      case LANG_BIN_EQ:
        lo = k;
        hi = k;
        break;
      case LANG_BIN_NE:
        if (lo == hi && lo == k) {
          env->impossible = 1;
          return;
        }
        break;
      default:
        return;
    }
    if (lo > hi) {
      env->impossible = 1;
      return;
    }
    var->val.flo = lo;
    var->val.fhi = hi;
    return;
  }
  if (var->val.kind == VK_BOOL && c.kind == VK_BOOL) {
    if (op == LANG_BIN_EQ) {
      var->val.mask &= c.mask;
      if (var->val.mask == 0) {
        env->impossible = 1;
      }
    }
  }
}

static void refine_condition(Env *env, const VExpr *e, int truth) {
  if (e == NULL || env->impossible) {
    return;
  }
  if (e->kind == VE_BINARY && e->bop == LANG_BIN_AND && truth) {
    refine_condition(env, e->lhs, 1);
    refine_condition(env, e->rhs, 1);
    return;
  }
  if (e->kind == VE_BINARY && e->bop == LANG_BIN_OR && !truth) {
    refine_condition(env, e->lhs, 0);
    refine_condition(env, e->rhs, 0);
    return;
  }
  if (e->kind == VE_UNARY && e->uop == LANG_UN_NOT) {
    refine_condition(env, e->lhs, !truth);
    return;
  }
  env_add_fact(env, e, truth);
  if (e->kind == VE_IDENT && truth) {
    EnvVar *v = env_find(env, e->name);
    if (v != NULL && v->val.kind == VK_BOOL) {
      v->val.mask = BM_TRUE;
    }
    return;
  }
  if (e->kind == VE_IDENT && !truth) {
    EnvVar *v = env_find(env, e->name);
    if (v != NULL && v->val.kind == VK_BOOL) {
      v->val.mask = BM_FALSE;
    }
    return;
  }
  if (e->kind == VE_BINARY && is_cmp_op(e->bop)) {
    if (e->lhs->kind == VE_IDENT && e->rhs->kind != VE_IDENT) {
      Val c = eval_vexpr(e->rhs, env);
      if (c.kind == VK_INT || c.kind == VK_FLOAT || c.kind == VK_BOOL) {
        refine_ident_cmp(env, e->lhs->name, e->bop, c, truth);
      }
    } else if (e->rhs->kind == VE_IDENT && e->lhs->kind != VE_IDENT) {
      Val c = eval_vexpr(e->lhs, env);
      if (c.kind == VK_INT || c.kind == VK_FLOAT || c.kind == VK_BOOL) {
        refine_ident_cmp(env, e->rhs->name, swap_cmp(e->bop), c, truth);
      }
    }
  }
}

/* ------------------------------------------------------------------ */
/* Formula formatting and fail-closed validation                       */
/* ------------------------------------------------------------------ */

static const char *vexpr_bop_str(LangBinaryOp op) {
  switch (op) {
    case LANG_BIN_ADD:
      return "+";
    case LANG_BIN_SUB:
      return "-";
    case LANG_BIN_MUL:
      return "*";
    case LANG_BIN_DIV:
      return "/";
    case LANG_BIN_MOD:
      return "%";
    case LANG_BIN_BITAND:
      return "&";
    case LANG_BIN_BITOR:
      return "|";
    case LANG_BIN_BITXOR:
      return "^";
    case LANG_BIN_SHL:
      return "<<";
    case LANG_BIN_SHR:
      return ">>";
    case LANG_BIN_EQ:
      return "==";
    case LANG_BIN_NE:
      return "!=";
    case LANG_BIN_LT:
      return "<";
    case LANG_BIN_LE:
      return "<=";
    case LANG_BIN_GT:
      return ">";
    case LANG_BIN_GE:
      return ">=";
    case LANG_BIN_AND:
      return "&&";
    case LANG_BIN_OR:
      return "||";
    default:
      return "?";
  }
}

typedef struct FmtBuf {
  char *buf;
  size_t cap;
  size_t len;
} FmtBuf;

static void fmt_puts(FmtBuf *b, const char *s) {
  if (s == NULL || b->cap == 0) {
    return;
  }
  while (*s != '\0' && b->len + 1u < b->cap) {
    b->buf[b->len++] = *s++;
  }
  b->buf[b->len] = '\0';
}

static void vexpr_format_buf(const VExpr *e, FmtBuf *b, int depth) {
  if (e == NULL || depth > 64) {
    fmt_puts(b, "<deep>");
    return;
  }
  switch (e->kind) {
    case VE_INT: {
      char tmp[64];
      size_t pos = sizeof(tmp) - 1u;
      tmp[pos] = '\0';
      lang_i128 v = e->ival;
      int neg = v < 0;
      lang_u128 mag = neg ? (lang_u128)(-(v + 1)) + 1u : (lang_u128)v;
      do {
        unsigned digit = (unsigned)(mag % 10u);
        tmp[--pos] = (char)('0' + digit);
        mag /= 10u;
      } while (mag != 0 && pos > 1u);
      if (neg && pos > 0) {
        tmp[--pos] = '-';
      }
      fmt_puts(b, &tmp[pos]);
      break;
    }
    case VE_FLOAT: {
      char tmp[64];
      if (e->bval == 0) {
        fmt_puts(b, "<float>");
      } else {
        (void)snprintf(tmp, sizeof(tmp), "%.17g", e->fval);
        fmt_puts(b, tmp);
      }
      break;
    }
    case VE_BOOL:
      fmt_puts(b, e->bval ? "true" : "false");
      break;
    case VE_IDENT:
      fmt_puts(b, e->name != NULL ? e->name : "<ident>");
      break;
    case VE_UNARY:
      fmt_puts(b, "(");
      if (e->uop == LANG_UN_NEG) {
        fmt_puts(b, "-");
      } else if (e->uop == LANG_UN_NOT) {
        fmt_puts(b, "!");
      } else if (e->uop == LANG_UN_BITNOT) {
        fmt_puts(b, "~");
      } else {
        fmt_puts(b, "<unary>");
      }
      vexpr_format_buf(e->lhs, b, depth + 1);
      fmt_puts(b, ")");
      break;
    case VE_BINARY:
      fmt_puts(b, "(");
      vexpr_format_buf(e->lhs, b, depth + 1);
      fmt_puts(b, " ");
      fmt_puts(b, vexpr_bop_str(e->bop));
      fmt_puts(b, " ");
      vexpr_format_buf(e->rhs, b, depth + 1);
      fmt_puts(b, ")");
      break;
    default:
      fmt_puts(b, "<unknown>");
      break;
  }
}

static void vexpr_format(const VExpr *e, char *buf, size_t cap) {
  if (buf == NULL || cap == 0) {
    return;
  }
  buf[0] = '\0';
  FmtBuf b;
  b.buf = buf;
  b.cap = cap;
  b.len = 0;
  vexpr_format_buf(e, &b, 0);
}

static const char *printable_ast_kind(LangExprKind kind) {
  switch (kind) {
    case LANG_EXPR_INT:
      return "integer literal";
    case LANG_EXPR_FLOAT:
      return "float literal";
    case LANG_EXPR_BOOL:
      return "bool literal";
    case LANG_EXPR_STRING:
      return "string literal";
    case LANG_EXPR_IDENT:
      return "identifier";
    case LANG_EXPR_PATH:
      return "path";
    case LANG_EXPR_UNARY:
      return "unary expression";
    case LANG_EXPR_BINARY:
      return "binary expression";
    case LANG_EXPR_ASSIGN:
      return "assignment";
    case LANG_EXPR_CALL:
      return "call expression";
    case LANG_EXPR_INDEX:
      return "index expression";
    case LANG_EXPR_FIELD:
      return "field expression";
    case LANG_EXPR_ARRAY:
      return "array expression";
    case LANG_EXPR_TUPLE:
      return "tuple expression";
    case LANG_EXPR_BLOCK:
      return "block expression";
    case LANG_EXPR_CAST:
      return "cast expression";
    case LANG_EXPR_TRY:
      return "try expression";
    case LANG_EXPR_COALESCE:
      return "coalesce expression";
    case LANG_EXPR_SPAWN:
      return "spawn expression";
    case LANG_EXPR_TIMER:
      return "timer expression";
    default:
      return "unsupported expression";
  }
}

static int ast_formula_validate(const LangExpr *e, char *reason, size_t cap,
                                int depth) {
  if (e == NULL) {
    (void)snprintf(reason, cap, "missing predicate expression");
    return 0;
  }
  if (depth > 96) {
    (void)snprintf(reason, cap, "predicate formula nesting limit exceeded");
    return 0;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_IDENT:
      return 1;
    case LANG_EXPR_UNARY:
      if (e->as.unary.op != LANG_UN_NEG && e->as.unary.op != LANG_UN_NOT &&
          e->as.unary.op != LANG_UN_BITNOT) {
        (void)snprintf(reason, cap,
                       "unsupported unary operation in predicate formula");
        return 0;
      }
      return ast_formula_validate(e->as.unary.operand, reason, cap,
                                  depth + 1);
    case LANG_EXPR_BINARY:
      return ast_formula_validate(e->as.binary.lhs, reason, cap, depth + 1) &&
             ast_formula_validate(e->as.binary.rhs, reason, cap, depth + 1);
    default:
      (void)snprintf(reason, cap,
                     "unsupported %s in predicate formula",
                     printable_ast_kind(e->kind));
      return 0;
  }
}

/* Validate a VExpr tree and reject constant-only division by zero/overflow and
 * out-of-range constant shifts (total predicate requirement, §13.3). The
 * `out_kind` propagates the inferred integer type kind of an expression so
 * constant arithmetic is checked at its declared width (i32 default). */
static LangTypeKind suffix_kind(LangIntSuffix sf) {
  switch (sf) {
    case LANG_INT_SUFFIX_I8:
      return LANG_TYPE_I8;
    case LANG_INT_SUFFIX_I16:
      return LANG_TYPE_I16;
    case LANG_INT_SUFFIX_I32:
      return LANG_TYPE_I32;
    case LANG_INT_SUFFIX_I64:
      return LANG_TYPE_I64;
    case LANG_INT_SUFFIX_U8:
      return LANG_TYPE_U8;
    case LANG_INT_SUFFIX_U16:
      return LANG_TYPE_U16;
    case LANG_INT_SUFFIX_U32:
      return LANG_TYPE_U32;
    case LANG_INT_SUFFIX_U64:
      return LANG_TYPE_U64;
    case LANG_INT_SUFFIX_ISIZE:
      return LANG_TYPE_ISIZE;
    case LANG_INT_SUFFIX_USIZE:
      return LANG_TYPE_USIZE;
    case LANG_INT_SUFFIX_NONE:
    default:
      return LANG_TYPE_I32;
  }
}

static void int_kind_bounds(LangTypeKind k, lang_i128 *lo, lang_i128 *hi) {
  switch (k) {
    case LANG_TYPE_I8:
      *lo = -128;
      *hi = 127;
      break;
    case LANG_TYPE_I16:
      *lo = -32768;
      *hi = 32767;
      break;
    case LANG_TYPE_I32:
      *lo = -2147483648LL;
      *hi = 2147483647LL;
      break;
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
      *lo = -(((lang_i128)1) << 63);
      *hi = (((lang_i128)1) << 63) - 1;
      break;
    case LANG_TYPE_U8:
      *lo = 0;
      *hi = 255;
      break;
    case LANG_TYPE_U16:
      *lo = 0;
      *hi = 65535;
      break;
    case LANG_TYPE_U32:
      *lo = 0;
      *hi = 4294967295LL;
      break;
    case LANG_TYPE_U64:
    case LANG_TYPE_USIZE:
      *lo = 0;
      *hi = (((lang_i128)1) << 64) - 1;
      break;
    default:
      *lo = -(((lang_i128)1) << 63);
      *hi = (((lang_i128)1) << 63) - 1;
      break;
  }
}

static int const_fits_kind(lang_i128 v, LangTypeKind k) {
  lang_i128 lo = 0;
  lang_i128 hi = 0;
  int_kind_bounds(k, &lo, &hi);
  return v >= lo && v <= hi;
}

static int vexpr_validate_const(const VExpr *e, char *reason, size_t cap,
                                int depth, int *is_const, lang_i128 *val,
                                int *has_kind, LangTypeKind *out_kind) {
  if (is_const != NULL) {
    *is_const = 0;
  }
  if (has_kind != NULL) {
    *has_kind = 0;
  }
  if (e == NULL || depth > 96) {
    (void)snprintf(reason, cap, "predicate formula nesting limit exceeded");
    return 0;
  }
  switch (e->kind) {
    case VE_INT:
      if (is_const != NULL) {
        *is_const = 1;
      }
      if (val != NULL) {
        *val = e->ival;
      }
      if (has_kind != NULL && out_kind != NULL) {
        *has_kind = 1;
        *out_kind = suffix_kind(e->isuf);
      }
      return 1;
    case VE_FLOAT:
    case VE_BOOL:
    case VE_IDENT:
      return 1;
    case VE_UNARY: {
      if (e->uop != LANG_UN_NEG && e->uop != LANG_UN_NOT &&
          e->uop != LANG_UN_BITNOT) {
        (void)snprintf(reason, cap,
                       "unsupported unary operation in predicate formula");
        return 0;
      }
      int c = 0;
      lang_i128 v = 0;
      int hk = 0;
      LangTypeKind ok = LANG_TYPE_I32;
      if (!vexpr_validate_const(e->lhs, reason, cap, depth + 1, &c, &v,
                                &hk, &ok)) {
        return 0;
      }
      if ((e->uop == LANG_UN_NEG || e->uop == LANG_UN_BITNOT) && hk &&
          has_kind != NULL && out_kind != NULL) {
        *has_kind = 1;
        *out_kind = ok;
      }
      if (e->uop == LANG_UN_NEG && c) {
        lang_i128 out;
        if (!i128_sub(0, v, &out)) {
          (void)snprintf(reason, cap,
                         "constant overflow in predicate formula");
          return 0;
        }
        if (hk && !const_fits_kind(out, ok)) {
          (void)snprintf(reason, cap,
                         "constant overflow in predicate formula");
          return 0;
        }
        if (is_const != NULL) {
          *is_const = 1;
        }
        if (val != NULL) {
          *val = out;
        }
        if (hk && has_kind != NULL && out_kind != NULL) {
          *has_kind = 1;
          *out_kind = ok;
        }
      }
      return 1;
    }
    case VE_BINARY: {
      int lc = 0;
      int rc = 0;
      lang_i128 lv = 0;
      lang_i128 rv = 0;
      int lhk = 0;
      int rhk = 0;
      LangTypeKind lk = LANG_TYPE_I32;
      LangTypeKind rk = LANG_TYPE_I32;
      if (!vexpr_validate_const(e->lhs, reason, cap, depth + 1, &lc, &lv,
                                &lhk, &lk) ||
          !vexpr_validate_const(e->rhs, reason, cap, depth + 1, &rc, &rv,
                                &rhk, &rk)) {
        return 0;
      }
      int arith = e->bop == LANG_BIN_ADD || e->bop == LANG_BIN_SUB ||
                  e->bop == LANG_BIN_MUL || e->bop == LANG_BIN_DIV ||
                  e->bop == LANG_BIN_MOD || e->bop == LANG_BIN_SHL ||
                  e->bop == LANG_BIN_SHR;
      int eff_hk = lhk || rhk;
      LangTypeKind eff_kind = lhk ? lk : rk;
      if (arith && eff_hk && has_kind != NULL && out_kind != NULL) {
        *has_kind = 1;
        *out_kind = eff_kind;
      }
      if (e->bop == LANG_BIN_DIV || e->bop == LANG_BIN_MOD) {
        if (rc && rv == 0) {
          (void)snprintf(reason, cap,
                         "division or modulo by zero in predicate formula");
          return 0;
        }
        if (lc && rc) {
          lang_i128 pow126 = ((lang_i128)1) << 126;
          lang_i128 min_i128 = -pow126 - pow126;
          if (lv == min_i128 && rv == -1) {
            (void)snprintf(reason, cap,
                           "constant overflow in predicate formula");
            return 0;
          }
          lang_i128 out = e->bop == LANG_BIN_DIV ? (lv / rv) : (lv % rv);
          if (eff_hk && !const_fits_kind(out, eff_kind)) {
            (void)snprintf(reason, cap,
                           "constant overflow in predicate formula");
            return 0;
          }
          if (is_const != NULL) {
            *is_const = 1;
          }
          if (val != NULL) {
            *val = out;
          }
        }
        return 1;
      }
      if (e->bop == LANG_BIN_SHL || e->bop == LANG_BIN_SHR) {
        if (rc && (rv < 0 || rv >= 127)) {
          (void)snprintf(reason, cap,
                         "constant shift out of range in predicate formula");
          return 0;
        }
        return 1;
      }
      if (e->bop == LANG_BIN_ADD || e->bop == LANG_BIN_SUB ||
          e->bop == LANG_BIN_MUL) {
        if (lc && rc) {
          lang_i128 out;
          int ok = 1;
          if (e->bop == LANG_BIN_ADD) {
            ok = i128_add(lv, rv, &out);
          } else if (e->bop == LANG_BIN_SUB) {
            ok = i128_sub(lv, rv, &out);
          } else {
            ok = i128_mul(lv, rv, &out);
          }
          if (!ok || (eff_hk && !const_fits_kind(out, eff_kind))) {
            (void)snprintf(reason, cap,
                           "constant overflow in predicate formula");
            return 0;
          }
          if (is_const != NULL) {
            *is_const = 1;
          }
          if (val != NULL) {
            *val = out;
          }
        }
        return 1;
      }
      if ((e->bop == LANG_BIN_BITAND || e->bop == LANG_BIN_BITOR ||
           e->bop == LANG_BIN_BITXOR) &&
          lc && rc) {
        lang_i128 out = e->bop == LANG_BIN_BITAND
                            ? (lv & rv)
                            : (e->bop == LANG_BIN_BITOR ? (lv | rv)
                                                        : (lv ^ rv));
        if (is_const != NULL) {
          *is_const = 1;
        }
        if (val != NULL) {
          *val = out;
        }
      }
      return 1;
    }
    case VE_UNKNOWN:
    default:
      (void)snprintf(reason, cap,
                     "unsupported expression in predicate formula");
      return 0;
  }
}

static int vexpr_formula_validate(const VExpr *e, char *reason, size_t cap) {
  int c = 0;
  lang_i128 v = 0;
  int hk = 0;
  LangTypeKind kind = LANG_TYPE_I32;
  if (reason != NULL && cap > 0) {
    reason[0] = '\0';
  }
  return vexpr_validate_const(e, reason, cap, 0, &c, &v, &hk, &kind);
}

/* ------------------------------------------------------------------ */
/* Reporting and waivers                                               */
/* ------------------------------------------------------------------ */

typedef struct OblBuilder {
  LangVerifyObligation *items;
  size_t count;
  size_t cap;
} OblBuilder;

static LangVerifyObligation *ob_add(OblBuilder *b, const char *id,
                                    const char *kind, const char *subject,
                                    const char *file, uint32_t line,
                                    uint32_t col, const char *status,
                                    const char *message) {
  if (b->count == b->cap) {
    size_t nc = b->cap == 0 ? 16u : b->cap * 2u;
    LangVerifyObligation *ni =
        (LangVerifyObligation *)realloc(b->items, nc * sizeof(*ni));
    if (ni == NULL) {
      return NULL;
    }
    b->items = ni;
    b->cap = nc;
  }
  LangVerifyObligation *o = &b->items[b->count++];
  memset(o, 0, sizeof(*o));
  (void)snprintf(o->id, sizeof(o->id), "%s", id);
  (void)snprintf(o->kind, sizeof(o->kind), "%s", kind);
  (void)snprintf(o->subject, sizeof(o->subject), "%s", subject);
  (void)snprintf(o->file, sizeof(o->file), "%s", file != NULL ? file : "");
  o->line = line;
  o->column = col;
  (void)snprintf(o->status, sizeof(o->status), "%s", status);
  (void)snprintf(o->message, sizeof(o->message), "%s", message);
  (void)snprintf(o->solver, sizeof(o->solver), "%s", "none");
  (void)snprintf(o->receipt, sizeof(o->receipt),
                 "solver=verify-v1;method=none;verdict=%s", status);
  return o;
}

static void ob_set_meta(LangVerifyObligation *o, const char *formula,
                        const char *method) {
  if (o == NULL) {
    return;
  }
  if (formula != NULL) {
    (void)snprintf(o->formula, sizeof(o->formula), "%s", formula);
  }
  if (method != NULL) {
    (void)snprintf(o->solver, sizeof(o->solver), "%s", method);
    (void)snprintf(o->receipt, sizeof(o->receipt),
                   "solver=verify-v1;method=%s;verdict=%s", method,
                   o->status);
  }
}


static int load_waivers(const char *path, LangWaiverRegistry *out,
                        LangDiag *diag) {
  lang_waiver_registry_init(out);
  if (path == NULL) {
    return 1;
  }
  char err[512];
  err[0] = '\0';
  int rc = lang_waiver_registry_load(path, out, err, sizeof(err));
  if (rc == 0) {
    return 1;
  }
  lang_diag_set(diag, "E0346", path, (LangSpan){1, 1, 1, 1, 0, 0}, "%s",
                err[0] != '\0' ? err : "invalid waiver registry");
  lang_waiver_registry_free(out);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Module analysis state                                               */
/* ------------------------------------------------------------------ */

typedef struct RefineInfo {
  const char *name;
  const LangType *base_type;
  VExpr *pred;
  int has_pred;
  int parse_ok;
  uint32_t line;
  uint32_t column;
} RefineInfo;

typedef struct EnsAcc {
  int any;
  int definite_false;
  int all_true;
  int used_linear;
  int used_residual;
} EnsAcc;

typedef struct FnSummary {
  const char *name;
  const char **param_names;
  size_t n_params;
  VExpr **req_exprs;
  int *req_valid;
  char **req_reasons;
  size_t n_req;
  VExpr **ens_exprs;
  int *ens_valid;
  char **ens_reasons;
  size_t n_ens;
} FnSummary;

typedef struct VerifyCtx {
  const char *path;
  LangModule *mod;
  VArena *arena;
  RefineInfo *refs;
  size_t n_refs;
  OblBuilder *ob;
  LangVerifyDiagnostic *diags;
  size_t n_diags;
  size_t cap_diags;
  FnSummary *fns;
  size_t n_fns;
} VerifyCtx;

static void ctx_add_diag(VerifyCtx *ctx, const char *code, LangSpan span,
                         const char *fmt, ...) {
  if (ctx->n_diags == ctx->cap_diags) {
    size_t nc = ctx->cap_diags == 0 ? 8u : ctx->cap_diags * 2u;
    LangVerifyDiagnostic *nd =
        (LangVerifyDiagnostic *)realloc(ctx->diags, nc * sizeof(*nd));
    if (nd == NULL) {
      return;
    }
    ctx->diags = nd;
    ctx->cap_diags = nc;
  }
  LangVerifyDiagnostic *d = &ctx->diags[ctx->n_diags++];
  memset(d, 0, sizeof(*d));
  (void)snprintf(d->code, sizeof(d->code), "%s", code);
  (void)snprintf(d->file, sizeof(d->file), "%s",
                 ctx->path != NULL ? ctx->path : "");
  d->line = span.line;
  d->column = span.column;
  d->end_line = span.end_line;
  d->end_column = span.end_column;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(d->message, sizeof(d->message), fmt, ap);
  va_end(ap);
  if (n < 0) {
    d->message[0] = '\0';
  }
}

static Val type_domain(const VerifyCtx *ctx, const LangType *t, int depth);

static const RefineInfo *find_ref(const VerifyCtx *ctx, const char *name) {
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < ctx->n_refs; i++) {
    if (ctx->refs[i].name != NULL && strcmp(ctx->refs[i].name, name) == 0) {
      return &ctx->refs[i];
    }
  }
  return NULL;
}

static Val type_domain(const VerifyCtx *ctx, const LangType *t, int depth) {
  if (t == NULL || depth > 32) {
    return val_unknown();
  }
  switch (t->kind) {
    case LANG_TYPE_BOOL:
      return val_bool(BM_BOTH);
    case LANG_TYPE_I8:
      return val_int(-128, 127);
    case LANG_TYPE_I16:
      return val_int(-32768, 32767);
    case LANG_TYPE_I32:
      return val_int(-2147483648LL, 2147483647LL);
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
      return val_int(-(((lang_i128)1) << 63), (((lang_i128)1) << 63) - 1);
    case LANG_TYPE_U8:
      return val_int(0, 255);
    case LANG_TYPE_U16:
      return val_int(0, 65535);
    case LANG_TYPE_U32:
      return val_int(0, 4294967295LL);
    case LANG_TYPE_U64:
    case LANG_TYPE_USIZE:
      return val_int(0, (((lang_i128)1) << 64) - 1);
    case LANG_TYPE_F32:
      return val_float(-3.402823466e38, 3.402823466e38);
    case LANG_TYPE_F64:
      return val_float(-DBL_MAX, DBL_MAX);
    case LANG_TYPE_NAMED: {
      if (t->path.count == 1 && t->path.parts != NULL) {
        const RefineInfo *r = find_ref(ctx, t->path.parts[0]);
        if (r != NULL) {
          return type_domain(ctx, r->base_type, depth + 1);
        }
      }
      return val_unknown();
    }
    default:
      return val_unknown();
  }
}

static void apply_refinement_to_var(Env *env, const char *varname,
                                    const RefineInfo *r) {
  if (r == NULL || !r->has_pred || !r->parse_ok || r->pred == NULL) {
    return;
  }
  EnvVar *target = env_find(env, varname);
  if (target == NULL) {
    return;
  }
  Val saved = target->val;
  int was_impossible = env->impossible;
  size_t saved_facts = env->n_facts;
  const char *saved_alias = env->self_alias;
  env_set(env, "self", saved);
  env->self_alias = varname;
  refine_condition(env, r->pred, 1);
  env->self_alias = saved_alias;
  EnvVar *selfv = env_find(env, "self");
  if (selfv != NULL) {
    target = env_find(env, varname);
    if (target != NULL && strcmp(varname, "self") != 0) {
      target->val = selfv->val;
    }
  }
  if (strcmp(varname, "self") != 0) {
    /* Remove only the temporary self binding; fact invalidation is handled
     * below because recorded facts use the alias. */
    for (size_t i = 0; i < env->count; i++) {
      if (strcmp(env->vars[i].name, "self") == 0) {
        env->vars[i] = env->vars[env->count - 1u];
        env->count--;
        break;
      }
    }
  }
  if (env->impossible && !was_impossible) {
    /* An unsatisfiable refinement gives no usable fact; keep entry bound and
     * discard facts derived from the impossible predicate. */
    target = env_find(env, varname);
    if (target != NULL) {
      target->val = saved;
    }
    env->n_facts = saved_facts;
    env->impossible = was_impossible;
  }
}

/* ---- body analysis ------------------------------------------------- */

typedef struct BodyCtx {
  VerifyCtx *vctx;
  VExpr **ensures;
  EnsAcc *acc;
  size_t n_ensures;
  const char *fn_name;
  size_t *call_counts;
  size_t fresh_id;
} BodyCtx;

/* Replace `result` with the returned expression so linear relations such as
 * `result >= x` after `return x;` cancel symbolically.  Shared child nodes
 * are fine because the expression arena frees every node at most once. */
static VExpr *subst_result(VArena *a, VExpr *e, VExpr *ret, int depth) {
  if (e == NULL || ret == NULL || depth > 128) {
    return e;
  }
  if (e->kind == VE_IDENT && e->name != NULL &&
      strcmp(e->name, "result") == 0) {
    return ret;
  }
  if (e->kind == VE_UNARY) {
    VExpr *n = vnew(a, VE_UNARY);
    if (n == NULL) {
      return e;
    }
    n->uop = e->uop;
    n->lhs = subst_result(a, e->lhs, ret, depth + 1);
    return n;
  }
  if (e->kind == VE_BINARY) {
    VExpr *n = vnew(a, VE_BINARY);
    if (n == NULL) {
      return e;
    }
    n->bop = e->bop;
    n->lhs = subst_result(a, e->lhs, ret, depth + 1);
    n->rhs = subst_result(a, e->rhs, ret, depth + 1);
    return n;
  }
  return e;
}

static void check_ensures_at_return(BodyCtx *ctx, Env *env,
                                    VExpr *ret_expr, Val result) {
  Env tmp = *env;
  tmp.impossible = 0;
  env_assign(&tmp, "result", result);
  for (size_t i = 0; i < ctx->n_ensures; i++) {
    if (ctx->ensures[i] == NULL) {
      continue;
    }
    VExpr *expr =
        subst_result(ctx->vctx->arena, ctx->ensures[i], ret_expr, 0);
    const char *method = NULL;
    VDecision d = decide_formula(expr, &tmp, &method);
    ctx->acc[i].any = 1;
    if (method != NULL && strcmp(method, "linear-dnf") == 0) {
      ctx->acc[i].used_linear = 1;
    } else if (method != NULL && strcmp(method, "residual") == 0) {
      ctx->acc[i].used_residual = 1;
    }
    if (d == VD_FAILED) {
      ctx->acc[i].definite_false = 1;
      ctx->acc[i].all_true = 0;
    } else if (d != VD_PROVED) {
      ctx->acc[i].all_true = 0;
    }
  }
}

static LangVerifyObligation *add_status_obligation(
    VerifyCtx *ctx, const char *id, const char *kind, const char *subject,
    const char *file, uint32_t line, uint32_t col, const char *status,
    const char *message);

static FnSummary *find_fn_summary_idx(VerifyCtx *ctx, const char *name,
                                      size_t *out_idx) {
  if (ctx == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < ctx->n_fns; i++) {
    if (ctx->fns[i].name != NULL && strcmp(ctx->fns[i].name, name) == 0) {
      if (out_idx != NULL) {
        *out_idx = i;
      }
      return &ctx->fns[i];
    }
  }
  return NULL;
}

static VExpr *vclone_subst(VArena *a, const VExpr *e, const FnSummary *sum,
                           VExpr *const *args, const char *result_name,
                           VExpr *result_repl, int map_result, int depth) {
  if (e == NULL || depth > 128) {
    return NULL;
  }
  switch (e->kind) {
    case VE_INT:
      return vint(a, e->ival);
    case VE_BOOL:
      return vbool(a, e->bval);
    case VE_IDENT: {
      if (e->name == NULL) {
        return vident(a, NULL);
      }
      if (map_result && result_name != NULL &&
          strcmp(e->name, result_name) == 0) {
        return result_repl;
      }
      for (size_t i = 0; i < sum->n_params; i++) {
        if (sum->param_names[i] != NULL &&
            strcmp(e->name, sum->param_names[i]) == 0) {
          if (i < sum->n_params && args != NULL) {
            return args[i];
          }
        }
      }
      return vident(a, e->name);
    }
    case VE_FLOAT: {
      VExpr *n = vnew(a, VE_FLOAT);
      if (n != NULL) {
        n->fval = e->fval;
        n->bval = e->bval;
      }
      return n;
    }
    case VE_UNARY: {
      VExpr *n = vnew(a, VE_UNARY);
      if (n == NULL) {
        return NULL;
      }
      n->uop = e->uop;
      n->lhs = vclone_subst(a, e->lhs, sum, args, result_name, result_repl,
                            map_result, depth + 1);
      if (n->lhs == NULL) {
        return NULL;
      }
      return n;
    }
    case VE_BINARY: {
      VExpr *n = vnew(a, VE_BINARY);
      if (n == NULL) {
        return NULL;
      }
      n->bop = e->bop;
      n->lhs = vclone_subst(a, e->lhs, sum, args, result_name, result_repl,
                            map_result, depth + 1);
      n->rhs = vclone_subst(a, e->rhs, sum, args, result_name, result_repl,
                            map_result, depth + 1);
      if (n->lhs == NULL || n->rhs == NULL) {
        return NULL;
      }
      return n;
    }
    case VE_UNKNOWN:
    default:
      return vnew(a, VE_UNKNOWN);
  }
}

static VExpr **call_arg_exprs(VerifyCtx *ctx, const LangExpr *call) {
  size_t n = call->as.call.n_args;
  if (n == 0) {
    return NULL;
  }
  VExpr **args = (VExpr **)calloc(n, sizeof(*args));
  if (args == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < n; i++) {
    args[i] = conv_ast(ctx->arena, call->as.call.args[i]);
    if (args[i] == NULL) {
      args[i] = vnew(ctx->arena, VE_UNKNOWN);
    }
  }
  return args;
}

static void check_call_requires(BodyCtx *ctx, Env *env, FnSummary *sum,
                                const LangExpr *call, size_t call_ord,
                                VExpr *const *args) {
  VerifyCtx *vctx = ctx->vctx;
  for (size_t r = 0; r < sum->n_req; r++) {
    if (!sum->req_valid[r] || sum->req_exprs[r] == NULL) {
      continue;
    }
    char id[256];
    (void)snprintf(id, sizeof(id), "fn.%s.call.%s.%zu.requires.%zu",
                   ctx->fn_name != NULL ? ctx->fn_name : "<anonymous>",
                   sum->name, call_ord, r);
    VExpr *goal = vclone_subst(vctx->arena, sum->req_exprs[r], sum, args,
                               NULL, NULL, 0, 0);
    if (goal == NULL) {
      LangVerifyObligation *o = add_status_obligation(
          vctx, id, "requires", sum->name, vctx->path,
          call->span.line, call->span.column, "unproved",
          "callee precondition could not be instantiated at call site");
      ob_set_meta(o, "<unavailable>", "formula-rejected");
      continue;
    }
    char formula[512];
    vexpr_format(goal, formula, sizeof(formula));
    const char *method = NULL;
    VDecision d = decide_formula(goal, env, &method);
    LangVerifyObligation *o;
    if (d == VD_PROVED) {
      o = add_status_obligation(
          vctx, id, "requires", sum->name, vctx->path, call->span.line,
          call->span.column, "proved",
          "callee precondition discharged at call site");
    } else if (d == VD_FAILED) {
      o = add_status_obligation(
          vctx, id, "requires", sum->name, vctx->path, call->span.line,
          call->span.column, "failed",
          "callee precondition is unsatisfiable at call site");
    } else {
      o = add_status_obligation(
          vctx, id, "requires", sum->name, vctx->path, call->span.line,
          call->span.column, "runtime-checked",
          "callee precondition checked by callee entry contract (not "
          "discharged at call site)");
    }
    ob_set_meta(o, formula, method);
  }
}

static void propagate_callee_ensures(BodyCtx *ctx, Env *env, FnSummary *sum,
                                     const LangExpr *call, VExpr *result_repl,
                                     VExpr *const *args) {
  VerifyCtx *vctx = ctx->vctx;
  for (size_t e = 0; e < sum->n_ens; e++) {
    if (!sum->ens_valid[e] || sum->ens_exprs[e] == NULL) {
      continue;
    }
    VExpr *fact = vclone_subst(vctx->arena, sum->ens_exprs[e], sum, args,
                               "result", result_repl, 1, 0);
    if (fact != NULL) {
      env_add_fact(env, fact, 1);
    }
  }
  (void)call;
}

static int expr_is_direct_summary_call(VerifyCtx *ctx, const LangExpr *e,
                                       FnSummary **out_sum) {
  if (e == NULL || e->kind != LANG_EXPR_CALL ||
      e->as.call.callee == NULL ||
      e->as.call.callee->kind != LANG_EXPR_IDENT) {
    return 0;
  }
  FnSummary *sum =
      find_fn_summary_idx(ctx, e->as.call.callee->as.ident.name, NULL);
  if (sum == NULL || e->as.call.n_args != sum->n_params) {
    return 0;
  }
  if (out_sum != NULL) {
    *out_sum = sum;
  }
  return 1;
}

static int analyze_block(BodyCtx *ctx, Env *env, const LangBlock *b);
static int analyze_stmt(BodyCtx *ctx, Env *env, const LangStmt *st);

static void analyze_calls_expr(BodyCtx *ctx, Env *env, const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_CALL: {
      if (e->as.call.callee != NULL &&
          e->as.call.callee->kind == LANG_EXPR_IDENT) {
        size_t idx = 0;
        FnSummary *sum = find_fn_summary_idx(
            ctx->vctx, e->as.call.callee->as.ident.name, &idx);
        if (sum != NULL && e->as.call.n_args == sum->n_params) {
          size_t ord = 0;
          if (ctx->call_counts != NULL) {
            ord = ctx->call_counts[idx];
            ctx->call_counts[idx] = ord + 1u;
          }
          VExpr **args = call_arg_exprs(ctx->vctx, e);
          check_call_requires(ctx, env, sum, e, ord, args);
          free(args);
        }
      } else {
        analyze_calls_expr(ctx, env, e->as.call.callee);
      }
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        analyze_calls_expr(ctx, env, e->as.call.args[i]);
      }
      break;
    }
    case LANG_EXPR_UNARY:
      analyze_calls_expr(ctx, env, e->as.unary.operand);
      break;
    case LANG_EXPR_BINARY:
      analyze_calls_expr(ctx, env, e->as.binary.lhs);
      analyze_calls_expr(ctx, env, e->as.binary.rhs);
      break;
    case LANG_EXPR_ASSIGN:
      analyze_calls_expr(ctx, env, e->as.assign.target);
      analyze_calls_expr(ctx, env, e->as.assign.value);
      break;
    case LANG_EXPR_INDEX:
      analyze_calls_expr(ctx, env, e->as.index.base);
      analyze_calls_expr(ctx, env, e->as.index.index);
      break;
    case LANG_EXPR_FIELD:
      analyze_calls_expr(ctx, env, e->as.field.base);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        analyze_calls_expr(ctx, env, e->as.array.elems[i]);
      }
      break;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        analyze_calls_expr(ctx, env, e->as.tuple.elems[i]);
      }
      break;
    case LANG_EXPR_BLOCK:
      (void)analyze_block(ctx, env, e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      analyze_calls_expr(ctx, env, e->as.cast.operand);
      break;
    case LANG_EXPR_TRY:
      analyze_calls_expr(ctx, env, e->as.try_expr.operand);
      break;
    case LANG_EXPR_COALESCE:
      analyze_calls_expr(ctx, env, e->as.coalesce.lhs);
      analyze_calls_expr(ctx, env, e->as.coalesce.rhs);
      break;
    case LANG_EXPR_SPAWN:
      analyze_calls_expr(ctx, env, e->as.spawn.delay);
      analyze_calls_expr(ctx, env, e->as.spawn.call);
      break;
    case LANG_EXPR_TIMER:
      analyze_calls_expr(ctx, env, e->as.timer.call);
      break;
    default:
      break;
  }
}

static int analyze_block(BodyCtx *ctx, Env *env, const LangBlock *b);
static int analyze_stmt(BodyCtx *ctx, Env *env, const LangStmt *st);

static void mark_assigned_expr(Env *env, const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  if (e->kind == LANG_EXPR_ASSIGN && e->as.assign.target != NULL &&
      e->as.assign.target->kind == LANG_EXPR_IDENT) {
    const char *name = e->as.assign.target->as.ident.name;
    if (env_find(env, name) != NULL) {
      env_assign(env, name, val_unknown());
    } else {
      env_invalidate_facts(env, name);
    }
  }
}

static void mark_assigned_block(Env *env, const LangBlock *b);

static void mark_assigned_stmt(Env *env, const LangStmt *st) {
  if (st == NULL) {
    return;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      if (env_find(env, st->as.local.name) != NULL) {
        env_assign(env, st->as.local.name, val_unknown());
      } else {
        env_invalidate_facts(env, st->as.local.name);
      }
      mark_assigned_expr(env, st->as.local.init);
      break;
    case LANG_STMT_EXPR:
      mark_assigned_expr(env, st->as.expr_stmt.expr);
      break;
    case LANG_STMT_IF:
      mark_assigned_expr(env, st->as.if_stmt.cond);
      mark_assigned_block(env, st->as.if_stmt.then_block);
      if (st->as.if_stmt.else_if != NULL) {
        mark_assigned_stmt(env, st->as.if_stmt.else_if);
      }
      mark_assigned_block(env, st->as.if_stmt.else_block);
      break;
    case LANG_STMT_WHILE:
      mark_assigned_expr(env, st->as.while_stmt.cond);
      mark_assigned_block(env, st->as.while_stmt.body);
      break;
    case LANG_STMT_FOR:
      mark_assigned_block(env, st->as.for_stmt.body);
      break;
    case LANG_STMT_LOOP:
      mark_assigned_block(env, st->as.loop_stmt.body);
      break;
    case LANG_STMT_MATCH:
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        mark_assigned_block(env, st->as.match_stmt.arms[i].block);
      }
      break;
    case LANG_STMT_DEFER:
      mark_assigned_block(env, st->as.defer_stmt.body);
      break;
    default:
      break;
  }
}

static void mark_assigned_block(Env *env, const LangBlock *b) {
  if (b == NULL) {
    return;
  }
  for (size_t i = 0; i < b->count; i++) {
    mark_assigned_stmt(env, b->stmts[i]);
  }
}

static int analyze_if(BodyCtx *ctx, Env *env, const LangStmt *st) {
  const LangExpr *cond = st->as.if_stmt.cond;
  analyze_calls_expr(ctx, env, cond);
  VExpr *vcond = conv_ast(ctx->vctx->arena, cond);
  Env tenv = *env;
  if (vcond != NULL) {
    refine_condition(&tenv, vcond, 1);
  }
  int tfall = 0;
  if (!tenv.impossible) {
    tfall = analyze_block(ctx, &tenv, st->as.if_stmt.then_block);
  }
  Env eenv = *env;
  if (vcond != NULL) {
    refine_condition(&eenv, vcond, 0);
  }
  int efall = 0;
  if (!eenv.impossible) {
    if (st->as.if_stmt.else_block != NULL) {
      efall = analyze_block(ctx, &eenv, st->as.if_stmt.else_block);
    } else if (st->as.if_stmt.else_if != NULL) {
      efall = analyze_stmt(ctx, &eenv, st->as.if_stmt.else_if);
    } else {
      efall = 1;
    }
  }
  if (!tfall && !efall) {
    return 0;
  }
  if (tenv.impossible && !eenv.impossible) {
    *env = eenv;
  } else if (eenv.impossible && !tenv.impossible) {
    *env = tenv;
  } else if (tfall && efall) {
    env_join(env, &tenv, &eenv);
  } else if (tfall) {
    *env = tenv;
  } else {
    *env = eenv;
  }
  return 1;
}

static int analyze_stmt(BodyCtx *ctx, Env *env, const LangStmt *st) {
  if (st == NULL || env->impossible) {
    return 0;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL: {
      const LangExpr *init = st->as.local.init;
      analyze_calls_expr(ctx, env, init);
      Val v = val_unknown();
      FnSummary *call_sum = NULL;
      if (init != NULL) {
        if (expr_is_direct_summary_call(ctx->vctx, init, &call_sum)) {
          v = val_unknown();
        } else {
          v = eval_vexpr(conv_ast(ctx->vctx->arena, init), env);
        }
      }
      env_assign(env, st->as.local.name, v);
      if (call_sum != NULL) {
        VExpr **args = call_arg_exprs(ctx->vctx, init);
        VExpr *lhs = vident(ctx->vctx->arena, st->as.local.name);
        propagate_callee_ensures(ctx, env, call_sum, init, lhs, args);
        free(args);
      }
      return 1;
    }
    case LANG_STMT_EXPR: {
      const LangExpr *e = st->as.expr_stmt.expr;
      analyze_calls_expr(ctx, env, e);
      if (e != NULL && e->kind == LANG_EXPR_ASSIGN &&
          e->as.assign.target != NULL &&
          e->as.assign.target->kind == LANG_EXPR_IDENT) {
        Val v = eval_vexpr(conv_ast(ctx->vctx->arena, e->as.assign.value), env);
        env_assign(env, e->as.assign.target->as.ident.name, v);
      }
      return 1;
    }
    case LANG_STMT_RETURN: {
      const LangExpr *rv = st->as.return_stmt.value;
      analyze_calls_expr(ctx, env, rv);
      FnSummary *call_sum = NULL;
      if (rv != NULL && expr_is_direct_summary_call(ctx->vctx, rv, &call_sum)) {
        char buf[64];
        (void)snprintf(buf, sizeof(buf), "__call_result_%zu", ctx->fresh_id++);
        size_t blen = strlen(buf);
        const char *fresh = vstrdup(ctx->vctx->arena, buf, blen);
        VExpr *cid = vident(ctx->vctx->arena, fresh);
        Val v = val_unknown();
        env_assign(env, fresh, v);
        VExpr **args = call_arg_exprs(ctx->vctx, rv);
        propagate_callee_ensures(ctx, env, call_sum, rv, cid, args);
        free(args);
        check_ensures_at_return(ctx, env, cid, v);
        return 0;
      }
      Val v = val_unknown();
      VExpr *re = NULL;
      if (rv != NULL) {
        re = conv_ast(ctx->vctx->arena, rv);
        v = eval_vexpr(re, env);
      }
      check_ensures_at_return(ctx, env, re, v);
      return 0;
    }
    case LANG_STMT_IF:
      return analyze_if(ctx, env, st);
    case LANG_STMT_WHILE: {
      analyze_calls_expr(ctx, env, st->as.while_stmt.cond);
      VExpr *vcond = conv_ast(ctx->vctx->arena, st->as.while_stmt.cond);
      Env benv = *env;
      if (vcond != NULL) {
        refine_condition(&benv, vcond, 1);
      }
      if (!benv.impossible) {
        (void)analyze_block(ctx, &benv, st->as.while_stmt.body);
      }
      Env post = *env;
      if (vcond != NULL) {
        refine_condition(&post, vcond, 0);
      }
      mark_assigned_block(&post, st->as.while_stmt.body);
      if (post.impossible) {
        return 0;
      }
      *env = post;
      return 1;
    }
    case LANG_STMT_FOR: {
      analyze_calls_expr(ctx, env, st->as.for_stmt.iter);
      Env benv = *env;
      env_assign(&benv, st->as.for_stmt.var, val_unknown());
      (void)analyze_block(ctx, &benv, st->as.for_stmt.body);
      Env post = *env;
      mark_assigned_block(&post, st->as.for_stmt.body);
      *env = post;
      return 1;
    }
    case LANG_STMT_LOOP: {
      Env benv = *env;
      (void)analyze_block(ctx, &benv, st->as.loop_stmt.body);
      Env post = *env;
      mark_assigned_block(&post, st->as.loop_stmt.body);
      *env = post;
      return 1;
    }
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      return 0;
    case LANG_STMT_DEFER: {
      Env denv = *env;
      (void)analyze_block(ctx, &denv, st->as.defer_stmt.body);
      return 1;
    }
    case LANG_STMT_UNCHECKED:
      return analyze_block(ctx, env, st->as.unchecked_stmt.body);
    case LANG_STMT_SCOPE:
      return analyze_block(ctx, env, st->as.scope_stmt.body);
    case LANG_STMT_MATCH: {
      analyze_calls_expr(ctx, env, st->as.match_stmt.scrutinee);
      int any_fall = 0;
      Env merged;
      env_init(&merged);
      int have = 0;
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        Env aenv = *env;
        analyze_calls_expr(ctx, &aenv, arm->guard);
        if (arm->guard != NULL) {
          VExpr *g = conv_ast(ctx->vctx->arena, arm->guard);
          if (g != NULL) {
            refine_condition(&aenv, g, 1);
          }
        }
        if (aenv.impossible) {
          continue;
        }
        int fall = 0;
        if (arm->block != NULL) {
          fall = analyze_block(ctx, &aenv, arm->block);
        } else {
          fall = 1;
        }
        if (fall) {
          any_fall = 1;
          if (!have) {
            merged = aenv;
            have = 1;
          } else {
            Env tmp;
            env_join(&tmp, &merged, &aenv);
            merged = tmp;
          }
        }
      }
      if (!any_fall) {
        return 0;
      }
      *env = merged;
      return 1;
    }
    default:
      return 1;
  }
}

static int analyze_block(BodyCtx *ctx, Env *env, const LangBlock *b) {
  if (b == NULL || env->impossible) {
    return 0;
  }
  int fall = 1;
  for (size_t i = 0; i < b->count; i++) {
    if (!fall) {
      break;
    }
    fall = analyze_stmt(ctx, env, b->stmts[i]);
  }
  return fall;
}

/* ---- obligation generation ---------------------------------------- */

static LangVerifyObligation *add_status_obligation(
    VerifyCtx *ctx, const char *id, const char *kind, const char *subject,
    const char *file, uint32_t line, uint32_t col, const char *status,
    const char *message) {
  return ob_add(ctx->ob, id, kind, subject, file, line, col, status, message);
}

static VExpr *prepare_formula(VerifyCtx *ctx, const LangExpr *ast,
                              char *formula, size_t fcap, char *reason,
                              size_t rcap) {
  if (formula != NULL && fcap > 0) {
    formula[0] = '\0';
  }
  if (reason != NULL && rcap > 0) {
    reason[0] = '\0';
  }
  if (!ast_formula_validate(ast, reason, rcap, 0)) {
    if (formula != NULL && fcap > 0) {
      (void)snprintf(formula, fcap, "<rejected>");
    }
    return NULL;
  }
  VExpr *expr = conv_ast(ctx->arena, ast);
  if (!vexpr_formula_validate(expr, reason, rcap)) {
    if (formula != NULL && fcap > 0) {
      (void)snprintf(formula, fcap, "<rejected>");
    }
    return NULL;
  }
  if (formula != NULL && fcap > 0) {
    vexpr_format(expr, formula, fcap);
  }
  return expr;
}

static void record_formula_rejection(VerifyCtx *ctx, const char *id,
                                     const char *kind, const char *subject,
                                     LangSpan span, const char *reason) {
  char msg[256];
  (void)snprintf(msg, sizeof(msg), "predicate formula rejected: %s",
                 reason != NULL ? reason : "unsupported formula");
  LangVerifyObligation *o =
      add_status_obligation(ctx, id, kind, subject, ctx->path, span.line,
                            span.column, "unproved", msg);
  ob_set_meta(o, "<rejected>", "formula-rejected");
  ctx_add_diag(ctx, "E0353", span, "%s",
               reason != NULL ? reason : "unsupported formula");
}

static void verify_requires(VerifyCtx *ctx, const char *fn_name,
                            const LangContractClause *cl, const char *id,
                            Env *env) {
  uint32_t line = cl->span.line;
  uint32_t col = cl->span.column;
  char formula[512];
  char reason[192];
  VExpr *expr = prepare_formula(ctx, cl->expr, formula, sizeof(formula),
                                reason, sizeof(reason));
  if (expr == NULL) {
    record_formula_rejection(ctx, id, "requires", fn_name, cl->span, reason);
    return;
  }
  const char *method = NULL;
  VDecision d = decide_formula(expr, env, &method);
  LangVerifyObligation *o;
  if (d == VD_PROVED) {
    o = add_status_obligation(ctx, id, "requires", fn_name, ctx->path, line,
                              col, "proved",
                              "precondition holds for all inputs in "
                              "parameter domain");
  } else if (d == VD_FAILED) {
    o = add_status_obligation(ctx, id, "requires", fn_name, ctx->path, line,
                              col, "failed",
                              "precondition is unsatisfiable");
  } else {
    o = add_status_obligation(ctx, id, "requires", fn_name, ctx->path, line,
                              col, "runtime-checked",
                              "precondition checked at function entry");
  }
  ob_set_meta(o, formula, method);
  if (expr != NULL) {
    refine_condition(env, expr, 1);
  }
}

static void verify_contract_clause(VerifyCtx *ctx, const char *fn_name,
                                   const LangContractClause *cl,
                                   const char *kind, const char *id,
                                   const Env *env) {
  char formula[512];
  char reason[192];
  VExpr *expr = prepare_formula(ctx, cl->expr, formula, sizeof(formula),
                                reason, sizeof(reason));
  if (expr == NULL) {
    record_formula_rejection(ctx, id, kind, fn_name, cl->span, reason);
    return;
  }
  const char *method = NULL;
  VDecision d = decide_formula(expr, env, &method);
  const char *status;
  const char *msg;
  if (d == VD_PROVED) {
    status = "proved";
    msg = "clause holds under assumptions";
  } else if (d == VD_FAILED) {
    status = "failed";
    msg = "clause is false under assumptions";
  } else {
    status = "runtime-checked";
    msg = "clause checked at runtime";
  }
  LangVerifyObligation *o =
      add_status_obligation(ctx, id, kind, fn_name, ctx->path, cl->span.line,
                            cl->span.column, status, msg);
  ob_set_meta(o, formula, method);
}

static void verify_unchecked_block(VerifyCtx *ctx, const Env *consts,
                                   const char *fn_name, size_t *ord,
                                   const LangBlock *b);

static void verify_function(VerifyCtx *ctx, LangItem *it,
                            const Env *global_consts) {
  const char *fn_name = it->name != NULL ? it->name : "<anonymous>";
  size_t unchecked_ord = 0;
  if (it->as.fn.body != NULL) {
    verify_unchecked_block(ctx, global_consts, fn_name, &unchecked_ord,
                           it->as.fn.body);
  }
  size_t n_contracts = it->as.fn.n_contracts;
  LangContractClause *contracts = it->as.fn.contracts;

  /* Stable IDs use source-order ordinals per clause kind. */
  char **ids = NULL;
  size_t *ord = NULL;
  if (n_contracts > 0) {
    ids = (char **)calloc(n_contracts, sizeof(*ids));
    ord = (size_t *)calloc(n_contracts, sizeof(*ord));
    if (ids == NULL || ord == NULL) {
      free(ids);
      free(ord);
      return;
    }
    for (size_t i = 0; i < n_contracts; i++) {
      const char *kw = contracts[i].keyword != NULL ? contracts[i].keyword
                                                    : "requires";
      size_t n = 0;
      for (size_t j = 0; j < i; j++) {
        const char *kj = contracts[j].keyword != NULL ? contracts[j].keyword
                                                      : "requires";
        if (strcmp(kj, kw) == 0) {
          n++;
        }
      }
      ord[i] = n;
      ids[i] = (char *)malloc(256u);
      if (ids[i] != NULL) {
        (void)snprintf(ids[i], 256u, "fn.%s.%s.%zu", fn_name, kw, n);
      }
    }
  }

  Env env;
  env_init(&env);
  for (size_t i = 0; i < it->as.fn.n_params; i++) {
    const LangParam *p = &it->as.fn.params[i];
    Val domain = type_domain(ctx, p->type, 0);
    env_set(&env, p->name, domain);
  }
  for (size_t i = 0; i < it->as.fn.n_params; i++) {
    const LangParam *p = &it->as.fn.params[i];
    if (p->type != NULL && p->type->kind == LANG_TYPE_NAMED &&
        p->type->path.count == 1 && p->type->path.parts != NULL) {
      const RefineInfo *r = find_ref(ctx, p->type->path.parts[0]);
      apply_refinement_to_var(&env, p->name, r);
    }
  }
  for (size_t i = 0; i < global_consts->count; i++) {
    if (env_find(&env, global_consts->vars[i].name) == NULL) {
      env_set(&env, global_consts->vars[i].name, global_consts->vars[i].val);
    }
  }

  /* Requires first: they are assumptions for the rest of the function. */
  for (size_t i = 0; i < n_contracts; i++) {
    const char *kw = contracts[i].keyword;
    if (kw != NULL && strcmp(kw, "requires") == 0 && ids[i] != NULL) {
      verify_requires(ctx, fn_name, &contracts[i], ids[i], &env);
    }
  }
  for (size_t i = 0; i < n_contracts; i++) {
    const char *kw = contracts[i].keyword;
    if (kw != NULL && strcmp(kw, "requires") != 0 && ids[i] != NULL) {
      if (strcmp(kw, "ensures") == 0) {
        continue;
      }
      if (strcmp(kw, "invariant") == 0) {
        verify_contract_clause(ctx, fn_name, &contracts[i], kw, ids[i], &env);
      } else if (strcmp(kw, "decreases") == 0) {
        char base_formula[512];
        char reason[192];
        VExpr *expr = prepare_formula(ctx, contracts[i].expr, base_formula,
                                      sizeof(base_formula), reason,
                                      sizeof(reason));
        if (expr == NULL) {
          record_formula_rejection(ctx, ids[i], kw, fn_name,
                                   contracts[i].span, reason);
        } else {
          VExpr *nonneg = vbin(ctx->arena, LANG_BIN_GE, expr,
                               vint(ctx->arena, 0));
          char formula[600];
          (void)snprintf(formula, sizeof(formula), "(%s) >= 0",
                         base_formula);
          const char *method = NULL;
          VDecision d = decide_formula(nonneg, &env, &method);
          LangVerifyObligation *o;
          if (d == VD_PROVED) {
            o = add_status_obligation(
                ctx, ids[i], kw, fn_name, ctx->path, contracts[i].span.line,
                contracts[i].span.column, "proved",
                "decreases measure proved non-negative on entry");
          } else if (d == VD_FAILED) {
            o = add_status_obligation(
                ctx, ids[i], kw, fn_name, ctx->path, contracts[i].span.line,
                contracts[i].span.column, "failed",
                "decreases measure is negative on entry");
          } else {
            o = add_status_obligation(
                ctx, ids[i], kw, fn_name, ctx->path, contracts[i].span.line,
                contracts[i].span.column, "runtime-checked",
                "decreases measure checked non-negative at entry");
          }
          ob_set_meta(o, formula, method);
        }
      } else {
        add_status_obligation(ctx, ids[i], kw, fn_name, ctx->path,
                              contracts[i].span.line,
                              contracts[i].span.column, "unproved",
                              "unsupported contract clause");
      }
    }
  }

  /* Collect ensures clauses for return-path analysis. */
  size_t n_ensures = 0;
  for (size_t i = 0; i < n_contracts; i++) {
    if (contracts[i].keyword != NULL &&
        strcmp(contracts[i].keyword, "ensures") == 0) {
      n_ensures++;
    }
  }
  VExpr **ensure_exprs = NULL;
  EnsAcc *acc = NULL;
  size_t *ensure_idx = NULL;
  char (*ensure_formulas)[512] = NULL;
  if (n_ensures > 0) {
    ensure_exprs = (VExpr **)calloc(n_ensures, sizeof(*ensure_exprs));
    acc = (EnsAcc *)calloc(n_ensures, sizeof(*acc));
    ensure_idx = (size_t *)calloc(n_ensures, sizeof(*ensure_idx));
    ensure_formulas = calloc(n_ensures, sizeof(*ensure_formulas));
    if (ensure_exprs == NULL || acc == NULL || ensure_idx == NULL ||
        ensure_formulas == NULL) {
      free(ensure_exprs);
      free(acc);
      free(ensure_idx);
      free(ensure_formulas);
      free(ids);
      free(ord);
      return;
    }
    size_t k = 0;
    for (size_t i = 0; i < n_contracts; i++) {
      if (contracts[i].keyword != NULL &&
          strcmp(contracts[i].keyword, "ensures") == 0) {
        char reason[192];
        ensure_exprs[k] = prepare_formula(
            ctx, contracts[i].expr, ensure_formulas[k], 512, reason,
            sizeof(reason));
        if (ensure_exprs[k] == NULL) {
          record_formula_rejection(ctx, ids[i], "ensures", fn_name,
                                   contracts[i].span, reason);
        }
        acc[k].any = 0;
        acc[k].definite_false = 0;
        acc[k].all_true = 1;
        ensure_idx[k] = i;
        k++;
      }
    }
  }

  size_t *call_counts = NULL;
  if (ctx->n_fns > 0) {
    call_counts = (size_t *)calloc(ctx->n_fns, sizeof(*call_counts));
  }
  BodyCtx bctx;
  bctx.vctx = ctx;
  bctx.ensures = ensure_exprs;
  bctx.acc = acc;
  bctx.n_ensures = n_ensures;
  bctx.fn_name = fn_name;
  bctx.call_counts = call_counts;
  bctx.fresh_id = 0;

  int fall = 1;
  if (it->as.fn.body != NULL) {
    Env body_env = env;
    body_env.impossible = 0;
    fall = analyze_block(&bctx, &body_env, it->as.fn.body);
  }
  if (n_ensures > 0 && (fall || it->as.fn.body == NULL)) {
    Env tmp = env;
    tmp.impossible = 0;
    check_ensures_at_return(&bctx, &tmp, NULL, val_unknown());
  }
  for (size_t k = 0; k < n_ensures; k++) {
    size_t i = ensure_idx[k];
    if (ids[i] == NULL || ensure_exprs[k] == NULL) {
      continue;
    }
    const char *status;
    const char *msg;
    if (acc[k].definite_false) {
      status = "failed";
      msg = "postcondition is definitely violated on a return path";
    } else if (acc[k].all_true) {
      status = "proved";
      msg = "postcondition proved on all return paths";
    } else {
      status = "runtime-checked";
      msg = "postcondition checked at return";
    }
    LangVerifyObligation *o =
        add_status_obligation(ctx, ids[i], "ensures", fn_name, ctx->path,
                              contracts[i].span.line,
                              contracts[i].span.column, status, msg);
    const char *emethod = "interval";
    if (acc[k].used_linear) {
      emethod = "linear-dnf";
    } else if (acc[k].used_residual) {
      emethod = "residual";
    }
    ob_set_meta(o, ensure_formulas[k], emethod);
  }

  free(call_counts);
  free(ensure_exprs);
  free(acc);
  free(ensure_idx);
  free(ensure_formulas);
  if (ids != NULL) {
    for (size_t i = 0; i < n_contracts; i++) {
      free(ids[i]);
    }
  }
  free(ids);
  free(ord);
}

static void verify_unchecked_expr(VerifyCtx *ctx, const Env *consts,
                                  const char *fn_name, size_t *ord,
                                  const LangExpr *e);

static void verify_unchecked_block(VerifyCtx *ctx, const Env *consts,
                                   const char *fn_name, size_t *ord,
                                   const LangBlock *b) {
  if (b == NULL) {
    return;
  }
  for (size_t i = 0; i < b->count; i++) {
    const LangStmt *st = b->stmts[i];
    if (st == NULL) {
      continue;
    }
    switch (st->kind) {
      case LANG_STMT_LOCAL:
        verify_unchecked_expr(ctx, consts, fn_name, ord, st->as.local.init);
        break;
      case LANG_STMT_EXPR:
        verify_unchecked_expr(ctx, consts, fn_name, ord,
                              st->as.expr_stmt.expr);
        break;
      case LANG_STMT_IF:
        verify_unchecked_expr(ctx, consts, fn_name, ord,
                              st->as.if_stmt.cond);
        verify_unchecked_block(ctx, consts, fn_name, ord,
                               st->as.if_stmt.then_block);
        verify_unchecked_block(ctx, consts, fn_name, ord,
                               st->as.if_stmt.else_block);
        break;
      case LANG_STMT_WHILE:
        verify_unchecked_expr(ctx, consts, fn_name, ord,
                              st->as.while_stmt.cond);
        verify_unchecked_block(ctx, consts, fn_name, ord,
                               st->as.while_stmt.body);
        break;
      case LANG_STMT_FOR:
        verify_unchecked_expr(ctx, consts, fn_name, ord,
                              st->as.for_stmt.iter);
        verify_unchecked_block(ctx, consts, fn_name, ord,
                               st->as.for_stmt.body);
        break;
      case LANG_STMT_LOOP:
        verify_unchecked_block(ctx, consts, fn_name, ord,
                               st->as.loop_stmt.body);
        break;
      case LANG_STMT_RETURN:
        verify_unchecked_expr(ctx, consts, fn_name, ord,
                              st->as.return_stmt.value);
        break;
      case LANG_STMT_DEFER:
        verify_unchecked_block(ctx, consts, fn_name, ord,
                               st->as.defer_stmt.body);
        break;
      case LANG_STMT_MATCH:
        verify_unchecked_expr(ctx, consts, fn_name, ord,
                              st->as.match_stmt.scrutinee);
        for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
          const LangMatchArm *arm = &st->as.match_stmt.arms[a];
          verify_unchecked_expr(ctx, consts, fn_name, ord, arm->guard);
          verify_unchecked_block(ctx, consts, fn_name, ord, arm->block);
          verify_unchecked_expr(ctx, consts, fn_name, ord, arm->expr);
        }
        break;
      case LANG_STMT_UNCHECKED: {
        char id[256];
        (void)snprintf(id, sizeof(id), "fn.%s.unchecked.%zu", fn_name,
                       (*ord)++);
        const LangExpr *req = st->as.unchecked_stmt.requires;
        if (req != NULL) {
          char formula[512];
          char reason[192];
          VExpr *expr = prepare_formula(ctx, req, formula, sizeof(formula),
                                        reason, sizeof(reason));
          if (expr == NULL) {
            record_formula_rejection(ctx, id, "unchecked", fn_name,
                                     req->span, reason);
          } else {
            const char *method = NULL;
            VDecision d = decide_formula(expr, consts, &method);
            LangVerifyObligation *o;
            if (d == VD_PROVED) {
              o = add_status_obligation(
                  ctx, id, "unchecked", fn_name, ctx->path, req->span.line,
                  req->span.column, "proved",
                  "unchecked precondition proved by static analysis");
            } else if (d == VD_FAILED) {
              o = add_status_obligation(
                  ctx, id, "unchecked", fn_name, ctx->path, req->span.line,
                  req->span.column, "failed",
                  "unchecked precondition is unsatisfiable");
            } else {
              o = add_status_obligation(
                  ctx, id, "unchecked", fn_name, ctx->path, req->span.line,
                  req->span.column, "runtime-checked",
                  "unchecked precondition checked at runtime");
            }
            ob_set_meta(o, formula, method);
          }
        } else {
          LangVerifyObligation *o = add_status_obligation(
              ctx, id, "unchecked", fn_name, ctx->path, st->span.line,
              st->span.column, "runtime-checked",
              "unchecked block justified by reason string");
          ob_set_meta(o, "<none>", "reason");
        }
        verify_unchecked_expr(ctx, consts, fn_name, ord, req);
        verify_unchecked_block(ctx, consts, fn_name, ord,
                               st->as.unchecked_stmt.body);
        break;
      }
      case LANG_STMT_SCOPE:
        verify_unchecked_block(ctx, consts, fn_name, ord,
                               st->as.scope_stmt.body);
        break;
      case LANG_STMT_BREAK:
      case LANG_STMT_CONTINUE:
        break;
    }
  }
}

static void verify_unchecked_expr(VerifyCtx *ctx, const Env *consts,
                                  const char *fn_name, size_t *ord,
                                  const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_UNARY:
      verify_unchecked_expr(ctx, consts, fn_name, ord,
                            e->as.unary.operand);
      break;
    case LANG_EXPR_BINARY:
      verify_unchecked_expr(ctx, consts, fn_name, ord, e->as.binary.lhs);
      verify_unchecked_expr(ctx, consts, fn_name, ord, e->as.binary.rhs);
      break;
    case LANG_EXPR_ASSIGN:
      verify_unchecked_expr(ctx, consts, fn_name, ord, e->as.assign.target);
      verify_unchecked_expr(ctx, consts, fn_name, ord, e->as.assign.value);
      break;
    case LANG_EXPR_CALL:
      verify_unchecked_expr(ctx, consts, fn_name, ord, e->as.call.callee);
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        verify_unchecked_expr(ctx, consts, fn_name, ord,
                              e->as.call.args[i]);
      }
      break;
    case LANG_EXPR_INDEX:
      verify_unchecked_expr(ctx, consts, fn_name, ord, e->as.index.base);
      verify_unchecked_expr(ctx, consts, fn_name, ord, e->as.index.index);
      break;
    case LANG_EXPR_FIELD:
      verify_unchecked_expr(ctx, consts, fn_name, ord, e->as.field.base);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        verify_unchecked_expr(ctx, consts, fn_name, ord,
                              e->as.array.elems[i]);
      }
      break;
    case LANG_EXPR_BLOCK:
      verify_unchecked_block(ctx, consts, fn_name, ord,
                             e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      verify_unchecked_expr(ctx, consts, fn_name, ord,
                            e->as.cast.operand);
      break;
    case LANG_EXPR_TRY:
      verify_unchecked_expr(ctx, consts, fn_name, ord,
                            e->as.try_expr.operand);
      break;
    case LANG_EXPR_COALESCE:
      verify_unchecked_expr(ctx, consts, fn_name, ord,
                            e->as.coalesce.lhs);
      verify_unchecked_expr(ctx, consts, fn_name, ord,
                            e->as.coalesce.rhs);
      break;
    case LANG_EXPR_SPAWN:
      verify_unchecked_expr(ctx, consts, fn_name, ord,
                            e->as.spawn.delay);
      verify_unchecked_expr(ctx, consts, fn_name, ord,
                            e->as.spawn.call);
      break;
    case LANG_EXPR_TIMER:
      verify_unchecked_expr(ctx, consts, fn_name, ord,
                            e->as.timer.call);
      break;
    default:
      break;
  }
}

static void verify_unchecked_impl(VerifyCtx *ctx, LangItem *it,
                                  const Env *consts) {
  if (it == NULL || it->kind != LANG_ITEM_IMPL ||
      !it->as.methods.is_unchecked) {
    return;
  }
  char tb[128];
  lang_type_format(it->as.methods.for_type, tb, sizeof(tb));
  const char *trait =
      it->name != NULL ? it->name : "<anonymous>";
  char id[256];
  (void)snprintf(id, sizeof(id), "impl.%s.%s.unchecked.0", trait, tb);
  const char *subject = tb;
  LangSpan span = it->as.methods.unchecked_span.line != 0
                      ? it->as.methods.unchecked_span
                      : it->span;
  const LangExpr *req = it->as.methods.unchecked_requires;
  if (req != NULL) {
    char formula[512];
    char reason[192];
    VExpr *expr = prepare_formula(ctx, req, formula, sizeof(formula), reason,
                                  sizeof(reason));
    if (expr == NULL) {
      record_formula_rejection(ctx, id, "unchecked", subject, span, reason);
    } else {
      const char *method = NULL;
      VDecision d = decide_formula(expr, consts, &method);
      LangVerifyObligation *o = add_status_obligation(
          ctx, id, "unchecked", subject, ctx->path, span.line, span.column,
          d == VD_PROVED ? "proved"
                         : (d == VD_FAILED ? "failed" : "unproved"),
          d == VD_PROVED
              ? "unchecked impl precondition proved by static analysis"
              : (d == VD_FAILED
                     ? "unchecked impl precondition is unsatisfiable"
                     : "unchecked impl precondition not discharged by "
                       "static analysis; add a waiver"));
      ob_set_meta(o, formula, method);
    }
  } else {
    LangVerifyObligation *o = add_status_obligation(
        ctx, id, "unchecked", subject, ctx->path, span.line, span.column,
        "unproved",
        "unchecked impl has no discharged precondition; add requires or a "
        "waiver");
    ob_set_meta(o, "<none>", "missing-precondition");
  }
}

static void verify_item_recursive(VerifyCtx *ctx, LangItem *it,
                                  const Env *global_consts) {
  if (it == NULL) {
    return;
  }
  if (it->kind == LANG_ITEM_FN) {
    verify_function(ctx, it, global_consts);
  } else if (it->kind == LANG_ITEM_IMPL || it->kind == LANG_ITEM_TRAIT) {
    if (it->kind == LANG_ITEM_IMPL) {
      verify_unchecked_impl(ctx, it, global_consts);
    }
    for (size_t i = 0; i < it->as.methods.n_methods; i++) {
      verify_item_recursive(ctx, it->as.methods.methods[i], global_consts);
    }
  }
}

/* Recover the `where` predicate text from the source span of a type item.
 * Returns 1 when a predicate was found (pred_text/pred_len/line/col set). */
static int extract_where_predicate(const char *path, const char *src,
                                   size_t len, const LangItem *it,
                                   char **out_text, size_t *out_len,
                                   uint32_t *out_line, uint32_t *out_col) {
  *out_text = NULL;
  *out_len = 0;
  *out_line = it->name_span.line;
  *out_col = it->name_span.column;
  LangToken *toks = NULL;
  size_t n_toks = 0;
  LangDiag d;
  lang_diag_init(&d);
  if (lang_lex_all(src, len, path, &toks, &n_toks, &d) != 0) {
    return 0;
  }
  size_t start = it->span.offset;
  size_t end = start + it->span.length;
  size_t where_i = 0;
  int found = 0;
  for (size_t i = 0; i < n_toks; i++) {
    if (toks[i].kind == LANG_TOK_EOF) {
      break;
    }
    size_t off = toks[i].offset;
    if (off < start) {
      continue;
    }
    if (off >= end) {
      break;
    }
    if (toks[i].kind == LANG_TOK_KW_WHERE) {
      where_i = i;
      found = 1;
      break;
    }
  }
  if (!found) {
    lang_tokens_free(toks);
    return 0;
  }
  size_t j = where_i + 1u;
  if (j < n_toks && toks[j].kind != LANG_TOK_EOF &&
      toks[j].kind != LANG_TOK_SEMI) {
    size_t pstart = toks[j].offset;
    size_t k = j;
    while (k < n_toks && toks[k].kind != LANG_TOK_SEMI &&
           toks[k].kind != LANG_TOK_EOF) {
      k++;
    }
    size_t pend = k < n_toks ? toks[k].offset : len;
    if (pend > len) {
      pend = len;
    }
    if (pend >= pstart) {
      size_t plen = pend - pstart;
      char *text = (char *)malloc(plen + 1u);
      if (text != NULL) {
        memcpy(text, src + pstart, plen);
        text[plen] = '\0';
        *out_text = text;
        *out_len = plen;
        *out_line = toks[j].line;
        *out_col = toks[j].column;
      }
    }
  }
  lang_tokens_free(toks);
  return *out_text != NULL;
}

static void collect_refinements(VerifyCtx *ctx, const char *src, size_t len) {
  size_t n = 0;
  for (size_t i = 0; i < ctx->mod->n_items; i++) {
    if (ctx->mod->items[i]->kind == LANG_ITEM_TYPE &&
        ctx->mod->items[i]->name != NULL) {
      n++;
    }
  }
  if (n == 0) {
    return;
  }
  ctx->refs = (RefineInfo *)calloc(n, sizeof(*ctx->refs));
  if (ctx->refs == NULL) {
    return;
  }
  ctx->n_refs = n;
  size_t k = 0;
  for (size_t i = 0; i < ctx->mod->n_items; i++) {
    LangItem *it = ctx->mod->items[i];
    if (it->kind != LANG_ITEM_TYPE || it->name == NULL) {
      continue;
    }
    RefineInfo *r = &ctx->refs[k++];
    r->name = it->name;
    r->base_type = it->as.type_decl.type;
    char *pred_text = NULL;
    size_t pred_len = 0;
    uint32_t line = it->name_span.line;
    uint32_t col = it->name_span.column;
    if (extract_where_predicate(ctx->path, src, len, it, &pred_text,
                                &pred_len, &line, &col)) {
      r->has_pred = 1;
      r->line = line;
      r->column = col;
      r->pred = parse_predicate(ctx->arena, pred_text, pred_len, line, col);
      r->parse_ok = r->pred != NULL ? 1 : 0;
      free(pred_text);
    }
  }
}

static void free_fn_summaries(VerifyCtx *ctx) {
  if (ctx == NULL || ctx->fns == NULL) {
    return;
  }
  for (size_t i = 0; i < ctx->n_fns; i++) {
    FnSummary *f = &ctx->fns[i];
    free(f->param_names);
    free(f->req_exprs);
    free(f->req_valid);
    free(f->ens_exprs);
    free(f->ens_valid);
  }
  free(ctx->fns);
  ctx->fns = NULL;
  ctx->n_fns = 0;
}

static void build_fn_summaries(VerifyCtx *ctx) {
  size_t n = 0;
  for (size_t i = 0; i < ctx->mod->n_items; i++) {
    if (ctx->mod->items[i]->kind == LANG_ITEM_FN &&
        ctx->mod->items[i]->name != NULL) {
      n++;
    }
  }
  if (n == 0) {
    return;
  }
  ctx->fns = (FnSummary *)calloc(n, sizeof(*ctx->fns));
  if (ctx->fns == NULL) {
    return;
  }
  size_t k = 0;
  for (size_t i = 0; i < ctx->mod->n_items; i++) {
    LangItem *it = ctx->mod->items[i];
    if (it->kind != LANG_ITEM_FN || it->name == NULL) {
      continue;
    }
    FnSummary *f = &ctx->fns[k++];
    f->name = it->name;
    f->n_params = it->as.fn.n_params;
    if (f->n_params > 0) {
      f->param_names =
          (const char **)calloc(f->n_params, sizeof(*f->param_names));
    }
    for (size_t p = 0; p < f->n_params; p++) {
      if (f->param_names != NULL) {
        f->param_names[p] = it->as.fn.params[p].name;
      }
    }
    size_t nr = 0;
    size_t ne = 0;
    for (size_t c = 0; c < it->as.fn.n_contracts; c++) {
      const char *kw = it->as.fn.contracts[c].keyword;
      if (kw != NULL && strcmp(kw, "requires") == 0) {
        nr++;
      } else if (kw != NULL && strcmp(kw, "ensures") == 0) {
        ne++;
      }
    }
    if (nr > 0) {
      f->req_exprs = (VExpr **)calloc(nr, sizeof(*f->req_exprs));
      f->req_valid = (int *)calloc(nr, sizeof(*f->req_valid));
    }
    if (ne > 0) {
      f->ens_exprs = (VExpr **)calloc(ne, sizeof(*f->ens_exprs));
      f->ens_valid = (int *)calloc(ne, sizeof(*f->ens_valid));
    }
    size_t ri = 0;
    size_t ei = 0;
    for (size_t c = 0; c < it->as.fn.n_contracts; c++) {
      const LangContractClause *cl = &it->as.fn.contracts[c];
      const char *kw = cl->keyword;
      if (kw == NULL) {
        continue;
      }
      int is_req = strcmp(kw, "requires") == 0;
      int is_ens = strcmp(kw, "ensures") == 0;
      if (!is_req && !is_ens) {
        continue;
      }
      size_t slot = is_req ? ri++ : ei++;
      char reason[192];
      VExpr *expr = NULL;
      int valid = 0;
      if (ast_formula_validate(cl->expr, reason, sizeof(reason), 0)) {
        expr = conv_ast(ctx->arena, cl->expr);
        if (vexpr_formula_validate(expr, reason, sizeof(reason))) {
          valid = 1;
        }
      }
      if (is_req) {
        if (f->req_exprs != NULL) {
          f->req_exprs[slot] = valid ? expr : NULL;
        }
        if (f->req_valid != NULL) {
          f->req_valid[slot] = valid;
        }
      } else {
        if (f->ens_exprs != NULL) {
          f->ens_exprs[slot] = valid ? expr : NULL;
        }
        if (f->ens_valid != NULL) {
          f->ens_valid[slot] = valid;
        }
      }
    }
    f->n_req = nr;
    f->n_ens = ne;
  }
  ctx->n_fns = k;
}

static void verify_refinements(VerifyCtx *ctx) {
  for (size_t i = 0; i < ctx->n_refs; i++) {
    RefineInfo *r = &ctx->refs[i];
    if (!r->has_pred) {
      continue;
    }
    char id[256];
    (void)snprintf(id, sizeof(id), "type.%s.where.0", r->name);
    LangSpan span = {r->line, r->column, r->line, r->column + 1u, 0, 0};
    if (!r->parse_ok || r->pred == NULL) {
      record_formula_rejection(ctx, id, "refinement", r->name, span,
                               "malformed or unsupported refinement "
                               "predicate");
      continue;
    }
    char reason[192];
    if (!vexpr_formula_validate(r->pred, reason, sizeof(reason))) {
      record_formula_rejection(ctx, id, "refinement", r->name, span, reason);
      continue;
    }
    char formula[512];
    vexpr_format(r->pred, formula, sizeof(formula));
    Env env;
    env_init(&env);
    Val domain = type_domain(ctx, r->base_type, 0);
    env_set(&env, "self", domain);
    const char *method = NULL;
    VDecision d = decide_formula(r->pred, &env, &method);
    LangVerifyObligation *o;
    if (d == VD_PROVED) {
      o = add_status_obligation(ctx, id, "refinement", r->name, ctx->path,
                                r->line, r->column, "proved",
                                "refinement predicate holds for all values "
                                "of the base type");
    } else if (d == VD_FAILED) {
      o = add_status_obligation(ctx, id, "refinement", r->name, ctx->path,
                                r->line, r->column, "failed",
                                "refinement predicate is unsatisfiable for "
                                "the base type");
    } else {
      o = add_status_obligation(ctx, id, "refinement", r->name, ctx->path,
                                r->line, r->column, "runtime-checked",
                                "refinement predicate checked at "
                                "construction/boundary");
    }
    ob_set_meta(o, formula, method);
  }
}

static void collect_consts(VerifyCtx *ctx, Env *consts) {
  env_init(consts);
  for (size_t i = 0; i < ctx->mod->n_items; i++) {
    LangItem *it = ctx->mod->items[i];
    if (it->kind == LANG_ITEM_CONST && it->name != NULL &&
        it->as.const_decl.init != NULL) {
      VExpr *v = conv_ast(ctx->arena, it->as.const_decl.init);
      env_set(consts, it->name, eval_vexpr(v, consts));
    }
  }
}

/* ------------------------------------------------------------------ */
/* Waiver application and rendering                                    */
/* ------------------------------------------------------------------ */

static int cmp_obligation(const void *pa, const void *pb) {
  const LangVerifyObligation *a = (const LangVerifyObligation *)pa;
  const LangVerifyObligation *b = (const LangVerifyObligation *)pb;
  int c = strcmp(a->file, b->file);
  if (c != 0) {
    return c;
  }
  if (a->line != b->line) {
    return a->line < b->line ? -1 : 1;
  }
  if (a->column != b->column) {
    return a->column < b->column ? -1 : 1;
  }
  return strcmp(a->id, b->id);
}

static int cmp_diagnostic(const void *pa, const void *pb) {
  const LangVerifyDiagnostic *a = (const LangVerifyDiagnostic *)pa;
  const LangVerifyDiagnostic *b = (const LangVerifyDiagnostic *)pb;
  int c = strcmp(a->file, b->file);
  if (c != 0) {
    return c;
  }
  if (a->line != b->line) {
    return a->line < b->line ? -1 : 1;
  }
  if (a->column != b->column) {
    return a->column < b->column ? -1 : 1;
  }
  c = strcmp(a->code, b->code);
  if (c != 0) {
    return c;
  }
  return strcmp(a->message, b->message);
}

static void apply_waivers_and_summarize(LangVerifyReport *rep, OblBuilder *b,
                                        const LangWaiverRegistry *waivers,
                                        LangVerifyDiagnostic *diags,
                                        size_t n_diags) {
  for (size_t i = 0; i < b->count; i++) {
    LangVerifyObligation *o = &b->items[i];
    const LangWaiverEntry *w = lang_waiver_registry_find(waivers, o->id);
    if (w != NULL) {
      char msg[sizeof(o->message)];
      (void)snprintf(msg, sizeof(msg), "waived: %s", w->reason);
      (void)snprintf(o->status, sizeof(o->status), "%s", "waived");
      (void)snprintf(o->message, sizeof(o->message), "%s", msg);
      (void)snprintf(o->waiver_reason, sizeof(o->waiver_reason), "%s",
                     w->reason);
      (void)snprintf(o->solver, sizeof(o->solver), "%s", "waiver");
      (void)snprintf(o->receipt, sizeof(o->receipt),
                     "solver=verify-v1;method=waiver;verdict=waived");
    }
  }
  if (b->count > 1) {
    qsort(b->items, b->count, sizeof(*b->items), cmp_obligation);
  }
  if (n_diags > 1) {
    qsort(diags, n_diags, sizeof(*diags), cmp_diagnostic);
  }
  rep->obligations = b->items;
  rep->count = b->count;
  rep->diagnostics = diags;
  rep->diagnostic_count = n_diags;
  rep->proved = 0;
  rep->runtime_checked = 0;
  rep->unproved = 0;
  rep->failed = 0;
  rep->waived = 0;
  for (size_t i = 0; i < b->count; i++) {
    const char *st = b->items[i].status;
    if (strcmp(st, "proved") == 0) {
      rep->proved++;
    } else if (strcmp(st, "runtime-checked") == 0) {
      rep->runtime_checked++;
    } else if (strcmp(st, "unproved") == 0) {
      rep->unproved++;
    } else if (strcmp(st, "failed") == 0) {
      rep->failed++;
    } else if (strcmp(st, "waived") == 0) {
      rep->waived++;
    }
  }
  rep->ok = (rep->failed == 0 && rep->unproved == 0 && n_diags == 0) ? 1 : 0;
  b->items = NULL;
  b->count = 0;
  b->cap = 0;
}

static void json_string(FILE *out, const char *s) {
  fputc('"', out);
  if (s != NULL) {
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
      unsigned char c = *p;
      switch (c) {
        case '"':
          fputs("\\\"", out);
          break;
        case '\\':
          fputs("\\\\", out);
          break;
        case '\n':
          fputs("\\n", out);
          break;
        case '\r':
          fputs("\\r", out);
          break;
        case '\t':
          fputs("\\t", out);
          break;
        default:
          if (c < 0x20u) {
            fprintf(out, "\\u%04x", (unsigned)c);
          } else {
            fputc((int)c, out);
          }
          break;
      }
    }
  }
  fputc('"', out);
}

static void render_json(FILE *out, const LangVerifyReport *rep) {
  fputs("{\"schema_version\":1,\"ok\":", out);
  fputs(rep->ok ? "true" : "false", out);
  fputs(",\"diagnostics\":[", out);
  for (size_t i = 0; i < rep->diagnostic_count; i++) {
    const LangVerifyDiagnostic *d = &rep->diagnostics[i];
    if (i > 0) {
      fputc(',', out);
    }
    fputs("{\"code\":", out);
    json_string(out, d->code);
    fputs(",\"severity\":\"error\",\"file\":", out);
    json_string(out, d->file);
    fprintf(out, ",\"line\":%" PRIu32 ",\"column\":%" PRIu32
                 ",\"end_line\":%" PRIu32 ",\"end_column\":%" PRIu32,
            d->line, d->column, d->end_line, d->end_column);
    fputs(",\"message\":", out);
    json_string(out, d->message);
    fputc('}', out);
  }
  fputs("],\"obligations\":[", out);
  for (size_t i = 0; i < rep->count; i++) {
    const LangVerifyObligation *o = &rep->obligations[i];
    if (i > 0) {
      fputc(',', out);
    }
    fputs("{\"id\":", out);
    json_string(out, o->id);
    fputs(",\"kind\":", out);
    json_string(out, o->kind);
    fputs(",\"status\":", out);
    json_string(out, o->status);
    fputs(",\"subject\":", out);
    json_string(out, o->subject);
    fputs(",\"file\":", out);
    json_string(out, o->file);
    fprintf(out, ",\"line\":%" PRIu32 ",\"column\":%" PRIu32, o->line,
            o->column);
    fputs(",\"message\":", out);
    json_string(out, o->message);
    fputs(",\"formula\":", out);
    json_string(out, o->formula);
    fputs(",\"solver\":", out);
    json_string(out, o->solver);
    fputs(",\"receipt\":", out);
    json_string(out, o->receipt);
    fputs(",\"waiver_reason\":", out);
    json_string(out, o->waiver_reason);
    fputc('}', out);
  }
  fputs("],\"summary\":{\"proved\":", out);
  fprintf(out, "%zu,\"runtime_checked\":%zu,\"unproved\":%zu,\"failed\":%zu,"
               "\"waived\":%zu}",
          rep->proved, rep->runtime_checked, rep->unproved, rep->failed,
          rep->waived);
  fprintf(out,
          ",\"receipt\":{\"solver\":\"verify-v1\",\"limits\":{"
          "\"variables\":%d,\"constraints\":%d,\"branches\":%d,"
          "\"literals\":%d},\"obligations\":%zu,\"diagnostics\":%zu,"
          "\"waivers_applied\":%zu}}\n",
          SOLVER_MAX_VARS, SOLVER_MAX_CONS, SOLVER_MAX_BRANCHES,
          SOLVER_MAX_LITS, rep->count, rep->diagnostic_count, rep->waived);
}

static void render_human(FILE *out, const LangVerifyReport *rep, int list) {
  for (size_t i = 0; i < rep->diagnostic_count; i++) {
    const LangVerifyDiagnostic *d = &rep->diagnostics[i];
    fprintf(out, "%s:%" PRIu32 ":%" PRIu32 ": error: %s [%s]\n", d->file,
            d->line, d->column, d->message, d->code);
  }
  for (size_t i = 0; i < rep->count; i++) {
    const LangVerifyObligation *o = &rep->obligations[i];
    if (!list && (strcmp(o->status, "proved") == 0 ||
                  strcmp(o->status, "runtime-checked") == 0)) {
      continue;
    }
    fprintf(out,
            "%-15s %-34s %s:%" PRIu32 ":%" PRIu32 " %s - %s [%s]\n",
            o->status, o->id, o->file, o->line, o->column, o->kind,
            o->message, o->solver);
  }
  fprintf(out,
          "verify: %s (obligations=%zu proved=%zu runtime-checked=%zu "
          "unproved=%zu failed=%zu waived=%zu diagnostics=%zu)\n",
          rep->ok ? "ok" : "failed", rep->count, rep->proved,
          rep->runtime_checked, rep->unproved, rep->failed, rep->waived,
          rep->diagnostic_count);
}

/* ------------------------------------------------------------------ */
/* Top-level pipeline                                                  */
/* ------------------------------------------------------------------ */

static char *read_source_file(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    fprintf(stderr, "lang verify: cannot read '%s': %s\n", path,
            strerror(errno));
    return NULL;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  long sz = ftell(f);
  if (sz < 0 ||
      (unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return NULL;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return NULL;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  fclose(f);
  if (got != len) {
    free(buf);
    return NULL;
  }
  buf[len] = '\0';
  *out_len = len;
  return buf;
}

/* Core. Returns 0 ok, 1 source diagnostic (diag filled), 2 io/usage. */
static int verify_run(const char *path, const char *src, size_t len,
                      const char *waivers_path, LangVerifyReport *out,
                      LangDiag *diag) {
  memset(out, 0, sizeof(*out));
  lang_diag_init(diag);

  /* 1. Validate with the frontend (separate parse so the verifier can keep
   *    the original, unresolved type names for refinement facts). */
  LangModule *check_mod = NULL;
  if (lang_parse_source(path, src, len, &check_mod, diag) != 0) {
    return 1;
  }
  int sema_rc = lang_check_module(check_mod, diag);
  lang_module_free(check_mod);
  if (sema_rc != 0) {
    return 1;
  }

  /* 2. Load waivers early so malformed files fail with exit code 2. */
  LangWaiverRegistry waivers;
  lang_waiver_registry_init(&waivers);
  if (waivers_path != NULL &&
      !load_waivers(waivers_path, &waivers, diag)) {
    lang_waiver_registry_free(&waivers);
    return 2;
  }

  /* 3. Parse an untouched module for verifier analysis. */
  LangModule *mod = NULL;
  if (lang_parse_source(path, src, len, &mod, diag) != 0) {
    lang_waiver_registry_free(&waivers);
    return 1;
  }

  VArena arena;
  varena_init(&arena);
  OblBuilder ob;
  memset(&ob, 0, sizeof(ob));

  VerifyCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.path = path;
  ctx.mod = mod;
  ctx.arena = &arena;
  ctx.ob = &ob;

  collect_refinements(&ctx, src, len);
  build_fn_summaries(&ctx);
  verify_refinements(&ctx);

  Env consts;
  collect_consts(&ctx, &consts);
  for (size_t i = 0; i < mod->n_items; i++) {
    verify_item_recursive(&ctx, mod->items[i], &consts);
  }

  /* Bind every registry entry to an actual obligation; stale/unknown IDs
   * fail closed instead of silently lingering in the registry. */
  for (size_t w = 0; w < waivers.count; w++) {
    int bound = 0;
    for (size_t i = 0; i < ob.count; i++) {
      if (strcmp(waivers.items[w].id, ob.items[i].id) == 0) {
        bound = 1;
        break;
      }
    }
    if (!bound) {
      char msg[512];
      (void)snprintf(msg, sizeof(msg),
                     "waiver ID '%s' does not bind to any obligation "
                     "(unknown or stale waiver)",
                     waivers.items[w].id);
      lang_diag_set(diag, "E0346", waivers_path != NULL ? waivers_path : path,
                    (LangSpan){1, 1, 1, 1, 0, 0}, "%s", msg);
      free(ob.items);
      free(ctx.diags);
      free_fn_summaries(&ctx);
      free(ctx.refs);
      varena_free(&arena);
      lang_module_free(mod);
      lang_waiver_registry_free(&waivers);
      return 1;
    }
  }
  apply_waivers_and_summarize(out, &ob, &waivers, ctx.diags, ctx.n_diags);
  ctx.diags = NULL;
  ctx.n_diags = 0;

  free(ob.items);
  free_fn_summaries(&ctx);
  free(ctx.refs);
  varena_free(&arena);
  lang_module_free(mod);
  lang_waiver_registry_free(&waivers);
  return 0;
}

/* Public printing wrapper. */
static int verify_public(const char *path, const char *src, size_t len,
                         int json, int list, const char *waivers_path) {
  LangVerifyReport rep;
  LangDiag diag;
  int rc = verify_run(path, src, len, waivers_path, &rep, &diag);
  if (rc == 1 || (rc == 2 && diag.has_error)) {
    if (json) {
      lang_diag_render_json(stdout, &diag);
    } else {
      lang_diag_render_human(stderr, &diag, src, len);
    }
    lang_verify_report_free(&rep);
    return rc;
  }
  if (rc != 0) {
    lang_verify_report_free(&rep);
    return rc;
  }
  if (json) {
    render_json(stdout, &rep);
  } else {
    render_human(stderr, &rep, list);
  }
  int status = rep.ok ? 0 : 1;
  lang_verify_report_free(&rep);
  return status;
}

int lang_verify_file(const char *path, int json, int list) {
  return lang_verify_file_ex(path, json, list, NULL);
}

int lang_verify_file_ex(const char *path, int json, int list,
                        const char *waivers_path) {
  if (path == NULL) {
    fprintf(stderr, "lang verify: missing input file\n");
    return 2;
  }
  const char *env_waivers = getenv("LANG_VERIFY_WAIVERS");
  if (waivers_path == NULL && env_waivers != NULL && env_waivers[0] != '\0') {
    waivers_path = env_waivers;
  }
  size_t len = 0;
  char *src = read_source_file(path, &len);
  if (src == NULL) {
    return 2;
  }
  int rc = verify_public(path, src, len, json, list, waivers_path);
  free(src);
  return rc;
}

int lang_verify_source(const char *path, const char *src, size_t len, int json,
                       int list, const char *waivers_path) {
  if (path == NULL || src == NULL) {
    return 2;
  }
  if (waivers_path == NULL) {
    const char *env_waivers = getenv("LANG_VERIFY_WAIVERS");
    if (env_waivers != NULL && env_waivers[0] != '\0') {
      waivers_path = env_waivers;
    }
  }
  return verify_public(path, src, len, json, list, waivers_path);
}

int lang_verify_collect_source(const char *path, const char *src, size_t len,
                               const char *waivers_path,
                               LangVerifyReport *out_report) {
  if (path == NULL || src == NULL || out_report == NULL) {
    return 2;
  }
  LangDiag diag;
  int rc = verify_run(path, src, len, waivers_path, out_report, &diag);
  if (rc != 0) {
    return rc;
  }
  return out_report->ok ? 0 : 1;
}

int lang_verify_collect(const char *path, const char *waivers_path,
                        LangVerifyReport *out_report) {
  if (path == NULL || out_report == NULL) {
    return 2;
  }
  size_t len = 0;
  char *src = read_source_file(path, &len);
  if (src == NULL) {
    return 2;
  }
  LangDiag diag;
  int rc = verify_run(path, src, len, waivers_path, out_report, &diag);
  free(src);
  if (rc != 0) {
    return rc;
  }
  return out_report->ok ? 0 : 1;
}

void lang_verify_report_free(LangVerifyReport *report) {
  if (report == NULL) {
    return;
  }
  free(report->obligations);
  free(report->diagnostics);
  memset(report, 0, sizeof(*report));
}
