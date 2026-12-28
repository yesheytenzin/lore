/* Contract / refinement verifier for the Lang scaffold.
 *
 * No external solver: obligations are discharged by a small residual
 * symbolic/interval analysis over integers, floats and booleans.
 *
 * See verify.h for the obligation model and exit codes. */
#include "verify.h"

#include "frontend/frontend.h"

#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__extension__ typedef __int128 lang_i128;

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
      }
      return v;
    }
    case LANG_EXPR_FLOAT: {
      /* The scaffold AST discards the float literal value; keep the
       * expression well-formed but abstract it as unknown. */
      VExpr *v = vnew(a, VE_FLOAT);
      if (v != NULL) {
        v->fval = 0.0;
        v->bval = 0; /* bval=0 marks opaque float literal from AST */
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

typedef struct EnvVar {
  const char *name;
  Val val;
} EnvVar;

typedef struct Env {
  EnvVar vars[MAX_VARS];
  size_t count;
  int impossible;
} Env;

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

static void env_remove(Env *e, const char *name) {
  for (size_t i = 0; i < e->count; i++) {
    if (strcmp(e->vars[i].name, name) == 0) {
      e->vars[i] = e->vars[e->count - 1u];
      e->count--;
      return;
    }
  }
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

static int linearize(const VExpr *e, const Env *env, LinForm *out, int depth) {
  if (e == NULL || depth > 64) {
    return 0;
  }
  switch (e->kind) {
    case VE_INT:
      lin_zero(out);
      out->c = e->ival;
      return 1;
    case VE_IDENT: {
      lin_zero(out);
      if (e->name == NULL) {
        return 0;
      }
      const EnvVar *v = env_find_const(env, e->name);
      if (v == NULL || v->val.kind != VK_INT) {
        return 0;
      }
      if (!lin_add_term(out, e->name, 1)) {
        return 0;
      }
      return 1;
    }
    case VE_UNARY: {
      if (e->uop != LANG_UN_NEG) {
        return 0;
      }
      if (!linearize(e->lhs, env, out, depth + 1)) {
        return 0;
      }
      return lin_scale(out, -1);
    }
    case VE_BINARY: {
      if (e->bop == LANG_BIN_ADD || e->bop == LANG_BIN_SUB) {
        LinForm a;
        LinForm b;
        if (!linearize(e->lhs, env, &a, depth + 1) ||
            !linearize(e->rhs, env, &b, depth + 1)) {
          return 0;
        }
        return lin_combine(&a, &b, e->bop == LANG_BIN_SUB, out);
      }
      if (e->bop == LANG_BIN_MUL) {
        LinForm a;
        LinForm b;
        if (!linearize(e->lhs, env, &a, depth + 1) ||
            !linearize(e->rhs, env, &b, depth + 1)) {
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
  if (!linearize(lhs, env, &a, 0) || !linearize(rhs, env, &b, 0)) {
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
  if (e->kind == VE_BINARY && e->bop == LANG_BIN_AND) {
    if (truth) {
      refine_condition(env, e->lhs, 1);
      refine_condition(env, e->rhs, 1);
    }
    return;
  }
  if (e->kind == VE_BINARY && e->bop == LANG_BIN_OR) {
    if (!truth) {
      refine_condition(env, e->lhs, 0);
      refine_condition(env, e->rhs, 0);
    }
    return;
  }
  if (e->kind == VE_UNARY && e->uop == LANG_UN_NOT) {
    refine_condition(env, e->lhs, !truth);
    return;
  }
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
  return o;
}

typedef struct Waiver {
  char *id;
  char *reason;
} Waiver;

typedef struct WaiverMap {
  Waiver *items;
  size_t count;
  size_t cap;
} WaiverMap;

static void waiver_free(WaiverMap *w) {
  for (size_t i = 0; i < w->count; i++) {
    free(w->items[i].id);
    free(w->items[i].reason);
  }
  free(w->items);
  w->items = NULL;
  w->count = 0;
  w->cap = 0;
}

static int waiver_add(WaiverMap *w, const char *id, const char *reason) {
  if (w->count == w->cap) {
    size_t nc = w->cap == 0 ? 8u : w->cap * 2u;
    Waiver *ni = (Waiver *)realloc(w->items, nc * sizeof(*ni));
    if (ni == NULL) {
      return 0;
    }
    w->items = ni;
    w->cap = nc;
  }
  char *idc = (char *)malloc(strlen(id) + 1u);
  char *rc = (char *)malloc(strlen(reason) + 1u);
  if (idc == NULL || rc == NULL) {
    free(idc);
    free(rc);
    return 0;
  }
  memcpy(idc, id, strlen(id) + 1u);
  memcpy(rc, reason, strlen(reason) + 1u);
  w->items[w->count].id = idc;
  w->items[w->count].reason = rc;
  w->count++;
  return 1;
}

/* Minimal JSON object-of-strings parser for waiver files. */
static void jskip(const char **p) {
  while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') {
    (*p)++;
  }
}

static char *jparse_string(const char **p) {
  jskip(p);
  if (**p != '"') {
    return NULL;
  }
  (*p)++;
  size_t cap = 32u;
  size_t n = 0;
  char *out = (char *)malloc(cap);
  if (out == NULL) {
    return NULL;
  }
  while (**p != '\0' && **p != '"') {
    char c = **p;
    if (c == '\\') {
      (*p)++;
      char e = **p;
      if (e == '\0') {
        free(out);
        return NULL;
      }
      switch (e) {
        case 'n':
          c = '\n';
          break;
        case 't':
          c = '\t';
          break;
        case 'r':
          c = '\r';
          break;
        case 'b':
          c = '\b';
          break;
        case 'f':
          c = '\f';
          break;
        default:
          c = e;
          break;
      }
    }
    (*p)++;
    if (n + 1u >= cap) {
      cap *= 2u;
      char *grown = (char *)realloc(out, cap);
      if (grown == NULL) {
        free(out);
        return NULL;
      }
      out = grown;
    }
    out[n++] = c;
  }
  if (**p != '"') {
    free(out);
    return NULL;
  }
  (*p)++;
  out[n] = '\0';
  return out;
}

static int parse_waivers_buffer(const char *text, WaiverMap *out) {
  const char *p = text;
  jskip(&p);
  if (*p != '{') {
    return 0;
  }
  p++;
  jskip(&p);
  if (*p == '}') {
    return 1;
  }
  for (;;) {
    char *id = jparse_string(&p);
    if (id == NULL) {
      return 0;
    }
    jskip(&p);
    if (*p != ':') {
      free(id);
      return 0;
    }
    p++;
    char *reason = jparse_string(&p);
    if (reason == NULL) {
      free(id);
      return 0;
    }
    int ok = waiver_add(out, id, reason);
    free(id);
    free(reason);
    if (!ok) {
      return 0;
    }
    jskip(&p);
    if (*p == ',') {
      p++;
      jskip(&p);
      continue;
    }
    if (*p == '}') {
      p++;
      jskip(&p);
      return *p == '\0';
    }
    return 0;
  }
}

static int load_waivers(const char *path, WaiverMap *out) {
  if (path == NULL) {
    return 1;
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    fprintf(stderr, "lang verify: cannot read waivers '%s': %s\n", path,
            strerror(errno));
    return 0;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return 0;
  }
  long sz = ftell(f);
  if (sz < 0 || (unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return 0;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return 0;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return 0;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  fclose(f);
  if (got != len) {
    free(buf);
    return 0;
  }
  buf[len] = '\0';
  int ok = parse_waivers_buffer(buf, out);
  free(buf);
  if (!ok) {
    waiver_free(out);
    fprintf(stderr, "lang verify: malformed waiver file '%s'\n", path);
  }
  return ok;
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
} EnsAcc;

typedef struct VerifyCtx {
  const char *path;
  LangModule *mod;
  VArena *arena;
  RefineInfo *refs;
  size_t n_refs;
  OblBuilder *ob;
} VerifyCtx;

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
  env_set(env, "self", saved);
  refine_condition(env, r->pred, 1);
  EnvVar *selfv = env_find(env, "self");
  if (selfv != NULL) {
    target = env_find(env, varname);
    if (target != NULL && strcmp(varname, "self") != 0) {
      target->val = selfv->val;
    }
  }
  if (strcmp(varname, "self") != 0) {
    env_remove(env, "self");
  }
  if (env->impossible && !was_impossible) {
    /* An unsatisfiable refinement gives no usable fact; keep entry bound. */
    target = env_find(env, varname);
    if (target != NULL) {
      target->val = saved;
    }
    env->impossible = was_impossible;
  }
}

/* ---- body analysis ------------------------------------------------- */

typedef struct BodyCtx {
  VerifyCtx *vctx;
  VExpr **ensures;
  EnsAcc *acc;
  size_t n_ensures;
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
  env_set(&tmp, "result", result);
  for (size_t i = 0; i < ctx->n_ensures; i++) {
    VExpr *expr =
        subst_result(ctx->vctx->arena, ctx->ensures[i], ret_expr, 0);
    Val v = eval_vexpr(expr, &tmp);
    unsigned m = val_bool_mask(v);
    ctx->acc[i].any = 1;
    if (m == BM_FALSE) {
      ctx->acc[i].definite_false = 1;
    }
    if (m != BM_TRUE) {
      ctx->acc[i].all_true = 0;
    }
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
    EnvVar *v = env_find(env, e->as.assign.target->as.ident.name);
    if (v != NULL) {
      v->val = val_unknown();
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
      if (st->as.local.init != NULL &&
          st->as.local.init->kind == LANG_EXPR_BINARY &&
          st->as.local.init->as.binary.op == LANG_BIN_ADD) {
        /* nothing */
      }
      if (env_find(env, st->as.local.name) != NULL) {
        EnvVar *v = env_find(env, st->as.local.name);
        if (v != NULL) {
          v->val = val_unknown();
        }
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
      Val v = val_unknown();
      if (st->as.local.init != NULL) {
        v = eval_vexpr(conv_ast(ctx->vctx->arena, st->as.local.init), env);
      }
      env_set(env, st->as.local.name, v);
      return 1;
    }
    case LANG_STMT_EXPR: {
      const LangExpr *e = st->as.expr_stmt.expr;
      if (e != NULL && e->kind == LANG_EXPR_ASSIGN &&
          e->as.assign.target != NULL &&
          e->as.assign.target->kind == LANG_EXPR_IDENT) {
        Val v = eval_vexpr(conv_ast(ctx->vctx->arena, e->as.assign.value), env);
        env_set(env, e->as.assign.target->as.ident.name, v);
      }
      return 1;
    }
    case LANG_STMT_RETURN: {
      Val v = val_unknown();
      VExpr *re = NULL;
      if (st->as.return_stmt.value != NULL) {
        re = conv_ast(ctx->vctx->arena, st->as.return_stmt.value);
        v = eval_vexpr(re, env);
      }
      check_ensures_at_return(ctx, env, re, v);
      return 0;
    }
    case LANG_STMT_IF:
      return analyze_if(ctx, env, st);
    case LANG_STMT_WHILE: {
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
      Env benv = *env;
      env_set(&benv, st->as.for_stmt.var, val_unknown());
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
    case LANG_STMT_DEFER:
      return 1;
    case LANG_STMT_MATCH: {
      int any_fall = 0;
      Env merged;
      env_init(&merged);
      int have = 0;
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        Env aenv = *env;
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

static void add_status_obligation(VerifyCtx *ctx, const char *id,
                                  const char *kind, const char *subject,
                                  const char *file, uint32_t line,
                                  uint32_t col, const char *status,
                                  const char *message) {
  (void)ob_add(ctx->ob, id, kind, subject, file, line, col, status, message);
}

static void verify_requires(VerifyCtx *ctx, const char *fn_name,
                            const LangContractClause *cl, const char *id,
                            Env *env) {
  uint32_t line = cl->span.line;
  uint32_t col = cl->span.column;
  VExpr *expr = conv_ast(ctx->arena, cl->expr);
  Val v = eval_vexpr(expr, env);
  unsigned m = val_bool_mask(v);
  if (m == BM_TRUE) {
    add_status_obligation(ctx, id, "requires", fn_name, ctx->path, line, col,
                          "proved",
                          "precondition holds for all inputs in parameter "
                          "domain");
  } else if (m == BM_FALSE) {
    add_status_obligation(ctx, id, "requires", fn_name, ctx->path, line, col,
                          "failed", "precondition is unsatisfiable");
  } else {
    add_status_obligation(ctx, id, "requires", fn_name, ctx->path, line, col,
                          "runtime-checked",
                          "precondition checked at function entry");
  }
  if (expr != NULL) {
    refine_condition(env, expr, 1);
  }
}

static void verify_contract_clause(VerifyCtx *ctx, const char *fn_name,
                                   const LangContractClause *cl,
                                   const char *kind, const char *id,
                                   const Env *env) {
  VExpr *expr = conv_ast(ctx->arena, cl->expr);
  Val v = eval_vexpr(expr, env);
  unsigned m = val_bool_mask(v);
  const char *status;
  const char *msg;
  if (m == BM_TRUE) {
    status = "proved";
    msg = "clause holds under assumptions";
  } else if (m == BM_FALSE) {
    status = "failed";
    msg = "clause is false under assumptions";
  } else {
    status = "runtime-checked";
    msg = "clause checked at runtime";
  }
  add_status_obligation(ctx, id, kind, fn_name, ctx->path, cl->span.line,
                        cl->span.column, status, msg);
}

static void verify_function(VerifyCtx *ctx, LangItem *it,
                            const Env *global_consts) {
  const char *fn_name = it->name != NULL ? it->name : "<anonymous>";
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
      if (strcmp(kw, "invariant") == 0 || strcmp(kw, "decreases") == 0) {
        verify_contract_clause(ctx, fn_name, &contracts[i], kw, ids[i], &env);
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
  if (n_ensures > 0) {
    ensure_exprs = (VExpr **)calloc(n_ensures, sizeof(*ensure_exprs));
    acc = (EnsAcc *)calloc(n_ensures, sizeof(*acc));
    ensure_idx = (size_t *)calloc(n_ensures, sizeof(*ensure_idx));
    if (ensure_exprs == NULL || acc == NULL || ensure_idx == NULL) {
      free(ensure_exprs);
      free(acc);
      free(ensure_idx);
      free(ids);
      free(ord);
      return;
    }
    size_t k = 0;
    for (size_t i = 0; i < n_contracts; i++) {
      if (contracts[i].keyword != NULL &&
          strcmp(contracts[i].keyword, "ensures") == 0) {
        ensure_exprs[k] = conv_ast(ctx->arena, contracts[i].expr);
        acc[k].any = 0;
        acc[k].definite_false = 0;
        acc[k].all_true = 1;
        ensure_idx[k] = i;
        k++;
      }
    }
  }

  BodyCtx bctx;
  bctx.vctx = ctx;
  bctx.ensures = ensure_exprs;
  bctx.acc = acc;
  bctx.n_ensures = n_ensures;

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
    if (ids[i] == NULL) {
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
    add_status_obligation(ctx, ids[i], "ensures", fn_name, ctx->path,
                          contracts[i].span.line, contracts[i].span.column,
                          status, msg);
  }

  free(ensure_exprs);
  free(acc);
  free(ensure_idx);
  if (ids != NULL) {
    for (size_t i = 0; i < n_contracts; i++) {
      free(ids[i]);
    }
  }
  free(ids);
  free(ord);
}

static void verify_item_recursive(VerifyCtx *ctx, LangItem *it,
                                  const Env *global_consts) {
  if (it == NULL) {
    return;
  }
  if (it->kind == LANG_ITEM_FN) {
    verify_function(ctx, it, global_consts);
  } else if (it->kind == LANG_ITEM_IMPL || it->kind == LANG_ITEM_TRAIT) {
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

static void verify_refinements(VerifyCtx *ctx) {
  for (size_t i = 0; i < ctx->n_refs; i++) {
    RefineInfo *r = &ctx->refs[i];
    if (!r->has_pred) {
      continue;
    }
    char id[256];
    (void)snprintf(id, sizeof(id), "type.%s.where.0", r->name);
    if (!r->parse_ok || r->pred == NULL) {
      add_status_obligation(ctx, id, "refinement", r->name, ctx->path,
                            r->line, r->column, "unproved",
                            "unsupported refinement predicate");
      continue;
    }
    Env env;
    env_init(&env);
    Val domain = type_domain(ctx, r->base_type, 0);
    env_set(&env, "self", domain);
    Val v = eval_vexpr(r->pred, &env);
    unsigned m = val_bool_mask(v);
    if (m == BM_TRUE) {
      add_status_obligation(ctx, id, "refinement", r->name, ctx->path,
                            r->line, r->column, "proved",
                            "refinement predicate holds for all values of "
                            "the base type");
    } else if (m == BM_FALSE) {
      add_status_obligation(ctx, id, "refinement", r->name, ctx->path,
                            r->line, r->column, "failed",
                            "refinement predicate is unsatisfiable for the "
                            "base type");
    } else {
      add_status_obligation(ctx, id, "refinement", r->name, ctx->path,
                            r->line, r->column, "runtime-checked",
                            "refinement predicate checked at "
                            "construction/boundary");
    }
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

static void apply_waivers_and_summarize(LangVerifyReport *rep, OblBuilder *b,
                                        WaiverMap *waivers) {
  for (size_t i = 0; i < b->count; i++) {
    LangVerifyObligation *o = &b->items[i];
    for (size_t w = 0; w < waivers->count; w++) {
      if (strcmp(waivers->items[w].id, o->id) == 0) {
        char msg[sizeof(o->message)];
        (void)snprintf(msg, sizeof(msg), "waived: %s",
                       waivers->items[w].reason);
        (void)snprintf(o->status, sizeof(o->status), "%s", "waived");
        (void)snprintf(o->message, sizeof(o->message), "%s", msg);
        break;
      }
    }
  }
  rep->obligations = b->items;
  rep->count = b->count;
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
  rep->ok = (rep->failed == 0 && rep->unproved == 0) ? 1 : 0;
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
  fputs(",\"obligations\":[", out);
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
    fputs(",\"file\":", out);
    json_string(out, o->file);
    fprintf(out, ",\"line\":%" PRIu32 ",\"column\":%" PRIu32, o->line,
            o->column);
    fputs(",\"message\":", out);
    json_string(out, o->message);
    fputc('}', out);
  }
  fputs("],\"summary\":{\"proved\":", out);
  fprintf(out, "%zu,\"runtime_checked\":%zu,\"unproved\":%zu,\"failed\":%zu,"
               "\"waived\":%zu}",
          rep->proved, rep->runtime_checked, rep->unproved, rep->failed,
          rep->waived);
  fputs("}\n", out);
}

static void render_human(FILE *out, const LangVerifyReport *rep, int list) {
  for (size_t i = 0; i < rep->count; i++) {
    const LangVerifyObligation *o = &rep->obligations[i];
    if (!list && (strcmp(o->status, "proved") == 0 ||
                  strcmp(o->status, "runtime-checked") == 0)) {
      continue;
    }
    fprintf(out, "%-15s %-34s %s:%" PRIu32 ":%" PRIu32 " %s - %s\n",
            o->status, o->id, o->file, o->line, o->column, o->kind,
            o->message);
  }
  fprintf(out,
          "verify: %s (obligations=%zu proved=%zu runtime-checked=%zu "
          "unproved=%zu failed=%zu waived=%zu)\n",
          rep->ok ? "ok" : "failed", rep->count, rep->proved,
          rep->runtime_checked, rep->unproved, rep->failed, rep->waived);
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
  WaiverMap waivers;
  memset(&waivers, 0, sizeof(waivers));
  if (!load_waivers(waivers_path, &waivers)) {
    waiver_free(&waivers);
    return 2;
  }

  /* 3. Parse an untouched module for verifier analysis. */
  LangModule *mod = NULL;
  if (lang_parse_source(path, src, len, &mod, diag) != 0) {
    waiver_free(&waivers);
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
  verify_refinements(&ctx);

  Env consts;
  collect_consts(&ctx, &consts);
  for (size_t i = 0; i < mod->n_items; i++) {
    verify_item_recursive(&ctx, mod->items[i], &consts);
  }

  apply_waivers_and_summarize(out, &ob, &waivers);

  free(ob.items);
  free(ctx.refs);
  varena_free(&arena);
  lang_module_free(mod);
  waiver_free(&waivers);
  return 0;
}

/* Public printing wrapper. */
static int verify_public(const char *path, const char *src, size_t len,
                         int json, int list, const char *waivers_path) {
  LangVerifyReport rep;
  LangDiag diag;
  int rc = verify_run(path, src, len, waivers_path, &rep, &diag);
  if (rc == 1) {
    if (json) {
      lang_diag_render_json(stdout, &diag);
    } else {
      lang_diag_render_human(stderr, &diag, src, len);
    }
    lang_verify_report_free(&rep);
    return 1;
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
  memset(report, 0, sizeof(*report));
}
