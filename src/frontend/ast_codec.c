#include "ast_codec.h"

#include "hash.h"
#include "parser.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define AST_CODEC_MAGIC "LASTMOD1"
#define AST_CODEC_MAX_DEPTH 512u
#define AST_CODEC_MAX_COUNT 0x00ffffffu

typedef struct AstWriter {
  unsigned char *data;
  size_t len;
  size_t cap;
  int oom;
} AstWriter;

typedef struct AstReader {
  const unsigned char *data;
  size_t len;
  size_t pos;
  LangArena *arena;
  int err;
  unsigned depth;
} AstReader;

/* ---- writer primitives ------------------------------------------------ */

static int aw_reserve(AstWriter *w, size_t extra) {
  if (w->oom) {
    return 0;
  }
  if (extra > SIZE_MAX - w->len) {
    w->oom = 1;
    return 0;
  }
  size_t need = w->len + extra;
  if (need <= w->cap) {
    return 1;
  }
  size_t ncap = w->cap == 0 ? 1024u : w->cap;
  while (ncap < need) {
    if (ncap > SIZE_MAX / 2u) {
      ncap = need;
      break;
    }
    ncap *= 2u;
  }
  unsigned char *nd = (unsigned char *)realloc(w->data, ncap);
  if (nd == NULL) {
    w->oom = 1;
    return 0;
  }
  w->data = nd;
  w->cap = ncap;
  return 1;
}

static void aw_bytes(AstWriter *w, const void *data, size_t len) {
  if (len == 0 || !aw_reserve(w, len)) {
    return;
  }
  memcpy(w->data + w->len, data, len);
  w->len += len;
}

static void aw_u32(AstWriter *w, uint32_t v) {
  unsigned char b[4];
  b[0] = (unsigned char)(v & 0xffu);
  b[1] = (unsigned char)((v >> 8) & 0xffu);
  b[2] = (unsigned char)((v >> 16) & 0xffu);
  b[3] = (unsigned char)((v >> 24) & 0xffu);
  aw_bytes(w, b, sizeof(b));
}

static void aw_u64(AstWriter *w, uint64_t v) {
  unsigned char b[8];
  for (unsigned i = 0; i < 8u; i++) {
    b[i] = (unsigned char)((v >> (8u * i)) & 0xffu);
  }
  aw_bytes(w, b, sizeof(b));
}

static void aw_str(AstWriter *w, const char *s) {
  size_t n = s != NULL ? strlen(s) : 0;
  if (n > AST_CODEC_MAX_COUNT) {
    w->oom = 1;
    return;
  }
  aw_u32(w, (uint32_t)n);
  if (n > 0) {
    aw_bytes(w, s, n);
  }
}

static void aw_opt_str(AstWriter *w, const char *s) {
  if (s == NULL) {
    aw_u32(w, 0);
  } else {
    aw_u32(w, 1);
    aw_str(w, s);
  }
}

static void aw_bytes_data(AstWriter *w, const char *s, size_t n) {
  if (n > AST_CODEC_MAX_COUNT) {
    w->oom = 1;
    return;
  }
  aw_u32(w, (uint32_t)n);
  if (n > 0) {
    aw_bytes(w, s, n);
  }
}

static void aw_opt_bytes(AstWriter *w, const char *s, size_t n) {
  if (s == NULL) {
    aw_u32(w, 0);
  } else {
    aw_u32(w, 1);
    aw_bytes_data(w, s, n);
  }
}

static void aw_span(AstWriter *w, LangSpan s) {
  aw_u32(w, s.line);
  aw_u32(w, s.column);
  aw_u32(w, s.end_line);
  aw_u32(w, s.end_column);
  aw_u32(w, s.offset);
  aw_u32(w, s.length);
}

static void aw_count(AstWriter *w, size_t n) {
  if (n > AST_CODEC_MAX_COUNT) {
    w->oom = 1;
    return;
  }
  aw_u32(w, (uint32_t)n);
}

static void aw_name_path(AstWriter *w, const LangNamePath *p) {
  aw_span(w, p->span);
  aw_count(w, p->count);
  for (size_t i = 0; i < p->count; i++) {
    aw_opt_str(w, p->parts != NULL ? p->parts[i] : NULL);
  }
}

/* ---- reader primitives ------------------------------------------------ */

static void ar_fail(AstReader *r) { r->err = 1; }

static int ar_need(AstReader *r, size_t n) {
  if (r->err || n > r->len - r->pos) {
    r->err = 1;
    return 0;
  }
  return 1;
}

static uint32_t ar_u32(AstReader *r) {
  if (!ar_need(r, 4)) {
    return 0;
  }
  const unsigned char *p = r->data + r->pos;
  r->pos += 4;
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t ar_u64(AstReader *r) {
  if (!ar_need(r, 8)) {
    return 0;
  }
  const unsigned char *p = r->data + r->pos;
  r->pos += 8;
  uint64_t v = 0;
  for (unsigned i = 0; i < 8u; i++) {
    v |= ((uint64_t)p[i]) << (8u * i);
  }
  return v;
}

static int ar_flag(AstReader *r, int *out) {
  uint32_t v = ar_u32(r);
  if (v > 1u) {
    ar_fail(r);
    return 0;
  }
  *out = (int)v;
  return !r->err;
}

static uint32_t ar_count(AstReader *r) {
  uint32_t n = ar_u32(r);
  if (n > AST_CODEC_MAX_COUNT) {
    ar_fail(r);
    return 0;
  }
  return n;
}

static void *ar_alloc(AstReader *r, size_t size) {
  if (r->err) {
    return NULL;
  }
  void *p = lang_arena_alloc(r->arena, size);
  if (p == NULL) {
    ar_fail(r);
  }
  return p;
}

static const char *ar_str(AstReader *r) {
  uint32_t n = ar_u32(r);
  if (r->err || n > AST_CODEC_MAX_COUNT || !ar_need(r, n)) {
    ar_fail(r);
    return NULL;
  }
  const unsigned char *p = r->data + r->pos;
  if (memchr(p, 0, n) != NULL) {
    ar_fail(r);
    return NULL;
  }
  char *out = (char *)lang_arena_alloc(r->arena, (size_t)n + 1u);
  if (out == NULL) {
    ar_fail(r);
    return NULL;
  }
  if (n > 0) {
    memcpy(out, p, n);
  }
  out[n] = '\0';
  r->pos += n;
  return out;
}

static const char *ar_opt_str(AstReader *r) {
  uint32_t present = ar_u32(r);
  if (present > 1u) {
    ar_fail(r);
    return NULL;
  }
  return present == 0 ? NULL : ar_str(r);
}

static const char *ar_bytes_data(AstReader *r, size_t *out_len) {
  uint32_t n = ar_u32(r);
  if (r->err || n > AST_CODEC_MAX_COUNT || !ar_need(r, n)) {
    ar_fail(r);
    *out_len = 0;
    return NULL;
  }
  const unsigned char *p = r->data + r->pos;
  char *out = (char *)lang_arena_alloc(r->arena, (size_t)n + 1u);
  if (out == NULL) {
    ar_fail(r);
    *out_len = 0;
    return NULL;
  }
  if (n > 0) {
    memcpy(out, p, n);
  }
  out[n] = '\0';
  r->pos += n;
  *out_len = n;
  return out;
}

static const char *ar_opt_bytes(AstReader *r, size_t *out_len) {
  uint32_t present = ar_u32(r);
  if (present > 1u) {
    ar_fail(r);
    *out_len = 0;
    return NULL;
  }
  if (present == 0) {
    *out_len = 0;
    return NULL;
  }
  return ar_bytes_data(r, out_len);
}

static LangSpan ar_span(AstReader *r) {
  LangSpan s;
  s.line = ar_u32(r);
  s.column = ar_u32(r);
  s.end_line = ar_u32(r);
  s.end_column = ar_u32(r);
  s.offset = ar_u32(r);
  s.length = ar_u32(r);
  return s;
}

static void ar_name_path(AstReader *r, LangNamePath *p) {
  memset(p, 0, sizeof(*p));
  p->span = ar_span(r);
  uint32_t n = ar_count(r);
  p->count = n;
  if (r->err) {
    return;
  }
  if (n == 0) {
    return;
  }
  const char **parts =
      (const char **)ar_alloc(r, (size_t)n * sizeof(const char *));
  if (parts == NULL) {
    return;
  }
  for (size_t i = 0; i < (size_t)n; i++) {
    parts[i] = ar_opt_str(r);
  }
  p->parts = parts;
}

/* ---- forward declarations --------------------------------------------- */

static void aw_type(AstWriter *w, const LangType *t, unsigned depth);
static LangType *ar_type(AstReader *r, unsigned depth);
static void aw_expr(AstWriter *w, const LangExpr *e, unsigned depth);
static LangExpr *ar_expr(AstReader *r, unsigned depth);
static void aw_stmt(AstWriter *w, const LangStmt *s, unsigned depth);
static LangStmt *ar_stmt(AstReader *r, unsigned depth);
static void aw_block(AstWriter *w, const LangBlock *b, unsigned depth);
static LangBlock *ar_block(AstReader *r, unsigned depth);
static void aw_item(AstWriter *w, const LangItem *it, unsigned depth);
static LangItem *ar_item(AstReader *r, unsigned depth);

static int aw_depth_ok(AstWriter *w, unsigned depth) {
  if (depth > AST_CODEC_MAX_DEPTH) {
    w->oom = 1;
    return 0;
  }
  return 1;
}

static int ar_enter(AstReader *r) {
  if (r->err) {
    return 0;
  }
  if (r->depth >= AST_CODEC_MAX_DEPTH) {
    ar_fail(r);
    return 0;
  }
  r->depth++;
  return 1;
}

static void ar_leave(AstReader *r) {
  if (r->depth > 0) {
    r->depth--;
  }
}

/* ---- types ------------------------------------------------------------ */

static void aw_assoc_type(AstWriter *w, const LangAssocType *a,
                          unsigned depth) {
  aw_opt_str(w, a->name);
  aw_span(w, a->span);
  aw_type(w, a->type, depth + 1);
}

static LangAssocType *ar_assoc_type(AstReader *r, unsigned depth) {
  LangAssocType *a = (LangAssocType *)ar_alloc(r, sizeof(LangAssocType));
  if (a == NULL) {
    return NULL;
  }
  a->name = ar_opt_str(r);
  a->span = ar_span(r);
  a->type = ar_type(r, depth + 1);
  return a;
}

static void aw_bound(AstWriter *w, const LangBound *b, unsigned depth) {
  aw_name_path(w, &b->path);
  aw_span(w, b->span);
  aw_count(w, b->n_type_args);
  for (size_t i = 0; i < b->n_type_args; i++) {
    aw_type(w, b->type_args[i], depth + 1);
  }
}

static LangBound *ar_bound(AstReader *r, unsigned depth) {
  LangBound *b = (LangBound *)ar_alloc(r, sizeof(LangBound));
  if (b == NULL) {
    return NULL;
  }
  ar_name_path(r, &b->path);
  b->span = ar_span(r);
  uint32_t n = ar_count(r);
  b->n_type_args = n;
  if (r->err || n == 0) {
    return b;
  }
  LangType **args =
      (LangType **)ar_alloc(r, (size_t)n * sizeof(LangType *));
  if (args == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < (size_t)n; i++) {
    args[i] = ar_type(r, depth + 1);
  }
  b->type_args = args;
  return b;
}

static void aw_type(AstWriter *w, const LangType *t, unsigned depth) {
  if (!aw_depth_ok(w, depth)) {
    return;
  }
  if (t == NULL) {
    aw_u32(w, 0);
    return;
  }
  aw_u32(w, 1);
  aw_u32(w, (uint32_t)t->kind);
  aw_span(w, t->span);
  int flags[8] = {t->is_view,       t->view_mut,  t->is_linear,
                  t->is_copy,       t->is_box,    t->is_ptr,
                  t->is_dyn,        t->is_deferred};
  for (size_t i = 0; i < 8u; i++) {
    aw_u32(w, flags[i] != 0 ? 1u : 0u);
  }
  aw_name_path(w, &t->path);
  aw_type(w, t->elem, depth + 1);
  aw_u64(w, (uint64_t)t->array_len);
  aw_count(w, t->n_generic_args);
  for (size_t i = 0; i < t->n_generic_args; i++) {
    aw_type(w, t->generic_args[i], depth + 1);
  }
  aw_count(w, t->n_assoc_bindings);
  for (size_t i = 0; i < t->n_assoc_bindings; i++) {
    aw_assoc_type(w, &t->assoc_bindings[i], depth + 1);
  }
  aw_opt_str(w, t->dyn_proj_assoc);
  aw_count(w, t->n_param_types);
  for (size_t i = 0; i < t->n_param_types; i++) {
    aw_type(w, t->param_types[i], depth + 1);
  }
  aw_type(w, t->return_type, depth + 1);
  aw_opt_str(w, t->mono_template);
  aw_count(w, t->n_mono_args);
  for (size_t i = 0; i < t->n_mono_args; i++) {
    aw_type(w, t->mono_args[i], depth + 1);
  }
}

static LangType *ar_type(AstReader *r, unsigned depth) {
  if (!ar_enter(r) || depth > AST_CODEC_MAX_DEPTH) {
    r->err = 1;
    return NULL;
  }
  uint32_t present = ar_u32(r);
  if (present > 1u) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  if (present == 0) {
    ar_leave(r);
    return NULL;
  }
  LangType *t = (LangType *)ar_alloc(r, sizeof(LangType));
  if (t == NULL) {
    ar_leave(r);
    return NULL;
  }
  uint32_t kind = ar_u32(r);
  if (kind > (uint32_t)LANG_TYPE_ERROR) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  t->kind = (LangTypeKind)kind;
  t->span = ar_span(r);
  int flags[8];
  for (size_t i = 0; i < 8u; i++) {
    if (!ar_flag(r, &flags[i])) {
      ar_leave(r);
      return NULL;
    }
  }
  t->is_view = flags[0];
  t->view_mut = flags[1];
  t->is_linear = flags[2];
  t->is_copy = flags[3];
  t->is_box = flags[4];
  t->is_ptr = flags[5];
  t->is_dyn = flags[6];
  t->is_deferred = flags[7];
  ar_name_path(r, &t->path);
  t->elem = ar_type(r, depth + 1);
  t->array_len = (int64_t)ar_u64(r);
  uint32_t ng = ar_count(r);
  t->n_generic_args = ng;
  if (!r->err && ng > 0) {
    LangType **args =
        (LangType **)ar_alloc(r, (size_t)ng * sizeof(LangType *));
    if (args == NULL) {
      ar_leave(r);
      return NULL;
    }
    for (size_t i = 0; i < (size_t)ng; i++) {
      args[i] = ar_type(r, depth + 1);
    }
    t->generic_args = args;
  }
  uint32_t na = ar_count(r);
  t->n_assoc_bindings = na;
  if (!r->err && na > 0) {
    LangAssocType *binds =
        (LangAssocType *)ar_alloc(r, (size_t)na * sizeof(LangAssocType));
    if (binds == NULL) {
      ar_leave(r);
      return NULL;
    }
    for (size_t i = 0; i < (size_t)na; i++) {
      LangAssocType *a = ar_assoc_type(r, depth + 1);
      if (a == NULL) {
        ar_leave(r);
        return NULL;
      }
      binds[i] = *a;
    }
    t->assoc_bindings = binds;
  }
  t->dyn_proj_assoc = ar_opt_str(r);
  uint32_t np = ar_count(r);
  t->n_param_types = np;
  if (!r->err && np > 0) {
    LangType **params =
        (LangType **)ar_alloc(r, (size_t)np * sizeof(LangType *));
    if (params == NULL) {
      ar_leave(r);
      return NULL;
    }
    for (size_t i = 0; i < (size_t)np; i++) {
      params[i] = ar_type(r, depth + 1);
    }
    t->param_types = params;
  }
  t->return_type = ar_type(r, depth + 1);
  t->mono_template = ar_opt_str(r);
  uint32_t nm = ar_count(r);
  t->n_mono_args = nm;
  if (!r->err && nm > 0) {
    LangType **args =
        (LangType **)ar_alloc(r, (size_t)nm * sizeof(LangType *));
    if (args == NULL) {
      ar_leave(r);
      return NULL;
    }
    for (size_t i = 0; i < (size_t)nm; i++) {
      args[i] = ar_type(r, depth + 1);
    }
    t->mono_args = args;
  }
  ar_leave(r);
  return r->err ? NULL : t;
}

/* ---- generic params / params / fields / variants --------------------- */

static void aw_generic(AstWriter *w, const LangGenericParam *g,
                       unsigned depth) {
  aw_opt_str(w, g->name);
  aw_span(w, g->span);
  aw_count(w, g->n_bounds);
  for (size_t i = 0; i < g->n_bounds; i++) {
    aw_bound(w, &g->bounds[i], depth + 1);
  }
}

static LangGenericParam *ar_generic(AstReader *r, unsigned depth) {
  LangGenericParam *g = (LangGenericParam *)ar_alloc(r,
                                                     sizeof(LangGenericParam));
  if (g == NULL) {
    return NULL;
  }
  g->name = ar_opt_str(r);
  g->span = ar_span(r);
  uint32_t n = ar_count(r);
  g->n_bounds = n;
  if (r->err || n == 0) {
    return g;
  }
  LangBound *bs = (LangBound *)ar_alloc(r, (size_t)n * sizeof(LangBound));
  if (bs == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < (size_t)n; i++) {
    LangBound *b = ar_bound(r, depth + 1);
    if (b == NULL) {
      return NULL;
    }
    bs[i] = *b;
  }
  g->bounds = bs;
  return g;
}

static void aw_param(AstWriter *w, const LangParam *p, unsigned depth) {
  aw_opt_str(w, p->name);
  aw_span(w, p->span);
  aw_u32(w, p->is_mut != 0 ? 1u : 0u);
  aw_u32(w, p->is_move != 0 ? 1u : 0u);
  aw_type(w, p->type, depth + 1);
}

static LangParam *ar_param(AstReader *r, unsigned depth) {
  LangParam *p = (LangParam *)ar_alloc(r, sizeof(LangParam));
  if (p == NULL) {
    return NULL;
  }
  p->name = ar_opt_str(r);
  p->span = ar_span(r);
  int f = 0;
  if (ar_flag(r, &f)) {
    p->is_mut = f;
  }
  if (ar_flag(r, &f)) {
    p->is_move = f;
  }
  p->type = ar_type(r, depth + 1);
  return r->err ? NULL : p;
}

static void aw_field(AstWriter *w, const LangField *f, unsigned depth) {
  aw_opt_str(w, f->name);
  aw_span(w, f->span);
  aw_type(w, f->type, depth + 1);
}

static LangField *ar_field(AstReader *r, unsigned depth) {
  LangField *f = (LangField *)ar_alloc(r, sizeof(LangField));
  if (f == NULL) {
    return NULL;
  }
  f->name = ar_opt_str(r);
  f->span = ar_span(r);
  f->type = ar_type(r, depth + 1);
  return r->err ? NULL : f;
}

static void aw_variant(AstWriter *w, const LangVariant *v,
                       unsigned depth) {
  aw_opt_str(w, v->name);
  aw_span(w, v->span);
  aw_count(w, v->n_payload);
  for (size_t i = 0; i < v->n_payload; i++) {
    aw_type(w, v->payload[i], depth + 1);
  }
}

static LangVariant *ar_variant(AstReader *r, unsigned depth) {
  LangVariant *v = (LangVariant *)ar_alloc(r, sizeof(LangVariant));
  if (v == NULL) {
    return NULL;
  }
  v->name = ar_opt_str(r);
  v->span = ar_span(r);
  uint32_t n = ar_count(r);
  v->n_payload = n;
  if (r->err || n == 0) {
    return v;
  }
  LangType **ps =
      (LangType **)ar_alloc(r, (size_t)n * sizeof(LangType *));
  if (ps == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < (size_t)n; i++) {
    ps[i] = ar_type(r, depth + 1);
  }
  v->payload = ps;
  return r->err ? NULL : v;
}

/* ---- expressions ------------------------------------------------------ */

static void aw_expr(AstWriter *w, const LangExpr *e, unsigned depth) {
  if (!aw_depth_ok(w, depth)) {
    return;
  }
  if (e == NULL) {
    aw_u32(w, 0);
    return;
  }
  aw_u32(w, 1);
  aw_u32(w, (uint32_t)e->kind);
  aw_span(w, e->span);
  aw_type(w, e->type, depth + 1);
  aw_type(w, e->dyn_coerce, depth + 1);
  switch (e->kind) {
  case LANG_EXPR_INT:
    aw_u64(w, e->as.int_lit.value);
    aw_u32(w, (uint32_t)e->as.int_lit.suffix);
    break;
  case LANG_EXPR_FLOAT: {
    uint64_t bits = 0;
    memcpy(&bits, &e->as.float_lit.value, sizeof(bits));
    aw_u32(w, (uint32_t)e->as.float_lit.suffix);
    aw_u64(w, bits);
    break;
  }
  case LANG_EXPR_BOOL:
    aw_u32(w, (uint32_t)e->as.bool_lit.value);
    break;
  case LANG_EXPR_STRING:
    aw_bytes_data(w, e->as.string_lit.data, e->as.string_lit.length);
    aw_u32(w, e->as.string_lit.is_byte != 0 ? 1u : 0u);
    break;
  case LANG_EXPR_IDENT:
    aw_opt_str(w, e->as.ident.name);
    break;
  case LANG_EXPR_PATH:
    aw_name_path(w, &e->as.path.path);
    break;
  case LANG_EXPR_UNARY:
    aw_u32(w, (uint32_t)e->as.unary.op);
    aw_expr(w, e->as.unary.operand, depth + 1);
    break;
  case LANG_EXPR_BINARY:
    aw_u32(w, (uint32_t)e->as.binary.op);
    aw_expr(w, e->as.binary.lhs, depth + 1);
    aw_expr(w, e->as.binary.rhs, depth + 1);
    break;
  case LANG_EXPR_ASSIGN:
    aw_expr(w, e->as.assign.target, depth + 1);
    aw_expr(w, e->as.assign.value, depth + 1);
    break;
  case LANG_EXPR_CALL:
    aw_expr(w, e->as.call.callee, depth + 1);
    aw_count(w, e->as.call.n_type_args);
    for (size_t i = 0; i < e->as.call.n_type_args; i++) {
      aw_type(w, e->as.call.type_args[i], depth + 1);
    }
    aw_count(w, e->as.call.n_args);
    for (size_t i = 0; i < e->as.call.n_args; i++) {
      aw_expr(w, e->as.call.args[i], depth + 1);
    }
    aw_opt_str(w, e->as.call.method_trait);
    aw_count(w, e->as.call.n_method_trait_args);
    for (size_t i = 0; i < e->as.call.n_method_trait_args; i++) {
      aw_type(w, e->as.call.method_trait_args[i], depth + 1);
    }
    break;
  case LANG_EXPR_INDEX:
    aw_expr(w, e->as.index.base, depth + 1);
    aw_expr(w, e->as.index.index, depth + 1);
    break;
  case LANG_EXPR_FIELD:
    aw_expr(w, e->as.field.base, depth + 1);
    aw_opt_str(w, e->as.field.field);
    break;
  case LANG_EXPR_ARRAY:
    aw_count(w, e->as.array.count);
    for (size_t i = 0; i < e->as.array.count; i++) {
      aw_expr(w, e->as.array.elems[i], depth + 1);
    }
    break;
  case LANG_EXPR_TUPLE:
    aw_count(w, e->as.tuple.count);
    for (size_t i = 0; i < e->as.tuple.count; i++) {
      aw_expr(w, e->as.tuple.elems[i], depth + 1);
    }
    break;
  case LANG_EXPR_BLOCK:
    aw_block(w, e->as.block.block, depth + 1);
    break;
  case LANG_EXPR_CAST:
    aw_expr(w, e->as.cast.operand, depth + 1);
    aw_type(w, e->as.cast.type, depth + 1);
    aw_u32(w, e->as.cast.unchecked != 0 ? 1u : 0u);
    break;
  case LANG_EXPR_TRY:
    aw_expr(w, e->as.try_expr.operand, depth + 1);
    break;
  case LANG_EXPR_COALESCE:
    aw_expr(w, e->as.coalesce.lhs, depth + 1);
    aw_expr(w, e->as.coalesce.rhs, depth + 1);
    break;
  case LANG_EXPR_SPAWN:
    aw_expr(w, e->as.spawn.call, depth + 1);
    aw_expr(w, e->as.spawn.delay, depth + 1);
    break;
  case LANG_EXPR_TIMER:
    aw_expr(w, e->as.timer.call, depth + 1);
    break;
  }
}

static LangExpr *ar_expr(AstReader *r, unsigned depth) {
  if (!ar_enter(r) || depth > AST_CODEC_MAX_DEPTH) {
    r->err = 1;
    return NULL;
  }
  uint32_t present = ar_u32(r);
  if (present > 1u) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  if (present == 0) {
    ar_leave(r);
    return NULL;
  }
  LangExpr *e = (LangExpr *)ar_alloc(r, sizeof(LangExpr));
  if (e == NULL) {
    ar_leave(r);
    return NULL;
  }
  uint32_t kind = ar_u32(r);
  if (kind > (uint32_t)LANG_EXPR_TIMER) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  e->kind = (LangExprKind)kind;
  e->span = ar_span(r);
  e->type = ar_type(r, depth + 1);
  e->dyn_coerce = ar_type(r, depth + 1);
  switch (e->kind) {
  case LANG_EXPR_INT: {
    e->as.int_lit.value = ar_u64(r);
    uint32_t s = ar_u32(r);
    if (s > (uint32_t)LANG_INT_SUFFIX_USIZE) {
      ar_fail(r);
    }
    e->as.int_lit.suffix = (LangIntSuffix)s;
    break;
  }
  case LANG_EXPR_FLOAT: {
    uint32_t s = ar_u32(r);
    uint64_t bits = ar_u64(r);
    if (s > (uint32_t)LANG_FLOAT_SUFFIX_F64) {
      ar_fail(r);
    }
    e->as.float_lit.suffix = (LangFloatSuffix)s;
    memcpy(&e->as.float_lit.value, &bits, sizeof(bits));
    break;
  }
  case LANG_EXPR_BOOL:
    e->as.bool_lit.value = (int)ar_u32(r);
    break;
  case LANG_EXPR_STRING: {
    size_t n = 0;
    e->as.string_lit.data = ar_bytes_data(r, &n);
    e->as.string_lit.length = n;
    int flag = 0;
    if (ar_flag(r, &flag)) {
      e->as.string_lit.is_byte = flag;
    }
    break;
  }
  case LANG_EXPR_IDENT:
    e->as.ident.name = ar_opt_str(r);
    break;
  case LANG_EXPR_PATH:
    ar_name_path(r, &e->as.path.path);
    break;
  case LANG_EXPR_UNARY: {
    uint32_t op = ar_u32(r);
    if (op > (uint32_t)LANG_UN_MOVE) {
      ar_fail(r);
    }
    e->as.unary.op = (LangUnaryOp)op;
    e->as.unary.operand = ar_expr(r, depth + 1);
    break;
  }
  case LANG_EXPR_BINARY: {
    uint32_t op = ar_u32(r);
    if (op > (uint32_t)LANG_BIN_OR) {
      ar_fail(r);
    }
    e->as.binary.op = (LangBinaryOp)op;
    e->as.binary.lhs = ar_expr(r, depth + 1);
    e->as.binary.rhs = ar_expr(r, depth + 1);
    break;
  }
  case LANG_EXPR_ASSIGN:
    e->as.assign.target = ar_expr(r, depth + 1);
    e->as.assign.value = ar_expr(r, depth + 1);
    break;
  case LANG_EXPR_CALL: {
    e->as.call.callee = ar_expr(r, depth + 1);
    uint32_t nt = ar_count(r);
    e->as.call.n_type_args = nt;
    if (!r->err && nt > 0) {
      LangType **ts =
          (LangType **)ar_alloc(r, (size_t)nt * sizeof(LangType *));
      if (ts != NULL) {
        for (size_t i = 0; i < (size_t)nt; i++) {
          ts[i] = ar_type(r, depth + 1);
        }
        e->as.call.type_args = ts;
      }
    }
    uint32_t na = ar_count(r);
    e->as.call.n_args = na;
    if (!r->err && na > 0) {
      LangExpr **as =
          (LangExpr **)ar_alloc(r, (size_t)na * sizeof(LangExpr *));
      if (as != NULL) {
        for (size_t i = 0; i < (size_t)na; i++) {
          as[i] = ar_expr(r, depth + 1);
        }
        e->as.call.args = as;
      }
    }
    e->as.call.method_trait = ar_opt_str(r);
    uint32_t nm = ar_count(r);
    e->as.call.n_method_trait_args = nm;
    if (!r->err && nm > 0) {
      LangType **ms =
          (LangType **)ar_alloc(r, (size_t)nm * sizeof(LangType *));
      if (ms != NULL) {
        for (size_t i = 0; i < (size_t)nm; i++) {
          ms[i] = ar_type(r, depth + 1);
        }
        e->as.call.method_trait_args = ms;
      }
    }
    break;
  }
  case LANG_EXPR_INDEX:
    e->as.index.base = ar_expr(r, depth + 1);
    e->as.index.index = ar_expr(r, depth + 1);
    break;
  case LANG_EXPR_FIELD:
    e->as.field.base = ar_expr(r, depth + 1);
    e->as.field.field = ar_opt_str(r);
    break;
  case LANG_EXPR_ARRAY: {
    uint32_t n = ar_count(r);
    e->as.array.count = n;
    if (!r->err && n > 0) {
      LangExpr **es =
          (LangExpr **)ar_alloc(r, (size_t)n * sizeof(LangExpr *));
      if (es != NULL) {
        for (size_t i = 0; i < (size_t)n; i++) {
          es[i] = ar_expr(r, depth + 1);
        }
        e->as.array.elems = es;
      }
    }
    break;
  }
  case LANG_EXPR_TUPLE: {
    uint32_t n = ar_count(r);
    e->as.tuple.count = n;
    if (!r->err && n > 0) {
      LangExpr **es =
          (LangExpr **)ar_alloc(r, (size_t)n * sizeof(LangExpr *));
      if (es != NULL) {
        for (size_t i = 0; i < (size_t)n; i++) {
          es[i] = ar_expr(r, depth + 1);
        }
        e->as.tuple.elems = es;
      }
    }
    break;
  }
  case LANG_EXPR_BLOCK:
    e->as.block.block = ar_block(r, depth + 1);
    break;
  case LANG_EXPR_CAST:
    e->as.cast.operand = ar_expr(r, depth + 1);
    e->as.cast.type = ar_type(r, depth + 1);
    {
      int flag = 0;
      if (ar_flag(r, &flag)) {
        e->as.cast.unchecked = flag;
      }
    }
    break;
  case LANG_EXPR_TRY:
    e->as.try_expr.operand = ar_expr(r, depth + 1);
    break;
  case LANG_EXPR_COALESCE:
    e->as.coalesce.lhs = ar_expr(r, depth + 1);
    e->as.coalesce.rhs = ar_expr(r, depth + 1);
    break;
  case LANG_EXPR_SPAWN:
    e->as.spawn.call = ar_expr(r, depth + 1);
    e->as.spawn.delay = ar_expr(r, depth + 1);
    break;
  case LANG_EXPR_TIMER:
    e->as.timer.call = ar_expr(r, depth + 1);
    break;
  }
  ar_leave(r);
  return r->err ? NULL : e;
}

/* ---- patterns --------------------------------------------------------- */

static void aw_pattern(AstWriter *w, const LangPattern *p,
                       unsigned depth) {
  aw_u32(w, (uint32_t)p->kind);
  aw_span(w, p->span);
  aw_opt_str(w, p->name);
  aw_name_path(w, &p->path);
  aw_u64(w, p->int_value);
  aw_u32(w, (uint32_t)p->int_suffix);
  {
    uint64_t bits = 0;
    memcpy(&bits, &p->float_value, sizeof(bits));
    aw_u64(w, bits);
  }
  aw_u32(w, (uint32_t)p->float_suffix);
  aw_u32(w, (uint32_t)p->bool_value);
  aw_opt_bytes(w, p->string_data, p->string_length);
  aw_u32(w, p->string_is_byte != 0 ? 1u : 0u);
  aw_count(w, p->n_subpatterns);
  for (size_t i = 0; i < p->n_subpatterns; i++) {
    aw_pattern(w, &p->subpatterns[i], depth + 1);
  }
}

static int ar_pattern_into(AstReader *r, LangPattern *p, unsigned depth) {
  if (!ar_enter(r) || depth > AST_CODEC_MAX_DEPTH) {
    r->err = 1;
    return 0;
  }
  memset(p, 0, sizeof(*p));
  uint32_t kind = ar_u32(r);
  if (kind > (uint32_t)LANG_PAT_TUPLE) {
    ar_fail(r);
    ar_leave(r);
    return 0;
  }
  p->kind = (LangPatternKind)kind;
  p->span = ar_span(r);
  p->name = ar_opt_str(r);
  ar_name_path(r, &p->path);
  p->int_value = ar_u64(r);
  uint32_t isuf = ar_u32(r);
  if (isuf > (uint32_t)LANG_INT_SUFFIX_USIZE) {
    ar_fail(r);
  }
  p->int_suffix = (LangIntSuffix)isuf;
  uint64_t bits = ar_u64(r);
  memcpy(&p->float_value, &bits, sizeof(bits));
  uint32_t fsuf = ar_u32(r);
  if (fsuf > (uint32_t)LANG_FLOAT_SUFFIX_F64) {
    ar_fail(r);
  }
  p->float_suffix = (LangFloatSuffix)fsuf;
  p->bool_value = (int)ar_u32(r);
  size_t slen = 0;
  p->string_data = ar_opt_bytes(r, &slen);
  p->string_length = slen;
  int flag = 0;
  if (ar_flag(r, &flag)) {
    p->string_is_byte = flag;
  }
  uint32_t ns = ar_count(r);
  p->n_subpatterns = ns;
  if (!r->err && ns > 0) {
    LangPattern *subs =
        (LangPattern *)ar_alloc(r, (size_t)ns * sizeof(LangPattern));
    if (subs != NULL) {
      for (size_t i = 0; i < (size_t)ns; i++) {
        if (!ar_pattern_into(r, &subs[i], depth + 1)) {
          break;
        }
      }
      p->subpatterns = subs;
    }
  }
  ar_leave(r);
  return !r->err;
}

/* ---- statements / blocks --------------------------------------------- */

static void aw_match_arm(AstWriter *w, const LangMatchArm *a,
                         unsigned depth) {
  aw_pattern(w, &a->pattern, depth + 1);
  aw_expr(w, a->guard, depth + 1);
  aw_block(w, a->block, depth + 1);
  aw_expr(w, a->expr, depth + 1);
  aw_span(w, a->span);
}

static LangMatchArm *ar_match_arm(AstReader *r, unsigned depth) {
  LangMatchArm *a = (LangMatchArm *)ar_alloc(r, sizeof(LangMatchArm));
  if (a == NULL) {
    return NULL;
  }
  if (!ar_pattern_into(r, &a->pattern, depth + 1)) {
    return NULL;
  }
  a->guard = ar_expr(r, depth + 1);
  a->block = ar_block(r, depth + 1);
  a->expr = ar_expr(r, depth + 1);
  a->span = ar_span(r);
  return r->err ? NULL : a;
}

static void aw_stmt(AstWriter *w, const LangStmt *s, unsigned depth) {
  if (!aw_depth_ok(w, depth)) {
    return;
  }
  if (s == NULL) {
    aw_u32(w, 0);
    return;
  }
  aw_u32(w, 1);
  aw_u32(w, (uint32_t)s->kind);
  aw_span(w, s->span);
  switch (s->kind) {
  case LANG_STMT_LOCAL:
    aw_type(w, s->as.local.type, depth + 1);
    aw_opt_str(w, s->as.local.name);
    aw_span(w, s->as.local.name_span);
    aw_expr(w, s->as.local.init, depth + 1);
    break;
  case LANG_STMT_EXPR:
    aw_expr(w, s->as.expr_stmt.expr, depth + 1);
    break;
  case LANG_STMT_IF:
    aw_expr(w, s->as.if_stmt.cond, depth + 1);
    aw_block(w, s->as.if_stmt.then_block, depth + 1);
    aw_stmt(w, s->as.if_stmt.else_if, depth + 1);
    aw_block(w, s->as.if_stmt.else_block, depth + 1);
    break;
  case LANG_STMT_WHILE:
    aw_expr(w, s->as.while_stmt.cond, depth + 1);
    aw_block(w, s->as.while_stmt.body, depth + 1);
    aw_opt_str(w, s->as.while_stmt.label);
    break;
  case LANG_STMT_FOR:
    aw_opt_str(w, s->as.for_stmt.var);
    aw_span(w, s->as.for_stmt.var_span);
    aw_expr(w, s->as.for_stmt.iter, depth + 1);
    aw_block(w, s->as.for_stmt.body, depth + 1);
    aw_opt_str(w, s->as.for_stmt.label);
    break;
  case LANG_STMT_LOOP:
    aw_block(w, s->as.loop_stmt.body, depth + 1);
    aw_opt_str(w, s->as.loop_stmt.label);
    break;
  case LANG_STMT_RETURN:
    aw_expr(w, s->as.return_stmt.value, depth + 1);
    break;
  case LANG_STMT_BREAK:
  case LANG_STMT_CONTINUE:
    aw_opt_str(w, s->as.break_continue.label);
    break;
  case LANG_STMT_DEFER:
    aw_block(w, s->as.defer_stmt.body, depth + 1);
    aw_u32(w, s->as.defer_stmt.is_errdefer != 0 ? 1u : 0u);
    break;
  case LANG_STMT_MATCH:
    aw_expr(w, s->as.match_stmt.scrutinee, depth + 1);
    aw_count(w, s->as.match_stmt.n_arms);
    for (size_t i = 0; i < s->as.match_stmt.n_arms; i++) {
      aw_match_arm(w, &s->as.match_stmt.arms[i], depth + 1);
    }
    break;
  case LANG_STMT_UNCHECKED:
    aw_opt_str(w, s->as.unchecked_stmt.reason);
    aw_expr(w, s->as.unchecked_stmt.requires, depth + 1);
    aw_block(w, s->as.unchecked_stmt.body, depth + 1);
    break;
  case LANG_STMT_SCOPE:
    aw_block(w, s->as.scope_stmt.body, depth + 1);
    break;
  }
}

static LangStmt *ar_stmt(AstReader *r, unsigned depth) {
  if (!ar_enter(r) || depth > AST_CODEC_MAX_DEPTH) {
    r->err = 1;
    return NULL;
  }
  uint32_t present = ar_u32(r);
  if (present > 1u) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  if (present == 0) {
    ar_leave(r);
    return NULL;
  }
  LangStmt *s = (LangStmt *)ar_alloc(r, sizeof(LangStmt));
  if (s == NULL) {
    ar_leave(r);
    return NULL;
  }
  uint32_t kind = ar_u32(r);
  if (kind > (uint32_t)LANG_STMT_SCOPE) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  s->kind = (LangStmtKind)kind;
  s->span = ar_span(r);
  switch (s->kind) {
  case LANG_STMT_LOCAL:
    s->as.local.type = ar_type(r, depth + 1);
    s->as.local.name = ar_opt_str(r);
    s->as.local.name_span = ar_span(r);
    s->as.local.init = ar_expr(r, depth + 1);
    break;
  case LANG_STMT_EXPR:
    s->as.expr_stmt.expr = ar_expr(r, depth + 1);
    break;
  case LANG_STMT_IF:
    s->as.if_stmt.cond = ar_expr(r, depth + 1);
    s->as.if_stmt.then_block = ar_block(r, depth + 1);
    s->as.if_stmt.else_if = ar_stmt(r, depth + 1);
    s->as.if_stmt.else_block = ar_block(r, depth + 1);
    break;
  case LANG_STMT_WHILE:
    s->as.while_stmt.cond = ar_expr(r, depth + 1);
    s->as.while_stmt.body = ar_block(r, depth + 1);
    s->as.while_stmt.label = ar_opt_str(r);
    break;
  case LANG_STMT_FOR:
    s->as.for_stmt.var = ar_opt_str(r);
    s->as.for_stmt.var_span = ar_span(r);
    s->as.for_stmt.iter = ar_expr(r, depth + 1);
    s->as.for_stmt.body = ar_block(r, depth + 1);
    s->as.for_stmt.label = ar_opt_str(r);
    break;
  case LANG_STMT_LOOP:
    s->as.loop_stmt.body = ar_block(r, depth + 1);
    s->as.loop_stmt.label = ar_opt_str(r);
    break;
  case LANG_STMT_RETURN:
    s->as.return_stmt.value = ar_expr(r, depth + 1);
    break;
  case LANG_STMT_BREAK:
  case LANG_STMT_CONTINUE:
    s->as.break_continue.label = ar_opt_str(r);
    break;
  case LANG_STMT_DEFER: {
    s->as.defer_stmt.body = ar_block(r, depth + 1);
    int flag = 0;
    if (ar_flag(r, &flag)) {
      s->as.defer_stmt.is_errdefer = flag;
    }
    break;
  }
  case LANG_STMT_MATCH: {
    s->as.match_stmt.scrutinee = ar_expr(r, depth + 1);
    uint32_t n = ar_count(r);
    s->as.match_stmt.n_arms = n;
    if (!r->err && n > 0) {
      LangMatchArm *arms =
          (LangMatchArm *)ar_alloc(r, (size_t)n * sizeof(LangMatchArm));
      if (arms != NULL) {
        for (size_t i = 0; i < (size_t)n; i++) {
          LangMatchArm *arm = ar_match_arm(r, depth + 1);
          if (arm == NULL) {
            break;
          }
          arms[i] = *arm;
        }
        s->as.match_stmt.arms = arms;
      }
    }
    break;
  }
  case LANG_STMT_UNCHECKED:
    s->as.unchecked_stmt.reason = ar_opt_str(r);
    s->as.unchecked_stmt.requires = ar_expr(r, depth + 1);
    s->as.unchecked_stmt.body = ar_block(r, depth + 1);
    break;
  case LANG_STMT_SCOPE:
    s->as.scope_stmt.body = ar_block(r, depth + 1);
    break;
  }
  ar_leave(r);
  return r->err ? NULL : s;
}

static void aw_block(AstWriter *w, const LangBlock *b, unsigned depth) {
  if (!aw_depth_ok(w, depth)) {
    return;
  }
  if (b == NULL) {
    aw_u32(w, 0);
    return;
  }
  aw_u32(w, 1);
  aw_span(w, b->span);
  aw_count(w, b->count);
  for (size_t i = 0; i < b->count; i++) {
    aw_stmt(w, b->stmts[i], depth + 1);
  }
}

static LangBlock *ar_block(AstReader *r, unsigned depth) {
  if (!ar_enter(r) || depth > AST_CODEC_MAX_DEPTH) {
    r->err = 1;
    return NULL;
  }
  uint32_t present = ar_u32(r);
  if (present > 1u) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  if (present == 0) {
    ar_leave(r);
    return NULL;
  }
  LangBlock *b = (LangBlock *)ar_alloc(r, sizeof(LangBlock));
  if (b == NULL) {
    ar_leave(r);
    return NULL;
  }
  b->span = ar_span(r);
  uint32_t n = ar_count(r);
  b->count = n;
  if (!r->err && n > 0) {
    LangStmt **ss =
        (LangStmt **)ar_alloc(r, (size_t)n * sizeof(LangStmt *));
    if (ss != NULL) {
      for (size_t i = 0; i < (size_t)n; i++) {
        ss[i] = ar_stmt(r, depth + 1);
      }
      b->stmts = ss;
    }
  }
  ar_leave(r);
  return r->err ? NULL : b;
}

/* ---- items ------------------------------------------------------------ */

static void aw_contract(AstWriter *w, const LangContractClause *c,
                        unsigned depth) {
  aw_opt_str(w, c->keyword);
  aw_span(w, c->span);
  aw_expr(w, c->expr, depth + 1);
}

static LangContractClause *ar_contract(AstReader *r, unsigned depth) {
  LangContractClause *c =
      (LangContractClause *)ar_alloc(r, sizeof(LangContractClause));
  if (c == NULL) {
    return NULL;
  }
  c->keyword = ar_opt_str(r);
  c->span = ar_span(r);
  c->expr = ar_expr(r, depth + 1);
  return r->err ? NULL : c;
}

static void aw_provide(AstWriter *w, const LangEffectProvide *p) {
  aw_name_path(w, &p->service);
  aw_name_path(w, &p->provider);
  aw_u32(w, p->has_provider != 0 ? 1u : 0u);
  aw_span(w, p->span);
}

static LangEffectProvide *ar_provide(AstReader *r) {
  LangEffectProvide *p =
      (LangEffectProvide *)ar_alloc(r, sizeof(LangEffectProvide));
  if (p == NULL) {
    return NULL;
  }
  ar_name_path(r, &p->service);
  ar_name_path(r, &p->provider);
  int flag = 0;
  if (ar_flag(r, &flag)) {
    p->has_provider = flag;
  }
  p->span = ar_span(r);
  return r->err ? NULL : p;
}

static void aw_item(AstWriter *w, const LangItem *it, unsigned depth) {
  if (!aw_depth_ok(w, depth)) {
    return;
  }
  if (it == NULL) {
    aw_u32(w, 0);
    return;
  }
  aw_u32(w, 1);
  aw_u32(w, (uint32_t)it->kind);
  aw_span(w, it->span);
  int flags[6] = {it->is_pub,           it->is_linear,
                  it->is_copy,          it->attr_skip,
                  it->deprecated,       it->repr_c};
  for (size_t i = 0; i < 6u; i++) {
    aw_u32(w, flags[i] != 0 ? 1u : 0u);
  }
  aw_opt_str(w, it->deprecated_replacement);
  aw_span(w, it->deprecated_span);
  aw_opt_str(w, it->repr_tag_name);
  aw_span(w, it->repr_span);
  aw_span(w, it->repr_tag_span);
  aw_u32(w, (uint32_t)it->repr_c_tag);
  aw_u32(w, it->derive_copy != 0 ? 1u : 0u);
  aw_u32(w, it->derive_eq != 0 ? 1u : 0u);
  aw_span(w, it->derive_copy_span);
  aw_span(w, it->derive_eq_span);
  aw_opt_str(w, it->name);
  aw_span(w, it->name_span);
  aw_opt_str(w, it->src_path);
  aw_u32(w, it->is_mono_instance != 0 ? 1u : 0u);
  aw_count(w, it->n_generics);
  for (size_t i = 0; i < it->n_generics; i++) {
    aw_generic(w, &it->generics[i], depth + 1);
  }
  aw_count(w, it->n_supertraits);
  for (size_t i = 0; i < it->n_supertraits; i++) {
    aw_bound(w, &it->supertraits[i], depth + 1);
  }
  switch (it->kind) {
  case LANG_ITEM_FN:
    aw_count(w, it->as.fn.n_params);
    for (size_t i = 0; i < it->as.fn.n_params; i++) {
      aw_param(w, &it->as.fn.params[i], depth + 1);
    }
    aw_type(w, it->as.fn.return_type, depth + 1);
    aw_count(w, it->as.fn.n_needs);
    for (size_t i = 0; i < it->as.fn.n_needs; i++) {
      aw_name_path(w, &it->as.fn.needs[i]);
    }
    aw_count(w, it->as.fn.n_provides);
    for (size_t i = 0; i < it->as.fn.n_provides; i++) {
      aw_provide(w, &it->as.fn.provides[i]);
    }
    aw_count(w, it->as.fn.n_contracts);
    for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
      aw_contract(w, &it->as.fn.contracts[i], depth + 1);
    }
    aw_u32(w, it->as.fn.has_error_set != 0 ? 1u : 0u);
    aw_count(w, it->as.fn.n_error_set);
    for (size_t i = 0; i < it->as.fn.n_error_set; i++) {
      aw_name_path(w, &it->as.fn.error_set[i]);
    }
    aw_block(w, it->as.fn.body, depth + 1);
    break;
  case LANG_ITEM_STRUCT:
    aw_count(w, it->as.struct_decl.n_fields);
    for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
      aw_field(w, &it->as.struct_decl.fields[i], depth + 1);
    }
    break;
  case LANG_ITEM_ENUM:
    aw_count(w, it->as.enum_decl.n_variants);
    for (size_t i = 0; i < it->as.enum_decl.n_variants; i++) {
      aw_variant(w, &it->as.enum_decl.variants[i], depth + 1);
    }
    break;
  case LANG_ITEM_TYPE:
    aw_type(w, it->as.type_decl.type, depth + 1);
    break;
  case LANG_ITEM_CONST:
  case LANG_ITEM_GLOBAL:
    aw_type(w, it->as.const_decl.type, depth + 1);
    aw_expr(w, it->as.const_decl.init, depth + 1);
    break;
  case LANG_ITEM_DROP:
    aw_type(w, it->as.drop_decl.type, depth + 1);
    aw_block(w, it->as.drop_decl.body, depth + 1);
    break;
  case LANG_ITEM_EXTERN:
    aw_opt_str(w, it->as.extern_decl.extern_name);
    aw_count(w, it->as.extern_decl.n_params);
    for (size_t i = 0; i < it->as.extern_decl.n_params; i++) {
      aw_param(w, &it->as.extern_decl.params[i], depth + 1);
    }
    aw_type(w, it->as.extern_decl.return_type, depth + 1);
    break;
  case LANG_ITEM_TEST:
    aw_opt_str(w, it->as.test_decl.test_name);
    aw_count(w, it->as.test_decl.n_params);
    for (size_t i = 0; i < it->as.test_decl.n_params; i++) {
      aw_param(w, &it->as.test_decl.params[i], depth + 1);
    }
    aw_type(w, it->as.test_decl.return_type, depth + 1);
    aw_count(w, it->as.test_decl.n_needs);
    for (size_t i = 0; i < it->as.test_decl.n_needs; i++) {
      aw_name_path(w, &it->as.test_decl.needs[i]);
    }
    aw_count(w, it->as.test_decl.n_provides);
    for (size_t i = 0; i < it->as.test_decl.n_provides; i++) {
      aw_provide(w, &it->as.test_decl.provides[i]);
    }
    aw_block(w, it->as.test_decl.body, depth + 1);
    break;
  case LANG_ITEM_SERVICE:
    aw_count(w, it->as.service_decl.n_methods);
    for (size_t i = 0; i < it->as.service_decl.n_methods; i++) {
      aw_item(w, it->as.service_decl.methods[i], depth + 1);
    }
    break;
  case LANG_ITEM_PROVIDER:
    aw_name_path(w, &it->as.provider_decl.service);
    aw_span(w, it->as.provider_decl.service_span);
    aw_count(w, it->as.provider_decl.n_methods);
    for (size_t i = 0; i < it->as.provider_decl.n_methods; i++) {
      aw_item(w, it->as.provider_decl.methods[i], depth + 1);
    }
    break;
  case LANG_ITEM_TRAIT:
  case LANG_ITEM_IMPL:
    aw_count(w, it->as.methods.n_methods);
    for (size_t i = 0; i < it->as.methods.n_methods; i++) {
      aw_item(w, it->as.methods.methods[i], depth + 1);
    }
    aw_type(w, it->as.methods.for_type, depth + 1);
    aw_count(w, it->as.methods.n_trait_args);
    for (size_t i = 0; i < it->as.methods.n_trait_args; i++) {
      aw_type(w, it->as.methods.trait_args[i], depth + 1);
    }
    aw_count(w, it->as.methods.n_assoc);
    for (size_t i = 0; i < it->as.methods.n_assoc; i++) {
      aw_assoc_type(w, &it->as.methods.assoc[i], depth + 1);
    }
    aw_u32(w, it->as.methods.is_unchecked != 0 ? 1u : 0u);
    aw_opt_str(w, it->as.methods.unchecked_reason);
    aw_expr(w, it->as.methods.unchecked_requires, depth + 1);
    aw_span(w, it->as.methods.unchecked_span);
    break;
  }
}

static LangItem *ar_item(AstReader *r, unsigned depth) {
  if (!ar_enter(r) || depth > AST_CODEC_MAX_DEPTH) {
    r->err = 1;
    return NULL;
  }
  uint32_t present = ar_u32(r);
  if (present > 1u) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  if (present == 0) {
    ar_leave(r);
    return NULL;
  }
  LangItem *it = (LangItem *)ar_alloc(r, sizeof(LangItem));
  if (it == NULL) {
    ar_leave(r);
    return NULL;
  }
  uint32_t kind = ar_u32(r);
  if (kind > (uint32_t)LANG_ITEM_PROVIDER) {
    ar_fail(r);
    ar_leave(r);
    return NULL;
  }
  it->kind = (LangItemKind)kind;
  it->span = ar_span(r);
  int flags[6];
  for (size_t i = 0; i < 6u; i++) {
    if (!ar_flag(r, &flags[i])) {
      ar_leave(r);
      return NULL;
    }
  }
  it->is_pub = flags[0];
  it->is_linear = flags[1];
  it->is_copy = flags[2];
  it->attr_skip = flags[3];
  it->deprecated = flags[4];
  it->repr_c = flags[5];
  it->deprecated_replacement = ar_opt_str(r);
  it->deprecated_span = ar_span(r);
  it->repr_tag_name = ar_opt_str(r);
  it->repr_span = ar_span(r);
  it->repr_tag_span = ar_span(r);
  uint32_t tag = ar_u32(r);
  if (tag > (uint32_t)LANG_TYPE_ERROR) {
    ar_fail(r);
  }
  it->repr_c_tag = (LangTypeKind)tag;
  if (ar_flag(r, &flags[0])) {
    it->derive_copy = flags[0];
  }
  if (ar_flag(r, &flags[0])) {
    it->derive_eq = flags[0];
  }
  it->derive_copy_span = ar_span(r);
  it->derive_eq_span = ar_span(r);
  it->name = ar_opt_str(r);
  it->name_span = ar_span(r);
  it->src_path = ar_opt_str(r);
  if (ar_flag(r, &flags[0])) {
    it->is_mono_instance = flags[0];
  }
  uint32_t ng = ar_count(r);
  it->n_generics = ng;
  if (!r->err && ng > 0) {
    LangGenericParam *gs = (LangGenericParam *)ar_alloc(
        r, (size_t)ng * sizeof(LangGenericParam));
    if (gs != NULL) {
      for (size_t i = 0; i < (size_t)ng; i++) {
        LangGenericParam *g = ar_generic(r, depth + 1);
        if (g == NULL) {
          break;
        }
        gs[i] = *g;
      }
      it->generics = gs;
    }
  }
  uint32_t ns = ar_count(r);
  it->n_supertraits = ns;
  if (!r->err && ns > 0) {
    LangBound *bs =
        (LangBound *)ar_alloc(r, (size_t)ns * sizeof(LangBound));
    if (bs != NULL) {
      for (size_t i = 0; i < (size_t)ns; i++) {
        LangBound *b = ar_bound(r, depth + 1);
        if (b == NULL) {
          break;
        }
        bs[i] = *b;
      }
      it->supertraits = bs;
    }
  }
  switch (it->kind) {
  case LANG_ITEM_FN: {
    uint32_t np = ar_count(r);
    it->as.fn.n_params = np;
    if (!r->err && np > 0) {
      LangParam *ps = (LangParam *)ar_alloc(r, (size_t)np * sizeof(LangParam));
      if (ps != NULL) {
        for (size_t i = 0; i < (size_t)np; i++) {
          LangParam *p = ar_param(r, depth + 1);
          if (p == NULL) {
            break;
          }
          ps[i] = *p;
        }
        it->as.fn.params = ps;
      }
    }
    it->as.fn.return_type = ar_type(r, depth + 1);
    uint32_t nn = ar_count(r);
    it->as.fn.n_needs = nn;
    if (!r->err && nn > 0) {
      LangNamePath *ns2 =
          (LangNamePath *)ar_alloc(r, (size_t)nn * sizeof(LangNamePath));
      if (ns2 != NULL) {
        for (size_t i = 0; i < (size_t)nn; i++) {
          ar_name_path(r, &ns2[i]);
        }
        it->as.fn.needs = ns2;
      }
    }
    uint32_t nprov = ar_count(r);
    it->as.fn.n_provides = nprov;
    if (!r->err && nprov > 0) {
      LangEffectProvide *pv = (LangEffectProvide *)ar_alloc(
          r, (size_t)nprov * sizeof(LangEffectProvide));
      if (pv != NULL) {
        for (size_t i = 0; i < (size_t)nprov; i++) {
          LangEffectProvide *p = ar_provide(r);
          if (p == NULL) {
            break;
          }
          pv[i] = *p;
        }
        it->as.fn.provides = pv;
      }
    }
    uint32_t nc = ar_count(r);
    it->as.fn.n_contracts = nc;
    if (!r->err && nc > 0) {
      LangContractClause *cs = (LangContractClause *)ar_alloc(
          r, (size_t)nc * sizeof(LangContractClause));
      if (cs != NULL) {
        for (size_t i = 0; i < (size_t)nc; i++) {
          LangContractClause *c = ar_contract(r, depth + 1);
          if (c == NULL) {
            break;
          }
          cs[i] = *c;
        }
        it->as.fn.contracts = cs;
      }
    }
    {
      int es_flag = 0;
      if (ar_flag(r, &es_flag)) {
        it->as.fn.has_error_set = es_flag;
      }
      uint32_t ne = ar_count(r);
      it->as.fn.n_error_set = ne;
      if (!r->err && ne > 0) {
        LangNamePath *es =
            (LangNamePath *)ar_alloc(r, (size_t)ne * sizeof(LangNamePath));
        if (es != NULL) {
          for (size_t i = 0; i < (size_t)ne; i++) {
            ar_name_path(r, &es[i]);
          }
          it->as.fn.error_set = es;
        }
      }
    }
    it->as.fn.body = ar_block(r, depth + 1);
    break;
  }
  case LANG_ITEM_STRUCT: {
    uint32_t nf = ar_count(r);
    it->as.struct_decl.n_fields = nf;
    if (!r->err && nf > 0) {
      LangField *fs = (LangField *)ar_alloc(r, (size_t)nf * sizeof(LangField));
      if (fs != NULL) {
        for (size_t i = 0; i < (size_t)nf; i++) {
          LangField *f = ar_field(r, depth + 1);
          if (f == NULL) {
            break;
          }
          fs[i] = *f;
        }
        it->as.struct_decl.fields = fs;
      }
    }
    break;
  }
  case LANG_ITEM_ENUM: {
    uint32_t nv = ar_count(r);
    it->as.enum_decl.n_variants = nv;
    if (!r->err && nv > 0) {
      LangVariant *vs =
          (LangVariant *)ar_alloc(r, (size_t)nv * sizeof(LangVariant));
      if (vs != NULL) {
        for (size_t i = 0; i < (size_t)nv; i++) {
          LangVariant *v = ar_variant(r, depth + 1);
          if (v == NULL) {
            break;
          }
          vs[i] = *v;
        }
        it->as.enum_decl.variants = vs;
      }
    }
    break;
  }
  case LANG_ITEM_TYPE:
    it->as.type_decl.type = ar_type(r, depth + 1);
    break;
  case LANG_ITEM_CONST:
  case LANG_ITEM_GLOBAL:
    it->as.const_decl.type = ar_type(r, depth + 1);
    it->as.const_decl.init = ar_expr(r, depth + 1);
    break;
  case LANG_ITEM_DROP:
    it->as.drop_decl.type = ar_type(r, depth + 1);
    it->as.drop_decl.body = ar_block(r, depth + 1);
    break;
  case LANG_ITEM_EXTERN: {
    it->as.extern_decl.extern_name = ar_opt_str(r);
    uint32_t np = ar_count(r);
    it->as.extern_decl.n_params = np;
    if (!r->err && np > 0) {
      LangParam *ps = (LangParam *)ar_alloc(r, (size_t)np * sizeof(LangParam));
      if (ps != NULL) {
        for (size_t i = 0; i < (size_t)np; i++) {
          LangParam *p = ar_param(r, depth + 1);
          if (p == NULL) {
            break;
          }
          ps[i] = *p;
        }
        it->as.extern_decl.params = ps;
      }
    }
    it->as.extern_decl.return_type = ar_type(r, depth + 1);
    break;
  }
  case LANG_ITEM_TEST: {
    it->as.test_decl.test_name = ar_opt_str(r);
    uint32_t np = ar_count(r);
    it->as.test_decl.n_params = np;
    if (!r->err && np > 0) {
      LangParam *ps = (LangParam *)ar_alloc(r, (size_t)np * sizeof(LangParam));
      if (ps != NULL) {
        for (size_t i = 0; i < (size_t)np; i++) {
          LangParam *p = ar_param(r, depth + 1);
          if (p == NULL) {
            break;
          }
          ps[i] = *p;
        }
        it->as.test_decl.params = ps;
      }
    }
    it->as.test_decl.return_type = ar_type(r, depth + 1);
    uint32_t nn = ar_count(r);
    it->as.test_decl.n_needs = nn;
    if (!r->err && nn > 0) {
      LangNamePath *ns2 =
          (LangNamePath *)ar_alloc(r, (size_t)nn * sizeof(LangNamePath));
      if (ns2 != NULL) {
        for (size_t i = 0; i < (size_t)nn; i++) {
          ar_name_path(r, &ns2[i]);
        }
        it->as.test_decl.needs = ns2;
      }
    }
    uint32_t nprov = ar_count(r);
    it->as.test_decl.n_provides = nprov;
    if (!r->err && nprov > 0) {
      LangEffectProvide *pv = (LangEffectProvide *)ar_alloc(
          r, (size_t)nprov * sizeof(LangEffectProvide));
      if (pv != NULL) {
        for (size_t i = 0; i < (size_t)nprov; i++) {
          LangEffectProvide *p = ar_provide(r);
          if (p == NULL) {
            break;
          }
          pv[i] = *p;
        }
        it->as.test_decl.provides = pv;
      }
    }
    it->as.test_decl.body = ar_block(r, depth + 1);
    break;
  }
  case LANG_ITEM_SERVICE: {
    uint32_t nm = ar_count(r);
    it->as.service_decl.n_methods = nm;
    if (!r->err && nm > 0) {
      LangItem **ms =
          (LangItem **)ar_alloc(r, (size_t)nm * sizeof(LangItem *));
      if (ms != NULL) {
        for (size_t i = 0; i < (size_t)nm; i++) {
          ms[i] = ar_item(r, depth + 1);
        }
        it->as.service_decl.methods = ms;
      }
    }
    break;
  }
  case LANG_ITEM_PROVIDER: {
    ar_name_path(r, &it->as.provider_decl.service);
    it->as.provider_decl.service_span = ar_span(r);
    uint32_t nm = ar_count(r);
    it->as.provider_decl.n_methods = nm;
    if (!r->err && nm > 0) {
      LangItem **ms =
          (LangItem **)ar_alloc(r, (size_t)nm * sizeof(LangItem *));
      if (ms != NULL) {
        for (size_t i = 0; i < (size_t)nm; i++) {
          ms[i] = ar_item(r, depth + 1);
        }
        it->as.provider_decl.methods = ms;
      }
    }
    break;
  }
  case LANG_ITEM_TRAIT:
  case LANG_ITEM_IMPL: {
    uint32_t nm = ar_count(r);
    it->as.methods.n_methods = nm;
    if (!r->err && nm > 0) {
      LangItem **ms =
          (LangItem **)ar_alloc(r, (size_t)nm * sizeof(LangItem *));
      if (ms != NULL) {
        for (size_t i = 0; i < (size_t)nm; i++) {
          ms[i] = ar_item(r, depth + 1);
        }
        it->as.methods.methods = ms;
      }
    }
    it->as.methods.for_type = ar_type(r, depth + 1);
    uint32_t nta = ar_count(r);
    it->as.methods.n_trait_args = nta;
    if (!r->err && nta > 0) {
      LangType **ta =
          (LangType **)ar_alloc(r, (size_t)nta * sizeof(LangType *));
      if (ta != NULL) {
        for (size_t i = 0; i < (size_t)nta; i++) {
          ta[i] = ar_type(r, depth + 1);
        }
        it->as.methods.trait_args = ta;
      }
    }
    uint32_t nas = ar_count(r);
    it->as.methods.n_assoc = nas;
    if (!r->err && nas > 0) {
      LangAssocType *ass =
          (LangAssocType *)ar_alloc(r, (size_t)nas * sizeof(LangAssocType));
      if (ass != NULL) {
        for (size_t i = 0; i < (size_t)nas; i++) {
          LangAssocType *a = ar_assoc_type(r, depth + 1);
          if (a == NULL) {
            break;
          }
          ass[i] = *a;
        }
        it->as.methods.assoc = ass;
      }
    }
    int flag = 0;
    if (ar_flag(r, &flag)) {
      it->as.methods.is_unchecked = flag;
    }
    it->as.methods.unchecked_reason = ar_opt_str(r);
    it->as.methods.unchecked_requires = ar_expr(r, depth + 1);
    it->as.methods.unchecked_span = ar_span(r);
    break;
  }
  }
  ar_leave(r);
  return r->err ? NULL : it;
}

/* ---- module ----------------------------------------------------------- */

int lang_ast_serialize_module(const LangModule *mod, unsigned char **out,
                              size_t *out_len) {
  if (mod == NULL || out == NULL || out_len == NULL) {
    return -1;
  }
  *out = NULL;
  *out_len = 0;
  AstWriter w;
  memset(&w, 0, sizeof(w));
  aw_bytes(&w, AST_CODEC_MAGIC, 8);
  aw_u32(&w, mod->uses_interpolation != 0 ? 1u : 0u);
  aw_u32(&w, mod->effects_prepared != 0 ? 1u : 0u);
  aw_count(&w, mod->n_imports);
  for (size_t i = 0; i < mod->n_imports; i++) {
    const LangImport *imp = &mod->imports[i];
    aw_name_path(&w, &imp->path);
    aw_span(&w, imp->span);
    aw_opt_str(&w, imp->alias);
    aw_u32(&w, imp->is_pub != 0 ? 1u : 0u);
    aw_u32(&w, imp->is_wildcard != 0 ? 1u : 0u);
    aw_u32(&w, imp->is_use != 0 ? 1u : 0u);
  }
  aw_count(&w, mod->n_items);
  for (size_t i = 0; i < mod->n_items; i++) {
    aw_item(&w, mod->items[i], 0);
  }
  if (w.oom) {
    free(w.data);
    return -1;
  }
  *out = w.data;
  *out_len = w.len;
  return 0;
}

static LangModule *ast_decode_payload(const char *path,
                                      const unsigned char *data,
                                      size_t len) {
  LangModule *mod = (LangModule *)calloc(1, sizeof(LangModule));
  if (mod == NULL) {
    return NULL;
  }
  lang_arena_init(&mod->arena);
  AstReader r;
  memset(&r, 0, sizeof(r));
  r.data = data;
  r.len = len;
  r.arena = &mod->arena;
  if (len < 8u || memcmp(data, AST_CODEC_MAGIC, 8) != 0) {
    goto fail;
  }
  r.pos = 8u;
  int fi = 0;
  if (ar_flag(&r, &fi)) {
    mod->uses_interpolation = fi;
  }
  if (ar_flag(&r, &fi)) {
    mod->effects_prepared = fi;
  }
  uint32_t ni = ar_count(&r);
  mod->n_imports = ni;
  if (!r.err && ni > 0) {
    LangImport *imps =
        (LangImport *)ar_alloc(&r, (size_t)ni * sizeof(LangImport));
    if (imps == NULL) {
      goto fail;
    }
    for (size_t i = 0; i < (size_t)ni; i++) {
      ar_name_path(&r, &imps[i].path);
      imps[i].span = ar_span(&r);
      imps[i].alias = ar_opt_str(&r);
      int f = 0;
      if (ar_flag(&r, &f)) {
        imps[i].is_pub = f;
      }
      if (ar_flag(&r, &f)) {
        imps[i].is_wildcard = f;
      }
      if (ar_flag(&r, &f)) {
        imps[i].is_use = f;
      }
      if (r.err) {
        goto fail;
      }
    }
    mod->imports = imps;
  }
  uint32_t n = ar_count(&r);
  mod->n_items = n;
  if (!r.err && n > 0) {
    LangItem **items =
        (LangItem **)ar_alloc(&r, (size_t)n * sizeof(LangItem *));
    if (items == NULL) {
      goto fail;
    }
    for (size_t i = 0; i < (size_t)n; i++) {
      items[i] = ar_item(&r, 0);
      if (items[i] == NULL) {
        goto fail;
      }
    }
    mod->items = items;
  }
  if (r.err || r.pos != r.len) {
    goto fail;
  }
  mod->path = lang_arena_strndup(&mod->arena, path, strlen(path));
  if (mod->path == NULL) {
    goto fail;
  }
  return mod;

fail:
  lang_module_free(mod);
  return NULL;
}

LangModule *lang_ast_deserialize_module(const char *path,
                                        const unsigned char *data,
                                        size_t len) {
  if (path == NULL || data == NULL) {
    return NULL;
  }
  return ast_decode_payload(path, data, len);
}
