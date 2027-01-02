#include "parser.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Parser {
  const char *path;
  const char *src;
  size_t src_len;
  const LangToken *tokens;
  size_t n_tokens;
  size_t pos;
  LangModule *module;
  LangArena *arena;
  LangDiag *diag;
  int failed;
  unsigned depth;
  LangImport *tmp_imports;
  size_t n_imports;
  size_t cap_imports;
  LangItem **tmp_items;
  size_t n_items;
  size_t cap_items;
  unsigned unchecked_depth;
  unsigned n_closures;
  struct ParserLexName *lex_names;
  size_t n_lex_names;
  size_t cap_lex_names;
  unsigned lex_depth;
  size_t capture_mark;
  int in_closure;
  unsigned generic_context;
  LangCancelFn cancel;
  void *cancel_ud;
  int cancelled;
} Parser;

typedef struct ParserLexName {
  const char *name;
  unsigned depth;
} ParserLexName;

static LangType *parse_type(Parser *p);
static LangNamePath parse_path(Parser *p);
static LangExpr *parse_expr(Parser *p);
static LangExpr *parse_postfix(Parser *p);
static LangStmt *parse_stmt(Parser *p);
static LangBlock *parse_block(Parser *p);
static LangBlock *parse_block_impl(Parser *p, LangExpr **out_requires);
static LangItem *new_item(Parser *p, LangItemKind kind, LangSpan span);
static LangItem *parse_item(Parser *p);
static LangItem *parse_fn_item(Parser *p, int is_pub, LangToken start_tok,
                               int signature_only);
static LangPattern parse_pattern(Parser *p);
static LangNamePath parse_path_after_ident(Parser *p, const LangToken *first,
                                           const char **name_out);

static LangSpan tok_span(const LangToken *tok) {
  LangSpan s;
  s.line = tok->line;
  s.column = tok->column;
  s.end_line = tok->end_line;
  s.end_column = tok->end_column;
  s.offset = tok->offset;
  s.length = tok->length;
  return s;
}

static LangSpan span_join(LangSpan a, LangSpan b) {
  LangSpan s = a;
  s.end_line = b.end_line;
  s.end_column = b.end_column;
  uint64_t aend = (uint64_t)a.offset + (uint64_t)a.length;
  uint64_t bend = (uint64_t)b.offset + (uint64_t)b.length;
  if (bend >= (uint64_t)a.offset) {
    s.offset = a.offset;
    s.length = (uint32_t)(bend - (uint64_t)a.offset);
  } else {
    (void)aend;
  }
  return s;
}

static int parser_cancelled(Parser *p) {
  if (!p->cancelled && p->cancel != NULL && p->cancel(p->cancel_ud)) {
    p->cancelled = 1;
  }
  return p->cancelled;
}

static const LangToken *peek_at(Parser *p, size_t off) {
  size_t idx = p->pos + off;
  if (idx >= p->n_tokens) {
    idx = p->n_tokens > 0 ? p->n_tokens - 1 : 0;
  }
  return &p->tokens[idx];
}

static const LangToken *peek(Parser *p) { return peek_at(p, 0); }

static const LangToken *advance(Parser *p) {
  const LangToken *tok = peek(p);
  if (p->pos + 1 < p->n_tokens) {
    p->pos++;
  }
  return tok;
}

static int check(Parser *p, LangTokenKind kind) {
  return peek(p)->kind == kind;
}

static int match(Parser *p, LangTokenKind kind) {
  if (check(p, kind)) {
    advance(p);
    return 1;
  }
  return 0;
}

static int tok_is_ident(const Parser *p, const LangToken *tok,
                        const char *text) {
  if (tok->kind != LANG_TOK_IDENT) {
    return 0;
  }
  size_t n = strlen(text);
  if ((size_t)tok->length != n) {
    return 0;
  }
  if ((size_t)tok->offset + n > p->src_len) {
    return 0;
  }
  return memcmp(p->src + tok->offset, text, n) == 0;
}

static int match_contextual(Parser *p, const char *text) {
  if (tok_is_ident(p, peek(p), text)) {
    advance(p);
    return 1;
  }
  return 0;
}

static void parse_error_at(Parser *p, const LangToken *tok, const char *code,
                           const char *fmt, ...) {
  if (p->failed) {
    return;
  }
  p->failed = 1;
  char buf[LANG_DIAG_MAX_MESSAGE];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) {
    buf[0] = '\0';
  } else if ((size_t)n >= sizeof(buf)) {
    buf[sizeof(buf) - 1u] = '\0';
  }
  (void)lang_diag_set(p->diag, code, p->path, tok_span(tok), "%s", buf);
}

static void parse_oom(Parser *p) {
  if (!p->failed) {
    parse_error_at(p, peek(p), "E0001", "out of memory");
  }
}

static int depth_push(Parser *p, const LangToken *tok) {
  if (p->failed) {
    return 0;
  }
  p->depth++;
  if (p->depth > LANG_MAX_NESTING_DEPTH) {
    p->depth--;
    parse_error_at(p, tok, "E0001",
                   "nesting depth exceeds limit (%u)",
                   (unsigned)LANG_MAX_NESTING_DEPTH);
    return 0;
  }
  return 1;
}

static void depth_pop(Parser *p) {
  if (p->depth > 0) {
    p->depth--;
  }
}

static void *p_alloc(Parser *p, size_t size) {
  if (p->failed) {
    return NULL;
  }
  void *ptr = lang_arena_alloc(p->arena, size);
  if (ptr == NULL) {
    parse_oom(p);
  }
  return ptr;
}

static void *p_copy_array(Parser *p, const void *src, size_t count,
                          size_t elem_size) {
  if (count == 0) {
    return NULL;
  }
  if (elem_size != 0 && count > SIZE_MAX / elem_size) {
    parse_oom(p);
    return NULL;
  }
  void *dst = p_alloc(p, count * elem_size);
  if (dst == NULL) {
    return NULL;
  }
  if (src != NULL) {
    memcpy(dst, src, count * elem_size);
  }
  return dst;
}

static void *p_grow(Parser *p, void *arr, size_t *cap, size_t elem_size,
                    size_t need) {
  if (*cap >= need) {
    return arr;
  }
  size_t nc = *cap == 0 ? 8 : *cap;
  while (nc < need) {
    if (nc > SIZE_MAX / 2u) {
      parse_oom(p);
      return NULL;
    }
    nc *= 2u;
  }
  if (elem_size != 0 && nc > SIZE_MAX / elem_size) {
    parse_oom(p);
    return NULL;
  }
  void *grown = realloc(arr, nc * elem_size);
  if (grown == NULL) {
    parse_oom(p);
    return NULL;
  }
  *cap = nc;
  return grown;
}

static void p_lex_enter(Parser *p) { p->lex_depth++; }

static void p_lex_leave(Parser *p) {
  while (p->n_lex_names > 0 &&
         p->lex_names[p->n_lex_names - 1u].depth >= p->lex_depth) {
    p->n_lex_names--;
  }
  if (p->lex_depth > 0) {
    p->lex_depth--;
  }
}

static void p_lex_push(Parser *p, const char *name) {
  if (p == NULL || name == NULL || p->failed) {
    return;
  }
  ParserLexName *grown = (ParserLexName *)p_grow(
      p, p->lex_names, &p->cap_lex_names, sizeof(*p->lex_names),
      p->n_lex_names + 1u);
  if (grown == NULL) {
    return;
  }
  p->lex_names = grown;
  p->lex_names[p->n_lex_names].name = name;
  p->lex_names[p->n_lex_names].depth = p->lex_depth;
  p->n_lex_names++;
}

static void p_lex_push_pattern(Parser *p, const LangPattern *pat) {
  if (p == NULL || pat == NULL) {
    return;
  }
  if (pat->kind == LANG_PAT_IDENT && pat->name != NULL) {
    p_lex_push(p, pat->name);
  }
  for (size_t i = 0; i < pat->n_subpatterns; i++) {
    p_lex_push_pattern(p, &pat->subpatterns[i]);
  }
}

/* Reject closure references to any active local binding outside the closure
 * boundary. The parser tracks lexical names so captures are rejected even if
 * a module item with the same name exists. */
static int p_lex_is_captured(const Parser *p, const char *name) {
  if (p == NULL || !p->in_closure || name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < p->capture_mark && i < p->n_lex_names; i++) {
    if (p->lex_names[i].name != NULL &&
        strcmp(p->lex_names[i].name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static const char *copy_token_text(Parser *p, const LangToken *tok) {
  if (p->failed) {
    return NULL;
  }
  if ((size_t)tok->offset + (size_t)tok->length > p->src_len) {
    parse_error_at(p, tok, "E0001", "invalid token span");
    return NULL;
  }
  char *s = lang_arena_strndup(p->arena, p->src + tok->offset,
                               (size_t)tok->length);
  if (s == NULL) {
    parse_oom(p);
  }
  return s;
}

static const char *expect_ident(Parser *p, const char *what) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *tok = peek(p);
  if (tok->kind != LANG_TOK_IDENT) {
    parse_error_at(p, tok, "E0001", "expected %s, found %s", what,
                   lang_token_kind_name(tok->kind));
    return NULL;
  }
  advance(p);
  return copy_token_text(p, tok);
}

static const LangToken *expect_tok(Parser *p, LangTokenKind kind,
                                   const char *what) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *tok = peek(p);
  if (tok->kind != kind) {
    parse_error_at(p, tok, "E0001", "expected %s, found %s", what,
                   lang_token_kind_name(tok->kind));
    return NULL;
  }
  advance(p);
  return tok;
}

static LangType *new_type(Parser *p, LangTypeKind kind, LangSpan span) {
  LangType *t = (LangType *)p_alloc(p, sizeof(LangType));
  if (t == NULL) {
    return NULL;
  }
  t->kind = kind;
  t->span = span;
  t->array_len = -1;
  return t;
}

static LangExpr *new_expr(Parser *p, LangExprKind kind, LangSpan span) {
  LangExpr *e = (LangExpr *)p_alloc(p, sizeof(LangExpr));
  if (e == NULL) {
    return NULL;
  }
  e->kind = kind;
  e->span = span;
  return e;
}

static LangStmt *new_stmt(Parser *p, LangStmtKind kind, LangSpan span) {
  LangStmt *s = (LangStmt *)p_alloc(p, sizeof(LangStmt));
  if (s == NULL) {
    return NULL;
  }
  s->kind = kind;
  s->span = span;
  return s;
}

/* ---- names and paths -------------------------------------------------- */

/* Parse the remainder of a path after the first IDENT token (which may be
 * NULL to parse the first segment too). Returns the path and, when requested,
 * a copy of the first segment's text. */
static LangNamePath parse_path_after_ident(Parser *p, const LangToken *first,
                                           const char **name_out) {
  LangNamePath path;
  memset(&path, 0, sizeof(path));
  const char **parts = NULL;
  size_t count = 0;
  size_t cap = 0;
  if (p->failed) {
    return path;
  }
  const LangToken *tok = first;
  LangSpan start_span;
  memset(&start_span, 0, sizeof(start_span));
  if (tok == NULL) {
    tok = peek(p);
    if (tok->kind != LANG_TOK_IDENT) {
      parse_error_at(p, tok, "E0001", "expected identifier, found %s",
                     lang_token_kind_name(tok->kind));
      return path;
    }
    advance(p);
  }
  start_span = tok_span(tok);
  const char *first_copy = copy_token_text(p, tok);
  if (first_copy == NULL) {
    return path;
  }
  if (name_out != NULL) {
    *name_out = first_copy;
  }
  const char **grown =
      (const char **)p_grow(p, parts, &cap, sizeof(*parts), count + 1u);
  if (grown == NULL) {
    free(parts);
    return path;
  }
  parts = grown;
  parts[count++] = first_copy;
  LangSpan end_span = start_span;
  while (check(p, LANG_TOK_COLONCOLON)) {
    const LangToken *sep = advance(p);
    (void)sep;
    const LangToken *seg = peek(p);
    if (seg->kind != LANG_TOK_IDENT) {
      parse_error_at(p, seg, "E0001", "expected identifier after '::', found %s",
                     lang_token_kind_name(seg->kind));
      free(parts);
      return path;
    }
    advance(p);
    const char *seg_copy = copy_token_text(p, seg);
    if (seg_copy == NULL) {
      free(parts);
      return path;
    }
    grown = (const char **)p_grow(p, parts, &cap, sizeof(*parts), count + 1u);
    if (grown == NULL) {
      free(parts);
      return path;
    }
    parts = grown;
    parts[count++] = seg_copy;
    end_span = tok_span(seg);
  }
  path.parts = (const char **)p_copy_array(p, parts, count, sizeof(*parts));
  free(parts);
  if (path.parts == NULL) {
    return path;
  }
  path.count = count;
  path.span = span_join(start_span, end_span);
  return path;
}

static LangNamePath parse_path(Parser *p) {
  LangNamePath empty;
  memset(&empty, 0, sizeof(empty));
  if (p->failed) {
    return empty;
  }
  return parse_path_after_ident(p, NULL, NULL);
}

/* ---- types ------------------------------------------------------------ */

static LangType *parse_type(Parser *p) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *start_tok = peek(p);
  if (!depth_push(p, start_tok)) {
    return NULL;
  }
  LangSpan start_span = tok_span(start_tok);
  int is_linear = 0;
  int is_copy = 0;
  int saw_marker = 0;
  for (;;) {
    if (match(p, LANG_TOK_KW_LINEAR)) {
      is_linear = 1;
      saw_marker = 1;
      continue;
    }
    if (match(p, LANG_TOK_KW_COPY)) {
      is_copy = 1;
      saw_marker = 1;
      continue;
    }
    break;
  }
  int is_view = 0;
  int view_mut = 0;
  if (match(p, LANG_TOK_KW_VIEW)) {
    is_view = 1;
    if (match(p, LANG_TOK_KW_MUT)) {
      view_mut = 1;
    }
  }
  LangType *cur = NULL;
  const LangToken *tok = peek(p);
  if (tok->kind == LANG_TOK_LPAREN) {
    const LangToken *lp = advance(p);
    if (check(p, LANG_TOK_RPAREN)) {
      parse_error_at(p, peek(p), "E0001",
                     "empty tuple type is not supported");
      depth_pop(p);
      return NULL;
    }
    LangType **elems = NULL;
    size_t n = 0;
    size_t cap = 0;
    for (;;) {
      LangType *el = parse_type(p);
      if (el == NULL) {
        free(elems);
        depth_pop(p);
        return NULL;
      }
      LangType **grown = (LangType **)p_grow(p, elems, &cap,
                                             sizeof(*elems), n + 1u);
      if (grown == NULL) {
        free(elems);
        depth_pop(p);
        return NULL;
      }
      elems = grown;
      elems[n++] = el;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, LANG_TOK_RPAREN)) {
          break;
        }
        continue;
      }
      break;
    }
    const LangToken *rp = expect_tok(p, LANG_TOK_RPAREN, "')'");
    if (rp == NULL) {
      free(elems);
      depth_pop(p);
      return NULL;
    }
    if (n == 1) {
      if (is_view) {
        parse_error_at(p, lp, "E0001",
                       "view marker cannot be applied to a parenthesized "
                       "type; use view T[] for slices");
        free(elems);
        depth_pop(p);
        return NULL;
      }
      cur = elems[0];
    } else {
      char tname[64];
      lang_tuple_type_name(n, tname, sizeof(tname));
      cur = new_type(p, LANG_TYPE_NAMED, span_join(tok_span(lp), tok_span(rp)));
      if (cur == NULL) {
        free(elems);
        depth_pop(p);
        return NULL;
      }
      const char **parts = (const char **)p_alloc(p, sizeof(const char *));
      char *copied = lang_arena_strndup(p->arena, tname, strlen(tname));
      if (parts == NULL || copied == NULL) {
        free(elems);
        depth_pop(p);
        return NULL;
      }
      parts[0] = copied;
      cur->path.parts = parts;
      cur->path.count = 1;
      cur->path.span = cur->span;
      cur->generic_args =
          (LangType **)p_copy_array(p, elems, n, sizeof(*elems));
      if (cur->generic_args == NULL) {
        free(elems);
        depth_pop(p);
        return NULL;
      }
      cur->n_generic_args = n;
      cur->is_view = is_view;
      cur->view_mut = view_mut;
    }
    free(elems);
  } else if (is_view && tok->kind == LANG_TOK_LBRACKET) {
    /* view [T] and view mut [T]: unsized slice view. */
    advance(p);
    LangType *elem = parse_type(p);
    if (elem == NULL) {
      depth_pop(p);
      return NULL;
    }
    const LangToken *rb = expect_tok(p, LANG_TOK_RBRACKET, "']'");
    if (rb == NULL) {
      depth_pop(p);
      return NULL;
    }
    cur = new_type(p, LANG_TYPE_ARRAY, span_join(start_span, tok_span(rb)));
    if (cur == NULL) {
      depth_pop(p);
      return NULL;
    }
    cur->elem = elem;
    cur->array_len = -1;
    cur->is_view = 1;
    cur->view_mut = view_mut;
  } else if (tok->kind == LANG_TOK_KW_FN) {
    advance(p);
    const LangToken *lp = expect_tok(p, LANG_TOK_LPAREN, "'('");
    if (lp == NULL) {
      depth_pop(p);
      return NULL;
    }
    LangType **ptypes = NULL;
    size_t np = 0;
    size_t cap = 0;
    if (!check(p, LANG_TOK_RPAREN)) {
      for (;;) {
        if (check(p, LANG_TOK_DOTDOT) ||
            (check(p, LANG_TOK_DOT) && peek_at(p, 1)->kind == LANG_TOK_DOT &&
             peek_at(p, 2)->kind == LANG_TOK_DOT)) {
          parse_error_at(p, peek(p), "E0001",
                         "variadic function types are not supported");
          free(ptypes);
          depth_pop(p);
          return NULL;
        }
        LangType *pt = parse_type(p);
        if (pt == NULL) {
          free(ptypes);
          depth_pop(p);
          return NULL;
        }
        LangType **grown = (LangType **)p_grow(p, ptypes, &cap,
                                               sizeof(*ptypes), np + 1u);
        if (grown == NULL) {
          free(ptypes);
          depth_pop(p);
          return NULL;
        }
        ptypes = grown;
        ptypes[np++] = pt;
        if (match(p, LANG_TOK_COMMA)) {
          if (check(p, LANG_TOK_RPAREN)) {
            break;
          }
          continue;
        }
        break;
      }
    }
    const LangToken *rp = expect_tok(p, LANG_TOK_RPAREN, "')'");
    if (rp == NULL) {
      free(ptypes);
      depth_pop(p);
      return NULL;
    }
    LangType *ret = NULL;
    LangSpan end_span = tok_span(rp);
    if (match(p, LANG_TOK_ARROW)) {
      ret = parse_type(p);
      if (ret == NULL) {
        free(ptypes);
        depth_pop(p);
        return NULL;
      }
      end_span = ret->span;
    }
    cur = new_type(p, LANG_TYPE_FN, span_join(start_span, end_span));
    if (cur == NULL) {
      free(ptypes);
      depth_pop(p);
      return NULL;
    }
    if (np > 0) {
      cur->param_types =
          (LangType **)p_copy_array(p, ptypes, np, sizeof(*ptypes));
      if (cur->param_types == NULL) {
        free(ptypes);
        depth_pop(p);
        return NULL;
      }
    }
    free(ptypes);
    cur->n_param_types = np;
    cur->return_type = ret;
    cur->is_view = is_view;
    cur->view_mut = view_mut;
  } else if (tok->kind == LANG_TOK_IDENT) {
    if (tok_is_ident(p, tok, "dyn") &&
        peek_at(p, 1)->kind == LANG_TOK_IDENT) {
      advance(p); /* dyn */
      if (tok_is_ident(p, peek(p), "dyn")) {
        parse_error_at(p, tok, "E0200",
                       "expected trait name after 'dyn'");
        depth_pop(p);
        return NULL;
      }
      LangNamePath tpath = parse_path(p);
      if (p->failed) {
        depth_pop(p);
        return NULL;
      }
      cur = new_type(p, LANG_TYPE_NAMED,
                     span_join(tok_span(tok), tpath.span));
      if (cur == NULL) {
        depth_pop(p);
        return NULL;
      }
      cur->path = tpath;
      cur->is_dyn = 1;
      cur->is_view = is_view;
      cur->view_mut = view_mut;
      /* Optional generic arguments and/or associated-type bindings:
       * `dyn Trait[T, Item = U]`. Distinguish from array suffixes `dyn T[N]`
       * / `dyn T[]` by checking the token after `[`. */
      if (check(p, LANG_TOK_LBRACKET) &&
          peek_at(p, 1)->kind != LANG_TOK_INT &&
          peek_at(p, 1)->kind != LANG_TOK_RBRACKET) {
        advance(p); /* '[' */
        LangType **gargs = NULL;
        size_t ng = 0;
        size_t capg = 0;
        LangAssocType *abinds = NULL;
        size_t na = 0;
        size_t capa = 0;
        while (!p->failed && !check(p, LANG_TOK_RBRACKET) &&
               !check(p, LANG_TOK_EOF)) {
          if (peek(p)->kind == LANG_TOK_IDENT &&
              peek_at(p, 1)->kind == LANG_TOK_EQ) {
            const LangToken *an_tok = advance(p);
            const char *an = copy_token_text(p, an_tok);
            advance(p); /* '=' */
            LangType *at = parse_type(p);
            if (p->failed || an == NULL || at == NULL) {
              free(gargs);
              free(abinds);
              depth_pop(p);
              return NULL;
            }
            if (na == capa) {
              size_t nc = capa == 0 ? 4u : capa * 2u;
              LangAssocType *gr = (LangAssocType *)realloc(
                  abinds, nc * sizeof(LangAssocType));
              if (gr == NULL) {
                free(gargs);
                free(abinds);
                parse_oom(p);
                depth_pop(p);
                return NULL;
              }
              abinds = gr;
              capa = nc;
            }
            abinds[na].name = an;
            abinds[na].span = span_join(tok_span(an_tok), at->span);
            abinds[na].type = at;
            na++;
          } else {
            LangType *ga = parse_type(p);
            if (p->failed || ga == NULL) {
              free(gargs);
              free(abinds);
              depth_pop(p);
              return NULL;
            }
            if (ng == capg) {
              size_t nc = capg == 0 ? 4u : capg * 2u;
              LangType **gr =
                  (LangType **)realloc(gargs, nc * sizeof(LangType *));
              if (gr == NULL) {
                free(gargs);
                free(abinds);
                parse_oom(p);
                depth_pop(p);
                return NULL;
              }
              gargs = gr;
              capg = nc;
            }
            gargs[ng++] = ga;
          }
          if (!match(p, LANG_TOK_COMMA)) {
            break;
          }
        }
        const LangToken *rb = expect_tok(p, LANG_TOK_RBRACKET, "']'");
        if (p->failed || rb == NULL) {
          free(gargs);
          free(abinds);
          depth_pop(p);
          return NULL;
        }
        cur->span = span_join(cur->span, tok_span(rb));
        if (ng > 0) {
          LangType **ag = (LangType **)lang_arena_alloc(
              p->arena, sizeof(LangType *) * ng);
          if (ag == NULL) {
            free(gargs);
            free(abinds);
            parse_oom(p);
            depth_pop(p);
            return NULL;
          }
          memcpy(ag, gargs, sizeof(LangType *) * ng);
          cur->generic_args = ag;
          cur->n_generic_args = ng;
        }
        if (na > 0) {
          LangAssocType *aa = (LangAssocType *)lang_arena_alloc(
              p->arena, sizeof(LangAssocType) * na);
          if (aa == NULL) {
            free(gargs);
            free(abinds);
            parse_oom(p);
            depth_pop(p);
            return NULL;
          }
          memcpy(aa, abinds, sizeof(LangAssocType) * na);
          cur->assoc_bindings = aa;
          cur->n_assoc_bindings = na;
        }
        free(gargs);
        free(abinds);
      }
      /* Optional associated-type projection on a trait object:
       * `dyn Getter[Item = i32]::Item`. */
      if (!p->failed && match(p, LANG_TOK_COLONCOLON)) {
        const LangToken *pn =
            expect_tok(p, LANG_TOK_IDENT, "associated type name");
        if (p->failed || pn == NULL) {
          depth_pop(p);
          return NULL;
        }
        cur->dyn_proj_assoc = copy_token_text(p, pn);
        cur->span = span_join(cur->span, tok_span(pn));
      }
    } else {
    const char *first_name = NULL;
    LangNamePath path = parse_path_after_ident(p, NULL, &first_name);
    (void)first_name;
    if (p->failed) {
      depth_pop(p);
      return NULL;
    }
    LangTypeKind bk;
    if (path.count == 1 && path.parts != NULL &&
        lang_builtin_type_kind(path.parts[0], &bk)) {
      cur = new_type(p, bk, path.span);
      if (cur == NULL) {
        depth_pop(p);
        return NULL;
      }
    } else {
      cur = new_type(p, LANG_TYPE_NAMED, path.span);
      if (cur == NULL) {
        depth_pop(p);
        return NULL;
      }
      cur->path = path;
    }
      cur->is_view = is_view;
      cur->view_mut = view_mut;
    }
  } else {
    parse_error_at(p, tok, "E0001", "expected type, found %s",
                   lang_token_kind_name(tok->kind));
    depth_pop(p);
    return NULL;
  }
  if (cur == NULL) {
    depth_pop(p);
    return NULL;
  }

  /* Suffixes: T[N], T[], T[Type, ...] (generic arguments on a named base). */
  while (!p->failed && check(p, LANG_TOK_LBRACKET)) {
    const LangToken *lb = advance(p);
    if (check(p, LANG_TOK_RBRACKET)) {
      const LangToken *rb = advance(p);
      LangType *arr = new_type(p, LANG_TYPE_ARRAY, cur->span);
      if (arr == NULL) {
        depth_pop(p);
        return NULL;
      }
      arr->elem = cur;
      arr->array_len = -1;
      arr->span = span_join(start_span, tok_span(rb));
      cur = arr;
      continue;
    }
    (void)lb;
    if (check(p, LANG_TOK_INT)) {
      const LangToken *len_tok = advance(p);
      const LangToken *rb = expect_tok(p, LANG_TOK_RBRACKET, "']'");
      if (rb == NULL) {
        depth_pop(p);
        return NULL;
      }
      if (len_tok->int_value > (uint64_t)INT64_MAX) {
        parse_error_at(p, len_tok, "E0001", "array length out of range");
        depth_pop(p);
        return NULL;
      }
      LangType *arr = new_type(p, LANG_TYPE_ARRAY, cur->span);
      if (arr == NULL) {
        depth_pop(p);
        return NULL;
      }
      arr->elem = cur;
      arr->array_len = (int64_t)len_tok->int_value;
      arr->span = span_join(start_span, tok_span(rb));
      cur = arr;
      continue;
    }
    if (cur->kind == LANG_TYPE_NAMED &&
        lang_tuple_type_arity(cur) == 0) {
      LangType **targs = NULL;
      size_t nt = 0;
      size_t cap = 0;
      for (;;) {
        LangType *at = parse_type(p);
        if (at == NULL) {
          free(targs);
          depth_pop(p);
          return NULL;
        }
        LangType **grown = (LangType **)p_grow(p, targs, &cap, sizeof(*targs),
                                               nt + 1u);
        if (grown == NULL) {
          free(targs);
          depth_pop(p);
          return NULL;
        }
        targs = grown;
        targs[nt++] = at;
        if (match(p, LANG_TOK_COMMA)) {
          if (check(p, LANG_TOK_RBRACKET)) {
            break;
          }
          continue;
        }
        break;
      }
      const LangToken *rb = expect_tok(p, LANG_TOK_RBRACKET, "']'");
      if (rb == NULL) {
        free(targs);
        depth_pop(p);
        return NULL;
      }
      cur->generic_args =
          (LangType **)p_copy_array(p, targs, nt, sizeof(*targs));
      if (cur->generic_args == NULL) {
        free(targs);
        depth_pop(p);
        return NULL;
      }
      free(targs);
      cur->n_generic_args = nt;
      cur->span = span_join(start_span, tok_span(rb));
      continue;
    }
    parse_error_at(p, peek(p), "E0001", "invalid type suffix");
    depth_pop(p);
    return NULL;
  }
  if (saw_marker) {
    if (is_linear) {
      cur->is_linear = 1;
    }
    if (is_copy) {
      cur->is_copy = 1;
    }
    cur->span = span_join(start_span, cur->span);
  }
  depth_pop(p);
  return cur;
}

/* ---- string literal decoding ----------------------------------------- */

static uint32_t parse_hex_digit(unsigned char c) {
  if (c >= '0' && c <= '9') {
    return (uint32_t)(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return (uint32_t)(c - 'a') + 10u;
  }
  return (uint32_t)(c - 'A') + 10u;
}

static const char *decode_string_range(Parser *p, size_t i, size_t close,
                                       int interp, size_t *out_len);

static const char *decode_string_token(Parser *p, const LangToken *tok,
                                       size_t *out_len) {
  *out_len = 0;
  if (p->failed) {
    return NULL;
  }
  size_t start = (size_t)tok->offset;
  size_t end = start + (size_t)tok->length;
  if (start >= end || end > p->src_len) {
    parse_error_at(p, tok, "E0001", "invalid string token");
    return NULL;
  }
  size_t i = start;
  if (p->src[i] == 'b') {
    i++;
  }
  if (tok->is_interpolated) {
    parse_error_at(p, tok, "E0001",
                   "interpolated string is only allowed as an expression");
    return NULL;
  }
  if (i >= end || p->src[i] != '"') {
    parse_error_at(p, tok, "E0001", "invalid string token");
    return NULL;
  }
  i++;
  size_t close = end;
  if (close > i && p->src[close - 1u] == '"') {
    close--;
  }
  return decode_string_range(p, i, close, 0, out_len);
}

/* Decode the escapes of src[i, close). With `interp`, doubled braces also
 * collapse to one (the range must not contain a hole). */
static const char *decode_string_range(Parser *p, size_t i, size_t close,
                                       int interp, size_t *out_len) {
  *out_len = 0;
  char *buf = (char *)p_alloc(p, close - i + 1u);
  if (buf == NULL) {
    return NULL;
  }
  size_t n = 0;
  while (i < close) {
    unsigned char c = (unsigned char)p->src[i];
    if (interp && (c == '{' || c == '}')) {
      buf[n++] = (char)c;
      i += 2u;
      continue;
    }
    if (c != '\\') {
      buf[n++] = (char)c;
      i++;
      continue;
    }
    i++;
    if (i >= close) {
      break;
    }
    unsigned char e = (unsigned char)p->src[i++];
    switch (e) {
      case '\\':
        buf[n++] = '\\';
        break;
      case '"':
        buf[n++] = '"';
        break;
      case 'n':
        buf[n++] = '\n';
        break;
      case 'r':
        buf[n++] = '\r';
        break;
      case 't':
        buf[n++] = '\t';
        break;
      case '0':
        buf[n++] = '\0';
        break;
      case 'x': {
        if (i + 1u >= close) {
          break;
        }
        uint32_t hi = parse_hex_digit((unsigned char)p->src[i]);
        uint32_t lo = parse_hex_digit((unsigned char)p->src[i + 1u]);
        buf[n++] = (char)((hi << 4) | lo);
        i += 2u;
        break;
      }
      case 'u': {
        if (i >= close || p->src[i] != '{') {
          break;
        }
        i++;
        uint32_t cp = 0;
        while (i < close && p->src[i] != '}') {
          cp = cp * 16u + parse_hex_digit((unsigned char)p->src[i]);
          i++;
        }
        if (i < close) {
          i++;
        }
        if (cp < 0x80u) {
          buf[n++] = (char)cp;
        } else if (cp < 0x800u) {
          buf[n++] = (char)(0xC0u | (cp >> 6));
          buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
          buf[n++] = (char)(0xE0u | (cp >> 12));
          buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
          buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
          buf[n++] = (char)(0xF0u | (cp >> 18));
          buf[n++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
          buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
          buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        }
        break;
      }
      default:
        buf[n++] = (char)e;
        break;
    }
  }
  buf[n] = '\0';
  *out_len = n;
  return buf;
}

/* ---- generics --------------------------------------------------------- */

/* Parse an optional `[Type, ...]` argument list (trait bounds, impl trait
 * names). Leaves the parser untouched when no '[' follows. */
static LangType **parse_type_arg_list(Parser *p, size_t *out_n) {
  *out_n = 0;
  if (p->failed || !check(p, LANG_TOK_LBRACKET)) {
    return NULL;
  }
  advance(p);
  LangType **args = NULL;
  size_t n = 0;
  size_t cap = 0;
  if (!check(p, LANG_TOK_RBRACKET)) {
    for (;;) {
      LangType *t = parse_type(p);
      if (t == NULL) {
        free(args);
        return NULL;
      }
      LangType **grown = (LangType **)p_grow(p, args, &cap, sizeof(*args),
                                             n + 1u);
      if (grown == NULL) {
        free(args);
        return NULL;
      }
      args = grown;
      args[n++] = t;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, LANG_TOK_RBRACKET)) {
          break;
        }
        continue;
      }
      break;
    }
  }
  if (expect_tok(p, LANG_TOK_RBRACKET, "']'") == NULL) {
    free(args);
    return NULL;
  }
  if (n == 0) {
    free(args);
    *out_n = 0;
    return NULL;
  }
  LangType **stored = (LangType **)p_copy_array(p, args, n, sizeof(*args));
  free(args);
  if (stored == NULL) {
    return NULL;
  }
  *out_n = n;
  return stored;
}

static LangGenericParam *parse_generics(Parser *p, size_t *out_count) {
  *out_count = 0;
  if (p->failed || !check(p, LANG_TOK_LBRACKET)) {
    return NULL;
  }
  advance(p);
  if (check(p, LANG_TOK_RBRACKET)) {
    parse_error_at(p, peek(p), "E0001", "expected generic parameter");
    return NULL;
  }
  LangGenericParam *params = NULL;
  size_t count = 0;
  size_t cap = 0;
  for (;;) {
    const LangToken *name_tok = peek(p);
    const char *name = expect_ident(p, "generic parameter name");
    if (name == NULL) {
      free(params);
      return NULL;
    }
    LangGenericParam gp;
    memset(&gp, 0, sizeof(gp));
    gp.name = name;
    gp.span = tok_span(name_tok);
    LangBound *bounds = NULL;
    size_t nb = 0;
    size_t capb = 0;
    if (match(p, LANG_TOK_COLON)) {
      for (;;) {
        LangNamePath bp = parse_path(p);
        if (p->failed) {
          free(bounds);
          free(params);
          return NULL;
        }
        size_t b_arg_n = 0;
        LangType **b_args = parse_type_arg_list(p, &b_arg_n);
        if (p->failed) {
          free(bounds);
          free(params);
          return NULL;
        }
        LangBound *grown = (LangBound *)p_grow(p, bounds, &capb,
                                               sizeof(*bounds), nb + 1u);
        if (grown == NULL) {
          free(bounds);
          free(params);
          return NULL;
        }
        bounds = grown;
        memset(&bounds[nb], 0, sizeof(bounds[nb]));
        bounds[nb].path = bp;
        bounds[nb].span = bp.span;
        bounds[nb].type_args = b_args;
        bounds[nb].n_type_args = b_arg_n;
        nb++;
        if (!match(p, LANG_TOK_PLUS)) {
          break;
        }
      }
    }
    if (nb > 0) {
      gp.bounds = (LangBound *)p_copy_array(p, bounds, nb, sizeof(*bounds));
      if (gp.bounds == NULL) {
        free(bounds);
        free(params);
        return NULL;
      }
    }
    free(bounds);
    gp.n_bounds = nb;
    LangGenericParam *grown =
        (LangGenericParam *)p_grow(p, params, &cap, sizeof(*params),
                                   count + 1u);
    if (grown == NULL) {
      free(params);
      return NULL;
    }
    params = grown;
    params[count++] = gp;
    if (match(p, LANG_TOK_COMMA)) {
      if (check(p, LANG_TOK_RBRACKET)) {
        break;
      }
      continue;
    }
    break;
  }
  if (expect_tok(p, LANG_TOK_RBRACKET, "']'") == NULL) {
    free(params);
    return NULL;
  }
  LangGenericParam *stored =
      (LangGenericParam *)p_copy_array(p, params, count, sizeof(*params));
  free(params);
  if (stored == NULL) {
    return NULL;
  }
  *out_count = count;
  return stored;
}

static LangParam *parse_params_close(Parser *p, size_t *out_count,
                                     LangTokenKind close,
                                     const char *close_name) {
  *out_count = 0;
  if (p->failed) {
    return NULL;
  }
  LangParam *params = NULL;
  size_t count = 0;
  size_t cap = 0;
  if (!check(p, close)) {
    for (;;) {
      const LangToken *ptok = peek(p);
      if (ptok->kind == LANG_TOK_DOTDOT ||
          (ptok->kind == LANG_TOK_DOT &&
           peek_at(p, 1)->kind == LANG_TOK_DOT &&
           peek_at(p, 2)->kind == LANG_TOK_DOT)) {
        parse_error_at(p, ptok, "E0001",
                       "variadic parameters are not supported");
        free(params);
        return NULL;
      }
      int is_mut = 0;
      int is_move = 0;
      if (match(p, LANG_TOK_KW_MUT)) {
        is_mut = 1;
      } else if (match(p, LANG_TOK_KW_MOVE)) {
        is_move = 1;
      }
      const LangToken *name_tok = peek(p);
      if (name_tok->kind != LANG_TOK_IDENT) {
        parse_error_at(p, name_tok, "E0001",
                       "expected parameter name or %s, found %s", close_name,
                       lang_token_kind_name(name_tok->kind));
        free(params);
        return NULL;
      }
      const char *name = expect_ident(p, "parameter name");
      if (name == NULL) {
        free(params);
        return NULL;
      }
      if (expect_tok(p, LANG_TOK_COLON, "':'") == NULL) {
        free(params);
        return NULL;
      }
      LangType *type = parse_type(p);
      if (type == NULL) {
        free(params);
        return NULL;
      }
      LangParam param;
      memset(&param, 0, sizeof(param));
      param.name = name;
      param.span = span_join(tok_span(ptok), type->span);
      param.is_mut = is_mut;
      param.is_move = is_move;
      param.type = type;
      LangParam *grown =
          (LangParam *)p_grow(p, params, &cap, sizeof(*params), count + 1u);
      if (grown == NULL) {
        free(params);
        return NULL;
      }
      params = grown;
      params[count++] = param;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, close)) {
          break;
        }
        continue;
      }
      break;
    }
  }
  LangParam *stored =
      (LangParam *)p_copy_array(p, params, count, sizeof(*params));
  free(params);
  if (count > 0 && stored == NULL) {
    return NULL;
  }
  *out_count = count;
  return stored;
}

static LangParam *parse_params(Parser *p, size_t *out_count) {
  return parse_params_close(p, out_count, LANG_TOK_RPAREN, "')'");
}

/* ---- expressions ------------------------------------------------------ */

static int tok_is_name_expr(const LangExpr *e) {
  return e != NULL && (e->kind == LANG_EXPR_IDENT || e->kind == LANG_EXPR_PATH);
}

static int token_is_builtin_type_name(Parser *p, const LangToken *tok) {
  if (tok == NULL || tok->kind != LANG_TOK_IDENT) {
    return 0;
  }
  size_t len = (size_t)tok->length;
  if (len == 0 || len >= 64u ||
      (size_t)tok->offset + len > p->src_len) {
    return 0;
  }
  char name[64];
  memcpy(name, p->src + tok->offset, len);
  name[len] = '\0';
  LangTypeKind kind;
  return lang_builtin_type_kind(name, &kind);
}

static int looks_like_type_args(Parser *p) {
  /* At '['. Return 1 when this is IDENT/PATH followed by '[' type, ... ']'
   * and then '(': the explicit type-argument call form f[i64](...).
   * Indexing an array of function values before a call, `arr[i](x)`, is
   * otherwise ambiguous with generic-call syntax.  A bracket list is only
   * treated as type arguments when its first token can start a type; a bare
   * lowercase identifier (unless it is a builtin type name) is an index. */
  if (!check(p, LANG_TOK_LBRACKET)) {
    return 0;
  }
  size_t i = p->pos + 1u;
  if (i >= p->n_tokens) {
    return 0;
  }
  if (p->tokens[i].kind == LANG_TOK_RBRACKET) {
    return 0;
  }
  const LangToken *first = &p->tokens[i];
  switch (first->kind) {
    case LANG_TOK_IDENT: {
      if (!token_is_builtin_type_name(p, first)) {
        unsigned char c0 = (unsigned char)p->src[first->offset];
        if (c0 >= 'a' && c0 <= 'z') {
          LangTokenKind next =
              i + 1u < p->n_tokens ? p->tokens[i + 1u].kind
                                   : LANG_TOK_EOF;
          if (next != LANG_TOK_COLONCOLON &&
              next != LANG_TOK_LBRACKET) {
            return 0;
          }
        }
      }
      break;
    }
    case LANG_TOK_KW_FN:
    case LANG_TOK_KW_VIEW:
    case LANG_TOK_KW_LINEAR:
    case LANG_TOK_KW_COPY:
    case LANG_TOK_LPAREN:
      break;
    default:
      return 0;
  }
  int depth = 1;
  while (i < p->n_tokens && depth > 0) {
    LangTokenKind k = p->tokens[i].kind;
    if (k == LANG_TOK_EOF) {
      return 0;
    }
    if (k == LANG_TOK_LBRACKET) {
      depth++;
    } else if (k == LANG_TOK_RBRACKET) {
      depth--;
    }
    i++;
  }
  if (depth != 0 || i >= p->n_tokens) {
    return 0;
  }
  return p->tokens[i].kind == LANG_TOK_LPAREN;
}

/* ---- interpolated strings --------------------------------------------- */

static LangExpr *new_builtin_call(Parser *p, const char *name,
                                  LangExpr *const *args, size_t n_args,
                                  LangSpan span) {
  LangExpr *callee = new_expr(p, LANG_EXPR_IDENT, span);
  LangExpr *call = new_expr(p, LANG_EXPR_CALL, span);
  LangExpr **stored =
      (LangExpr **)p_copy_array(p, args, n_args, sizeof(*stored));
  if (callee == NULL || call == NULL || stored == NULL) {
    return NULL;
  }
  callee->as.ident.name = name;
  call->as.call.callee = callee;
  call->as.call.args = stored;
  call->as.call.n_args = n_args;
  return call;
}

/* Append `piece` to the left-associated concatenation chain. */
static LangExpr *interp_append(Parser *p, LangExpr *acc, LangExpr *piece,
                               LangSpan span) {
  if (acc == NULL || piece == NULL) {
    return piece;
  }
  LangExpr *args[2] = {acc, piece};
  return new_builtin_call(p, "str_concat", args, 2, span);
}

static LangExpr *interp_text(Parser *p, size_t from, size_t to,
                             LangSpan span) {
  size_t n = 0;
  const char *data = decode_string_range(p, from, to, 1, &n);
  if (data == NULL) {
    return NULL;
  }
  LangExpr *e = new_expr(p, LANG_EXPR_STRING, span);
  if (e == NULL) {
    return NULL;
  }
  e->as.string_lit.data = data;
  e->as.string_lit.length = n;
  return e;
}

/* Parse the hole whose '{' is at `start` by running the expression parser
 * over the hole's own token stream. *out_end is set past the '}'. */
static LangExpr *parse_interp_hole(Parser *p, const LangToken *tok,
                                   size_t start, size_t limit,
                                   size_t *out_end) {
  /* The literal is single-line; columns count UTF-8 scalars. */
  uint32_t column = tok->column;
  for (size_t i = (size_t)tok->offset; i < start; i++) {
    if (((unsigned char)p->src[i] & 0xC0u) != 0x80u) {
      column++;
    }
  }
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_interp_hole(p->src, start, limit, tok->line, column, p->path,
                           out_end, &tokens, &n_tokens, p->diag) != 0) {
    p->failed = 1;
    return NULL;
  }
  const LangToken *saved_tokens = p->tokens;
  size_t saved_n = p->n_tokens;
  size_t saved_pos = p->pos;
  p->tokens = tokens;
  p->n_tokens = n_tokens;
  p->pos = 0;
  LangExpr *e = NULL;
  const char *spec_data = NULL;
  size_t spec_len = 0;
  if (check(p, LANG_TOK_EOF)) {
    parse_error_at(p, tok, "E0001", "empty '{}' in interpolated string");
  } else {
    e = parse_expr(p);
    if (!p->failed && check(p, LANG_TOK_COLON)) {
      const LangToken *colon = peek(p);
      advance(p);
      /* The spec is the raw source between ':' and the hole's '}', with
       * optional surrounding ASCII blanks removed. Sema validates it. */
      size_t from = (size_t)colon->offset + 1u;
      size_t to = *out_end > 0 ? *out_end - 1u : from;
      while (from < to &&
             (p->src[from] == ' ' || p->src[from] == '\t')) {
        from++;
      }
      while (to > from &&
             (p->src[to - 1u] == ' ' || p->src[to - 1u] == '\t')) {
        to--;
      }
      if (to <= from) {
        parse_error_at(p, colon, "E0001", "empty format specifier");
      } else {
        char *sp = (char *)p_alloc(p, to - from + 1u);
        if (sp == NULL) {
          p->failed = 1;
        } else {
          memcpy(sp, p->src + from, to - from);
          sp[to - from] = '\0';
          spec_data = sp;
          spec_len = to - from;
        }
      }
    } else if (!p->failed && !check(p, LANG_TOK_EOF)) {
      parse_error_at(p, peek(p), "E0001",
                     "expected '}' after interpolated expression, found %s",
                     lang_token_kind_name(peek(p)->kind));
    }
  }
  p->tokens = saved_tokens;
  p->n_tokens = saved_n;
  p->pos = saved_pos;
  lang_tokens_free(tokens);
  if (p->failed || e == NULL) {
    return NULL;
  }
  p->module->uses_interpolation = 1;
  if (spec_data != NULL) {
    LangExpr *sp = new_expr(p, LANG_EXPR_STRING, e->span);
    if (sp == NULL) {
      return NULL;
    }
    sp->as.string_lit.data = spec_data;
    sp->as.string_lit.length = spec_len;
    sp->as.string_lit.is_byte = 0;
    LangExpr *args[2] = {e, sp};
    return new_builtin_call(p, LANG_INTERP_TO_STR, args, 2, e->span);
  }
  LangExpr *args[1] = {e};
  return new_builtin_call(p, LANG_INTERP_TO_STR, args, 1, e->span);
}

/* Desugar `$"a{x}b"` to str_concat(str_concat("a", to_str(x)), "b"). The
 * lexer has already validated escapes, brace doubling and hole nesting. */
static LangExpr *parse_interpolated_string(Parser *p, const LangToken *tok) {
  size_t i = (size_t)tok->offset + 2u; /* past `$"` */
  size_t end = (size_t)tok->offset + (size_t)tok->length;
  if (tok->length < 3u || end > p->src_len) {
    parse_error_at(p, tok, "E0001", "invalid string token");
    return NULL;
  }
  size_t close = end - 1u;
  LangSpan span = tok_span(tok);
  LangExpr *acc = NULL;
  size_t text = i;
  size_t holes = 0;
  while (i < close) {
    char c = p->src[i];
    if (c == '\\') {
      int braced = i + 1u < close && p->src[i + 1u] == 'u';
      i += 2u;
      while (braced && i < close && p->src[i] != '}') {
        i++;
      }
      i += braced ? 1u : 0u;
      continue;
    }
    if (c == '}' || (c == '{' && p->src[i + 1u] == '{')) {
      i += 2u; /* doubled brace */
      continue;
    }
    if (c != '{') {
      i++;
      continue;
    }
    if (++holes > LANG_MAX_INTERP_HOLES) {
      parse_error_at(p, tok, "E0001",
                     "interpolated string exceeds the limit of %u holes",
                     (unsigned)LANG_MAX_INTERP_HOLES);
      return NULL;
    }
    if (i > text) {
      acc = interp_append(p, acc, interp_text(p, text, i, span), span);
      if (acc == NULL) {
        return NULL;
      }
    }
    LangExpr *hole = parse_interp_hole(p, tok, i, close, &i);
    if (hole == NULL) {
      return NULL;
    }
    acc = interp_append(p, acc, hole, span);
    if (acc == NULL) {
      return NULL;
    }
    text = i;
  }
  if (acc == NULL || close > text) {
    acc = interp_append(p, acc, interp_text(p, text, close, span), span);
  }
  return acc;
}

/* Synthesize a top-level function item for a non-capturing closure literal.
 * Capturing closures are rejected by sema using the synthetic name prefix. */
static LangExpr *parse_closure_literal(Parser *p) {
  const LangToken *pipe = peek(p);
  if (pipe->kind != LANG_TOK_PIPE && pipe->kind != LANG_TOK_PIPEPIPE) {
    parse_error_at(p, pipe, "E0001", "expected closure parameter list");
    return NULL;
  }
  if (p->generic_context > 0) {
    parse_error_at(p, pipe, "E0200",
                   "closures inside generic functions or generic impls are "
                   "not supported; only concrete non-capturing closures are "
                   "supported");
    return NULL;
  }
  size_t n_params = 0;
  LangParam *params = NULL;
  if (match(p, LANG_TOK_PIPEPIPE)) {
    /* `||` is a zero-parameter closure. */
  } else {
    advance(p); /* '|' */
    params = parse_params_close(p, &n_params, LANG_TOK_PIPE, "'|'");
    if (p->failed) {
      return NULL;
    }
    if (expect_tok(p, LANG_TOK_PIPE, "'|'") == NULL) {
      return NULL;
    }
  }
  for (size_t i = 0; i < n_params; i++) {
    if (params[i].is_mut || params[i].is_move) {
      parse_error_at(p, &(LangToken){.kind = LANG_TOK_KW_MUT,
                                     .line = params[i].span.line,
                                     .column = params[i].span.column,
                                     .end_line = params[i].span.end_line,
                                     .end_column = params[i].span.end_column,
                                     .offset = params[i].span.offset,
                                     .length = params[i].span.length},
                     "E0200",
                     "closure parameter '%s' cannot be mut or move; closure "
                     "parameters are read-only values",
                     params[i].name != NULL ? params[i].name : "?");
      return NULL;
    }
  }
  int has_explicit_ret = 0;
  LangType *ret = NULL;
  if (match(p, LANG_TOK_ARROW)) {
    has_explicit_ret = 1;
    ret = parse_type(p);
    if (ret == NULL) {
      return NULL;
    }
  }
  size_t saved_capture_mark = p->capture_mark;
  int saved_in_closure = p->in_closure;
  p_lex_enter(p);
  p->capture_mark = p->n_lex_names;
  p->in_closure = 1;
  for (size_t i = 0; i < n_params; i++) {
    p_lex_push(p, params[i].name);
  }
  LangBlock *body = NULL;
  LangSpan body_span;
  int expr_body = 0;
  if (check(p, LANG_TOK_LBRACE)) {
    body = parse_block(p);
    if (body == NULL) {
      return NULL;
    }
    body_span = body->span;
  } else {
    expr_body = 1;
    LangExpr *value = parse_expr(p);
    if (value == NULL) {
      return NULL;
    }
    LangStmt *ret_stmt = new_stmt(p, LANG_STMT_RETURN, value->span);
    if (ret_stmt == NULL) {
      return NULL;
    }
    ret_stmt->as.return_stmt.value = value;
    LangBlock *block = (LangBlock *)p_alloc(p, sizeof(LangBlock));
    LangStmt **stmts =
        (LangStmt **)p_copy_array(p, &ret_stmt, 1, sizeof(LangStmt *));
    if (block == NULL || stmts == NULL) {
      return NULL;
    }
    memset(block, 0, sizeof(*block));
    block->span = value->span;
    block->stmts = stmts;
    block->count = 1;
    body = block;
    body_span = value->span;
  }
  p_lex_leave(p);
  p->capture_mark = saved_capture_mark;
  p->in_closure = saved_in_closure;
  char namebuf[96];
  (void)snprintf(namebuf, sizeof(namebuf),
                 (!has_explicit_ret && expr_body) ? "$lang_closure_infer$%u"
                                                  : "$lang_closure$%u",
                 p->n_closures++);
  const char *name =
      lang_arena_strndup(p->arena, namebuf, strlen(namebuf));
  if (name == NULL) {
    parse_oom(p);
    return NULL;
  }
  LangSpan fn_span = span_join(tok_span(pipe), body_span);
  LangItem *item = new_item(p, LANG_ITEM_FN, fn_span);
  if (item == NULL) {
    return NULL;
  }
  item->name = name;
  item->name_span = tok_span(pipe);
  item->as.fn.params = params;
  item->as.fn.n_params = n_params;
  item->as.fn.return_type = ret;
  item->as.fn.body = body;
  LangItem **grown = (LangItem **)p_grow(
      p, p->tmp_items, &p->cap_items, sizeof(*p->tmp_items),
      p->n_items + 1u);
  if (grown == NULL) {
    return NULL;
  }
  p->tmp_items = grown;
  p->tmp_items[p->n_items++] = item;
  LangExpr *e = new_expr(p, LANG_EXPR_IDENT, fn_span);
  if (e == NULL) {
    return NULL;
  }
  e->as.ident.name = name;
  return e;
}

static LangExpr *parse_primary(Parser *p) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *tok = peek(p);
  if (tok->kind == LANG_TOK_PIPE || tok->kind == LANG_TOK_PIPEPIPE) {
    return parse_closure_literal(p);
  }
  if (tok->kind == LANG_TOK_KW_FN) {
    parse_error_at(p, tok, "E0001",
                   "function literals use '|params| body' closure syntax; "
                   "a bare 'fn' is a type, not an expression");
    return NULL;
  }
  if (tok->kind == LANG_TOK_INT) {
    advance(p);
    LangExpr *e = new_expr(p, LANG_EXPR_INT, tok_span(tok));
    if (e == NULL) {
      return NULL;
    }
    e->as.int_lit.value = tok->int_value;
    e->as.int_lit.suffix = tok->int_suffix;
    return e;
  }
  if (tok->kind == LANG_TOK_FLOAT) {
    advance(p);
    LangExpr *e = new_expr(p, LANG_EXPR_FLOAT, tok_span(tok));
    if (e == NULL) {
      return NULL;
    }
    e->as.float_lit.suffix = tok->float_suffix;
    size_t off = (size_t)tok->offset;
    size_t len = (size_t)tok->length;
    if (p->src != NULL && off <= p->src_len && len <= p->src_len - off &&
        len < 128u) {
      char buf[128];
      size_t out = 0;
      for (size_t i = 0; i < len; i++) {
        if (p->src[off + i] != '_') {
          buf[out++] = p->src[off + i];
        }
      }
      buf[out] = '\0';
      e->as.float_lit.value = strtod(buf, NULL);
    }
    return e;
  }
  if (tok->kind == LANG_TOK_KW_TRUE || tok->kind == LANG_TOK_KW_FALSE) {
    advance(p);
    LangExpr *e = new_expr(p, LANG_EXPR_BOOL, tok_span(tok));
    if (e == NULL) {
      return NULL;
    }
    e->as.bool_lit.value = tok->kind == LANG_TOK_KW_TRUE ? 1 : 0;
    return e;
  }
  if (tok->kind == LANG_TOK_STRING) {
    advance(p);
    if (tok->is_interpolated) {
      return parse_interpolated_string(p, tok);
    }
    size_t slen = 0;
    const char *decoded = decode_string_token(p, tok, &slen);
    if (decoded == NULL) {
      return NULL;
    }
    if (tok->is_byte_string) {
      /* Byte strings desugar to a fixed `u8[N]` array literal so every
       * backend lowers them through existing aggregate constants. */
      LangExpr *e = new_expr(p, LANG_EXPR_ARRAY, tok_span(tok));
      if (e == NULL) {
        return NULL;
      }
      LangExpr **elems = NULL;
      if (slen > 0) {
        elems = (LangExpr **)p_alloc(p, slen * sizeof(LangExpr *));
        if (elems == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < slen; i++) {
          LangExpr *el = new_expr(p, LANG_EXPR_INT, tok_span(tok));
          if (el == NULL) {
            return NULL;
          }
          el->as.int_lit.value = (uint64_t)(unsigned char)decoded[i];
          el->as.int_lit.suffix = LANG_INT_SUFFIX_U8;
          elems[i] = el;
        }
      }
      e->as.array.elems = elems;
      e->as.array.count = slen;
      return e;
    }
    LangExpr *e = new_expr(p, LANG_EXPR_STRING, tok_span(tok));
    if (e == NULL) {
      return NULL;
    }
    e->as.string_lit.data = decoded;
    e->as.string_lit.length = slen;
    e->as.string_lit.is_byte = 0;
    return e;
  }
  if (tok->kind == LANG_TOK_IDENT) {
    size_t save = p->pos;
    advance(p);
    if (check(p, LANG_TOK_COLONCOLON)) {
      p->pos = save;
      LangNamePath path = parse_path(p);
      if (p->failed) {
        return NULL;
      }
      LangExpr *e = new_expr(p, LANG_EXPR_PATH, path.span);
      if (e == NULL) {
        return NULL;
      }
      e->as.path.path = path;
      return e;
    }
    p->pos = save;
    const char *name = expect_ident(p, "identifier");
    if (name == NULL) {
      return NULL;
    }
    if (p_lex_is_captured(p, name)) {
      parse_error_at(p, tok, "E0200",
                     "closures cannot capture local variable '%s'; only "
                     "non-capturing closures are supported",
                     name);
      return NULL;
    }
    LangExpr *e = new_expr(p, LANG_EXPR_IDENT, tok_span(tok));
    if (e == NULL) {
      return NULL;
    }
    e->as.ident.name = name;
    return e;
  }
  if (tok->kind == LANG_TOK_LPAREN) {
    const LangToken *lp = advance(p);
    if (check(p, LANG_TOK_RPAREN)) {
      parse_error_at(p, peek(p), "E0001",
                     "empty tuple literal is not supported");
      return NULL;
    }
    LangExpr *first = parse_expr(p);
    if (first == NULL) {
      return NULL;
    }
    if (match(p, LANG_TOK_RPAREN)) {
      return first;
    }
    if (expect_tok(p, LANG_TOK_COMMA, "',' or ')'") == NULL) {
      return NULL;
    }
    LangExpr **elems = NULL;
    size_t count = 0;
    size_t cap = 0;
    LangExpr **grown = (LangExpr **)p_grow(p, elems, &cap, sizeof(*elems),
                                           2u);
    if (grown == NULL) {
      free(elems);
      return NULL;
    }
    elems = grown;
    elems[count++] = first;
    if (check(p, LANG_TOK_RPAREN)) {
      parse_error_at(p, peek(p), "E0001",
                     "single-element tuple literals are not supported");
      free(elems);
      return NULL;
    }
    for (;;) {
      LangExpr *el = parse_expr(p);
      if (el == NULL) {
        free(elems);
        return NULL;
      }
      grown = (LangExpr **)p_grow(p, elems, &cap, sizeof(*elems),
                                  count + 1u);
      if (grown == NULL) {
        free(elems);
        return NULL;
      }
      elems = grown;
      elems[count++] = el;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, LANG_TOK_RPAREN)) {
          break;
        }
        continue;
      }
      break;
    }
    const LangToken *rp = expect_tok(p, LANG_TOK_RPAREN, "')'");
    if (rp == NULL) {
      free(elems);
      return NULL;
    }
    LangExpr *e = new_expr(p, LANG_EXPR_TUPLE,
                           span_join(tok_span(lp), tok_span(rp)));
    if (e == NULL) {
      free(elems);
      return NULL;
    }
    e->as.tuple.elems =
        (LangExpr **)p_copy_array(p, elems, count, sizeof(*elems));
    if (e->as.tuple.elems == NULL) {
      free(elems);
      return NULL;
    }
    free(elems);
    e->as.tuple.count = count;
    return e;
  }
  if (tok->kind == LANG_TOK_LBRACKET) {
    advance(p);
    LangExpr **elems = NULL;
    size_t count = 0;
    size_t cap = 0;
    if (!check(p, LANG_TOK_RBRACKET)) {
      for (;;) {
        LangExpr *el = parse_expr(p);
        if (el == NULL) {
          free(elems);
          return NULL;
        }
        LangExpr **grown =
            (LangExpr **)p_grow(p, elems, &cap, sizeof(*elems), count + 1u);
        if (grown == NULL) {
          free(elems);
          return NULL;
        }
        elems = grown;
        elems[count++] = el;
        if (match(p, LANG_TOK_COMMA)) {
          if (check(p, LANG_TOK_RBRACKET)) {
            break;
          }
          continue;
        }
        break;
      }
    }
    const LangToken *rb = expect_tok(p, LANG_TOK_RBRACKET, "']'");
    if (rb == NULL) {
      free(elems);
      return NULL;
    }
    LangExpr *e = new_expr(p, LANG_EXPR_ARRAY,
                           span_join(tok_span(tok), tok_span(rb)));
    if (e == NULL) {
      free(elems);
      return NULL;
    }
    if (count > 0) {
      e->as.array.elems =
          (LangExpr **)p_copy_array(p, elems, count, sizeof(*elems));
      if (e->as.array.elems == NULL) {
        free(elems);
        return NULL;
      }
    }
    free(elems);
    e->as.array.count = count;
    return e;
  }
  if (tok->kind == LANG_TOK_LBRACE) {
    LangBlock *blk = parse_block(p);
    if (blk == NULL) {
      return NULL;
    }
    LangExpr *e = new_expr(p, LANG_EXPR_BLOCK, blk->span);
    if (e == NULL) {
      return NULL;
    }
    e->as.block.block = blk;
    return e;
  }
  parse_error_at(p, tok, "E0002", "unexpected token %s in expression",
                 lang_token_kind_name(tok->kind));
  return NULL;
}

static LangExpr *parse_cast_suffix(Parser *p, LangExpr *e) {
  while (e != NULL && check(p, LANG_TOK_KW_AS)) {
    advance(p); /* as */
    LangType *t = parse_type(p);
    if (t == NULL) {
      return NULL;
    }
    LangExpr *c = new_expr(p, LANG_EXPR_CAST, span_join(e->span, t->span));
    if (c == NULL) {
      return NULL;
    }
    c->as.cast.operand = e;
    c->as.cast.type = t;
    c->as.cast.unchecked = p->unchecked_depth > 0 ? 1 : 0;
    e = c;
  }
  return e;
}

static LangExpr *parse_unary(Parser *p) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *tok = peek(p);
  if (!depth_push(p, tok)) {
    return NULL;
  }
  if (tok_is_ident(p, tok, "spawn") &&
      peek_at(p, 1)->kind == LANG_TOK_IDENT) {
    advance(p); /* contextual `spawn` */
    LangExpr *inner = parse_postfix(p);
    if (inner == NULL) {
      depth_pop(p);
      return NULL;
    }
    if (inner->kind != LANG_EXPR_CALL) {
      parse_error_at(p, peek(p), "E0001",
                     "'spawn' expects a function call, e.g. spawn f(x)");
      depth_pop(p);
      return NULL;
    }
    LangExpr *delay = NULL;
    LangSpan span = span_join(tok_span(tok), inner->span);
    if (tok_is_ident(p, peek(p), "after")) {
      advance(p); /* optional `after <delay>` */
      delay = parse_expr(p);
      if (delay == NULL) {
        depth_pop(p);
        return NULL;
      }
      span = span_join(tok_span(tok), delay->span);
    }
    LangExpr *e = new_expr(p, LANG_EXPR_SPAWN, span);
    depth_pop(p);
    if (e == NULL) {
      return NULL;
    }
    e->as.spawn.call = inner;
    e->as.spawn.delay = delay;
    return parse_cast_suffix(p, e);
  }
  if (tok_is_ident(p, tok, "timer") &&
      peek_at(p, 1)->kind == LANG_TOK_IDENT) {
    advance(p); /* contextual `timer` */
    LangExpr *inner = parse_postfix(p);
    if (inner == NULL) {
      depth_pop(p);
      return NULL;
    }
    if (inner->kind != LANG_EXPR_CALL) {
      parse_error_at(p, peek(p), "E0001",
                     "'timer' expects a function call, e.g. timer f(x)");
      depth_pop(p);
      return NULL;
    }
    LangExpr *e = new_expr(p, LANG_EXPR_TIMER,
                           span_join(tok_span(tok), inner->span));
    depth_pop(p);
    if (e == NULL) {
      return NULL;
    }
    e->as.timer.call = inner;
    return parse_cast_suffix(p, e);
  }
  LangUnaryOp op;
  int is_unary = 1;
  int consume_mut_after_amp = 0;
  switch (tok->kind) {
    case LANG_TOK_MINUS:
      op = LANG_UN_NEG;
      break;
    case LANG_TOK_BANG:
      op = LANG_UN_NOT;
      break;
    case LANG_TOK_TILDE:
      op = LANG_UN_BITNOT;
      break;
    case LANG_TOK_AMP:
      if (peek_at(p, 1)->kind == LANG_TOK_KW_MUT) {
        op = LANG_UN_ADDR_MUT;
        consume_mut_after_amp = 1;
      } else {
        op = LANG_UN_ADDR;
      }
      break;
    case LANG_TOK_STAR:
      op = LANG_UN_DEREF;
      break;
    case LANG_TOK_KW_MUT:
      op = LANG_UN_MUT;
      break;
    case LANG_TOK_KW_MOVE:
      op = LANG_UN_MOVE;
      break;
    default:
      is_unary = 0;
      op = LANG_UN_NEG;
      break;
  }
  if (!is_unary) {
    depth_pop(p);
    return parse_cast_suffix(p, parse_postfix(p));
  }
  advance(p);
  const LangToken *end_tok = tok;
  if (consume_mut_after_amp) {
    end_tok = advance(p);
  }
  LangExpr *operand = parse_unary(p);
  if (operand == NULL) {
    depth_pop(p);
    return NULL;
  }
  LangExpr *e = new_expr(p, LANG_EXPR_UNARY,
                         span_join(tok_span(tok), operand->span));
  depth_pop(p);
  if (e == NULL) {
    return NULL;
  }
  (void)end_tok;
  e->as.unary.op = op;
  e->as.unary.operand = operand;
  return parse_cast_suffix(p, e);
}

static LangExpr *parse_call_args(Parser *p, LangExpr *callee,
                                 LangType **type_args, size_t n_type_args,
                                 LangSpan start_span) {
  const LangToken *lp = expect_tok(p, LANG_TOK_LPAREN, "'('");
  if (lp == NULL) {
    return NULL;
  }
  LangExpr **args = NULL;
  size_t nargs = 0;
  size_t cap = 0;
  if (!check(p, LANG_TOK_RPAREN)) {
    for (;;) {
      const LangToken *atok = peek(p);
      if (atok->kind == LANG_TOK_DOTDOT ||
          (atok->kind == LANG_TOK_DOT &&
           peek_at(p, 1)->kind == LANG_TOK_DOT &&
           peek_at(p, 2)->kind == LANG_TOK_DOT)) {
        parse_error_at(p, atok, "E0001",
                       "variadic calls and spread arguments are not "
                       "supported");
        free(args);
        return NULL;
      }
      LangExpr *arg = parse_expr(p);
      if (arg == NULL) {
        free(args);
        return NULL;
      }
      LangExpr **grown =
          (LangExpr **)p_grow(p, args, &cap, sizeof(*args), nargs + 1u);
      if (grown == NULL) {
        free(args);
        return NULL;
      }
      args = grown;
      args[nargs++] = arg;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, LANG_TOK_RPAREN)) {
          break;
        }
        continue;
      }
      break;
    }
  }
  const LangToken *rp = expect_tok(p, LANG_TOK_RPAREN, "')'");
  if (rp == NULL) {
    free(args);
    return NULL;
  }
  LangExpr *e = new_expr(p, LANG_EXPR_CALL, span_join(start_span, tok_span(rp)));
  if (e == NULL) {
    free(args);
    return NULL;
  }
  if (nargs > 0) {
    e->as.call.args =
        (LangExpr **)p_copy_array(p, args, nargs, sizeof(*args));
    if (e->as.call.args == NULL) {
      free(args);
      return NULL;
    }
  }
  free(args);
  e->as.call.callee = callee;
  e->as.call.type_args = type_args;
  e->as.call.n_type_args = n_type_args;
  e->as.call.n_args = nargs;
  return e;
}

static LangExpr *parse_postfix(Parser *p) {
  if (p->failed) {
    return NULL;
  }
  LangExpr *expr = parse_primary(p);
  if (expr == NULL) {
    return NULL;
  }
  for (;;) {
    if (check(p, LANG_TOK_QUESTION)) {
      const LangToken *qtok = advance(p);
      LangExpr *e = new_expr(p, LANG_EXPR_TRY,
                             span_join(expr->span, tok_span(qtok)));
      if (e == NULL) {
        return NULL;
      }
      e->as.try_expr.operand = expr;
      expr = e;
      continue;
    }
    if (check(p, LANG_TOK_LPAREN)) {
      expr = parse_call_args(p, expr, NULL, 0, expr->span);
      if (expr == NULL) {
        return NULL;
      }
      continue;
    }
    if (check(p, LANG_TOK_LBRACKET)) {
      if ((tok_is_name_expr(expr) || expr->kind == LANG_EXPR_FIELD) &&
          looks_like_type_args(p)) {
        advance(p); /* '[' */
        LangType **targs = NULL;
        size_t nt = 0;
        size_t cap = 0;
        for (;;) {
          LangType *at = parse_type(p);
          if (at == NULL) {
            free(targs);
            return NULL;
          }
          LangType **grown = (LangType **)p_grow(p, targs, &cap,
                                                 sizeof(*targs), nt + 1u);
          if (grown == NULL) {
            free(targs);
            return NULL;
          }
          targs = grown;
          targs[nt++] = at;
          if (match(p, LANG_TOK_COMMA)) {
            if (check(p, LANG_TOK_RBRACKET)) {
              break;
            }
            continue;
          }
          break;
        }
        if (expect_tok(p, LANG_TOK_RBRACKET, "']'") == NULL) {
          free(targs);
          return NULL;
        }
        LangType **stored =
            (LangType **)p_copy_array(p, targs, nt, sizeof(*targs));
        free(targs);
        if (stored == NULL) {
          return NULL;
        }
        LangExpr *call =
            parse_call_args(p, expr, stored, nt, expr->span);
        if (call == NULL) {
          return NULL;
        }
        expr = call;
        continue;
      }
      advance(p);
      LangExpr *idx = parse_expr(p);
      if (idx == NULL) {
        return NULL;
      }
      const LangToken *rb = expect_tok(p, LANG_TOK_RBRACKET, "']'");
      if (rb == NULL) {
        return NULL;
      }
      LangExpr *e =
          new_expr(p, LANG_EXPR_INDEX, span_join(expr->span, tok_span(rb)));
      if (e == NULL) {
        return NULL;
      }
      e->as.index.base = expr;
      e->as.index.index = idx;
      expr = e;
      continue;
    }
    if (check(p, LANG_TOK_DOT)) {
      advance(p);
      const LangToken *field_tok = peek(p);
      const char *field = NULL;
      if (field_tok->kind == LANG_TOK_FLOAT) {
        if (field_tok->float_suffix != LANG_FLOAT_SUFFIX_NONE) {
          parse_error_at(p, field_tok, "E0001",
                         "tuple field index cannot have a suffix");
          return NULL;
        }
        size_t flen = (size_t)field_tok->length;
        if ((size_t)field_tok->offset + flen > p->src_len || flen == 0) {
          parse_error_at(p, field_tok, "E0001",
                         "invalid tuple field index");
          return NULL;
        }
        const char *txt = p->src + field_tok->offset;
        size_t seg_start = 0;
        int saw_dot = 0;
        for (size_t i = 0; i <= flen; i++) {
          if (i == flen || txt[i] == '.') {
            size_t seg_len = i - seg_start;
            if (seg_len == 0 || (seg_len > 1u && txt[seg_start] == '0')) {
              parse_error_at(p, field_tok, "E0001",
                             "invalid tuple field index");
              return NULL;
            }
            for (size_t k = 0; k < seg_len; k++) {
              if (txt[seg_start + k] < '0' ||
                  txt[seg_start + k] > '9') {
                parse_error_at(p, field_tok, "E0001",
                               "tuple field index must be a decimal integer");
                return NULL;
              }
            }
            if (i < flen) {
              saw_dot = 1;
              seg_start = i + 1u;
            }
          }
        }
        if (!saw_dot) {
          parse_error_at(p, field_tok, "E0001",
                         "tuple field index must be a decimal integer");
          return NULL;
        }
        advance(p);
        seg_start = 0;
        for (size_t i = 0; i <= flen; i++) {
          if (i == flen || txt[i] == '.') {
            const char *seg =
                lang_arena_strndup(p->arena, txt + seg_start, i - seg_start);
            if (seg == NULL) {
              parse_oom(p);
              return NULL;
            }
            LangExpr *e = new_expr(p, LANG_EXPR_FIELD,
                                   span_join(expr->span, tok_span(field_tok)));
            if (e == NULL) {
              return NULL;
            }
            e->as.field.base = expr;
            e->as.field.field = seg;
            expr = e;
            seg_start = i + 1u;
          }
        }
        continue;
      }
      if (field_tok->kind == LANG_TOK_IDENT) {
        advance(p);
        field = copy_token_text(p, field_tok);
      } else if (field_tok->kind == LANG_TOK_INT) {
        if (field_tok->int_suffix != LANG_INT_SUFFIX_NONE) {
          parse_error_at(p, field_tok, "E0001",
                         "tuple field index cannot have a suffix");
          return NULL;
        }
        size_t flen = (size_t)field_tok->length;
        if ((size_t)field_tok->offset + flen > p->src_len || flen == 0) {
          parse_error_at(p, field_tok, "E0001", "invalid tuple field index");
          return NULL;
        }
        const char *txt = p->src + field_tok->offset;
        for (size_t i = 0; i < flen; i++) {
          if (txt[i] < '0' || txt[i] > '9') {
            parse_error_at(p, field_tok, "E0001",
                           "tuple field index must be a decimal integer");
            return NULL;
          }
        }
        if (flen > 1u && txt[0] == '0') {
          parse_error_at(p, field_tok, "E0001",
                         "tuple field index must not have leading zeros");
          return NULL;
        }
        if (field_tok->int_value > 1022u) {
          parse_error_at(p, field_tok, "E0001",
                         "tuple field index is too large");
          return NULL;
        }
        advance(p);
        field = copy_token_text(p, field_tok);
      } else {
        parse_error_at(p, field_tok, "E0001",
                       "expected field name or tuple index after '.', found %s",
                       lang_token_kind_name(field_tok->kind));
        return NULL;
      }
      if (field == NULL) {
        return NULL;
      }
      LangExpr *e = new_expr(p, LANG_EXPR_FIELD,
                             span_join(expr->span, tok_span(field_tok)));
      if (e == NULL) {
        return NULL;
      }
      e->as.field.base = expr;
      e->as.field.field = field;
      expr = e;
      continue;
    }
    break;
  }
  return expr;
}

static int binop_prec(LangTokenKind kind, LangBinaryOp *op) {
  switch (kind) {
    case LANG_TOK_PIPEPIPE:
      *op = LANG_BIN_OR;
      return 2;
    case LANG_TOK_AMPAMP:
      *op = LANG_BIN_AND;
      return 3;
    case LANG_TOK_PIPE:
      *op = LANG_BIN_BITOR;
      return 4;
    case LANG_TOK_CARET:
      *op = LANG_BIN_BITXOR;
      return 5;
    case LANG_TOK_AMP:
      *op = LANG_BIN_BITAND;
      return 6;
    case LANG_TOK_EQEQ:
      *op = LANG_BIN_EQ;
      return 7;
    case LANG_TOK_NE:
      *op = LANG_BIN_NE;
      return 7;
    case LANG_TOK_LT:
      *op = LANG_BIN_LT;
      return 8;
    case LANG_TOK_LE:
      *op = LANG_BIN_LE;
      return 8;
    case LANG_TOK_GT:
      *op = LANG_BIN_GT;
      return 8;
    case LANG_TOK_GE:
      *op = LANG_BIN_GE;
      return 8;
    case LANG_TOK_SHL:
      *op = LANG_BIN_SHL;
      return 9;
    case LANG_TOK_SHR:
      *op = LANG_BIN_SHR;
      return 9;
    case LANG_TOK_PLUS:
      *op = LANG_BIN_ADD;
      return 10;
    case LANG_TOK_MINUS:
      *op = LANG_BIN_SUB;
      return 10;
    case LANG_TOK_STAR:
      *op = LANG_BIN_MUL;
      return 11;
    case LANG_TOK_SLASH:
      *op = LANG_BIN_DIV;
      return 11;
    case LANG_TOK_PERCENT:
      *op = LANG_BIN_MOD;
      return 11;
    default:
      return 0;
  }
}

static LangExpr *parse_binary(Parser *p, int min_prec) {
  LangExpr *lhs = parse_unary(p);
  if (lhs == NULL) {
    return NULL;
  }
  for (;;) {
    if (p->failed) {
      return NULL;
    }
    LangBinaryOp op;
    int prec = binop_prec(peek(p)->kind, &op);
    if (prec == 0 || prec < min_prec) {
      break;
    }
    advance(p);
    LangExpr *rhs = parse_binary(p, prec + 1);
    if (rhs == NULL) {
      return NULL;
    }
    LangExpr *e =
        new_expr(p, LANG_EXPR_BINARY, span_join(lhs->span, rhs->span));
    if (e == NULL) {
      return NULL;
    }
    e->as.binary.op = op;
    e->as.binary.lhs = lhs;
    e->as.binary.rhs = rhs;
    lhs = e;
  }
  return lhs;
}

static LangExpr *parse_coalesce(Parser *p) {
  if (p->failed) {
    return NULL;
  }
  LangExpr *lhs = parse_binary(p, 2);
  if (lhs == NULL) {
    return NULL;
  }
  if (check(p, LANG_TOK_QUESTIONQUESTION)) {
    const LangToken *qtok = peek(p);
    if (!depth_push(p, qtok)) {
      return NULL;
    }
    advance(p);
    LangExpr *rhs = parse_coalesce(p); /* right-associative */
    depth_pop(p);
    if (rhs == NULL) {
      return NULL;
    }
    LangExpr *e = new_expr(p, LANG_EXPR_COALESCE,
                           span_join(lhs->span, rhs->span));
    if (e == NULL) {
      return NULL;
    }
    e->as.coalesce.lhs = lhs;
    e->as.coalesce.rhs = rhs;
    return e;
  }
  return lhs;
}

static LangExpr *parse_expr(Parser *p) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *tok = peek(p);
  if (!depth_push(p, tok)) {
    return NULL;
  }
  LangExpr *lhs = parse_coalesce(p);
  if (lhs == NULL) {
    depth_pop(p);
    return NULL;
  }
  LangTokenKind k = peek(p)->kind;
  LangBinaryOp compound = LANG_BIN_ADD;
  int is_compound = 1;
  switch (k) {
    case LANG_TOK_PLUSEQ:
      compound = LANG_BIN_ADD;
      break;
    case LANG_TOK_MINUSEQ:
      compound = LANG_BIN_SUB;
      break;
    case LANG_TOK_STAREQ:
      compound = LANG_BIN_MUL;
      break;
    case LANG_TOK_SLASHEQ:
      compound = LANG_BIN_DIV;
      break;
    case LANG_TOK_PERCENTEQ:
      compound = LANG_BIN_MOD;
      break;
    default:
      is_compound = 0;
      break;
  }
  if (k == LANG_TOK_EQ || is_compound) {
    advance(p);
    LangExpr *rhs = parse_expr(p); /* right-associative */
    if (rhs == NULL) {
      depth_pop(p);
      return NULL;
    }
    LangExpr *value = rhs;
    if (is_compound) {
      /* Desugar `place op= rhs` to `place = place op rhs`, preserving the
       * existing assignment, trap, VM, IR, and C-backend semantics. */
      value = new_expr(p, LANG_EXPR_BINARY, span_join(lhs->span, rhs->span));
      if (value == NULL) {
        depth_pop(p);
        return NULL;
      }
      value->as.binary.op = compound;
      value->as.binary.lhs = lhs;
      value->as.binary.rhs = rhs;
    }
    LangExpr *e =
        new_expr(p, LANG_EXPR_ASSIGN, span_join(lhs->span, rhs->span));
    depth_pop(p);
    if (e == NULL) {
      return NULL;
    }
    e->as.assign.target = lhs;
    e->as.assign.value = value;
    return e;
  }
  depth_pop(p);
  return lhs;
}

/* ---- statements ------------------------------------------------------- */

/* Parse the mandatory non-empty reason string after an `unchecked` keyword.
 * The caller has already consumed `unchecked`; `what` is "block" or "impl". */
static const char *parse_unchecked_reason(Parser *p, const char *what) {
  if (!check(p, LANG_TOK_STRING)) {
    parse_error_at(p, peek(p), "E0001",
                   "unchecked %s requires a non-empty reason string", what);
    return NULL;
  }
  const LangToken *rt = advance(p);
  size_t rlen = 0;
  const char *decoded = decode_string_token(p, rt, &rlen);
  if (decoded == NULL) {
    return NULL;
  }
  int has_nonspace = 0;
  for (size_t i = 0; i < rlen; i++) {
    unsigned char ch = (unsigned char)decoded[i];
    if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') {
      has_nonspace = 1;
      break;
    }
  }
  if (!has_nonspace) {
    parse_error_at(p, rt, "E0001",
                   "unchecked %s requires a non-empty reason string", what);
    return NULL;
  }
  return decoded;
}

static LangBlock *parse_block(Parser *p) {
  return parse_block_impl(p, NULL);
}

static LangBlock *parse_block_impl(Parser *p, LangExpr **out_requires) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *lb = peek(p);
  if (!depth_push(p, lb)) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    depth_pop(p);
    return NULL;
  }
  p_lex_enter(p);
  if (out_requires != NULL &&
      tok_is_ident(p, peek(p), "requires")) {
    advance(p); /* contextual precondition head */
    LangExpr *req = parse_expr(p);
    if (req == NULL) {
      depth_pop(p);
      return NULL;
    }
    if (expect_tok(p, LANG_TOK_SEMI, "';'") == NULL) {
      depth_pop(p);
      return NULL;
    }
    *out_requires = req;
  }
  LangStmt **stmts = NULL;
  size_t count = 0;
  size_t cap = 0;
  while (!check(p, LANG_TOK_RBRACE) && !check(p, LANG_TOK_EOF) &&
         !p->failed) {
    if (parser_cancelled(p)) {
      break;
    }
    LangStmt *st = parse_stmt(p);
    if (st == NULL) {
      free(stmts);
      depth_pop(p);
      return NULL;
    }
    LangStmt **grown =
        (LangStmt **)p_grow(p, stmts, &cap, sizeof(*stmts), count + 1u);
    if (grown == NULL) {
      free(stmts);
      depth_pop(p);
      return NULL;
    }
    stmts = grown;
    stmts[count++] = st;
  }
  if (check(p, LANG_TOK_EOF)) {
    parse_error_at(p, peek(p), "E0001", "unterminated block, expected '}'");
    free(stmts);
    depth_pop(p);
    return NULL;
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(stmts);
    depth_pop(p);
    return NULL;
  }
  LangBlock *blk = (LangBlock *)p_alloc(p, sizeof(LangBlock));
  if (blk == NULL) {
    free(stmts);
    depth_pop(p);
    return NULL;
  }
  blk->span = span_join(tok_span(lb), tok_span(rb));
  if (count > 0) {
    blk->stmts = (LangStmt **)p_copy_array(p, stmts, count, sizeof(*stmts));
    if (blk->stmts == NULL) {
      free(stmts);
      depth_pop(p);
      return NULL;
    }
  }
  free(stmts);
  blk->count = count;
  p_lex_leave(p);
  depth_pop(p);
  return blk;
}

static int looks_like_local_decl(Parser *p) {
  size_t i = p->pos;
  if (i >= p->n_tokens) {
    return 0;
  }
  LangTokenKind k = p->tokens[i].kind;
  if (k == LANG_TOK_KW_VIEW || k == LANG_TOK_KW_FN ||
      k == LANG_TOK_KW_LINEAR || k == LANG_TOK_KW_COPY) {
    return 1;
  }
  if (k == LANG_TOK_LPAREN) {
    int depth = 0;
    size_t j = i;
    while (j < p->n_tokens) {
      LangTokenKind tk = p->tokens[j].kind;
      if (tk == LANG_TOK_LPAREN) {
        depth++;
      } else if (tk == LANG_TOK_RPAREN) {
        depth--;
        if (depth == 0) {
          j++;
          break;
        }
      } else if (tk == LANG_TOK_EOF) {
        return 0;
      }
      j++;
    }
    while (depth == 0 && j < p->n_tokens &&
           p->tokens[j].kind == LANG_TOK_LBRACKET) {
      int bdepth = 1;
      j++;
      while (j < p->n_tokens && bdepth > 0) {
        if (p->tokens[j].kind == LANG_TOK_LBRACKET) {
          bdepth++;
        } else if (p->tokens[j].kind == LANG_TOK_RBRACKET) {
          bdepth--;
        } else if (p->tokens[j].kind == LANG_TOK_EOF) {
          return 0;
        }
        j++;
      }
      if (bdepth != 0) {
        return 0;
      }
    }
    if (depth != 0 || j + 1u >= p->n_tokens ||
        p->tokens[j].kind != LANG_TOK_IDENT) {
      return 0;
    }
    LangTokenKind after = p->tokens[j + 1u].kind;
    return after == LANG_TOK_EQ || after == LANG_TOK_SEMI;
  }
  if (k != LANG_TOK_IDENT) {
    return 0;
  }
  if (tok_is_ident(p, &p->tokens[i], "dyn") &&
      i + 1u < p->n_tokens &&
      p->tokens[i + 1u].kind == LANG_TOK_IDENT) {
    i += 2u;
  } else {
    i++;
  }
  while (i + 1u < p->n_tokens &&
         p->tokens[i].kind == LANG_TOK_COLONCOLON &&
         p->tokens[i + 1u].kind == LANG_TOK_IDENT) {
    i += 2u;
  }
  while (i < p->n_tokens && p->tokens[i].kind == LANG_TOK_LBRACKET) {
    int depth = 1;
    i++;
    while (i < p->n_tokens && depth > 0) {
      if (p->tokens[i].kind == LANG_TOK_LBRACKET) {
        depth++;
      } else if (p->tokens[i].kind == LANG_TOK_RBRACKET) {
        depth--;
      } else if (p->tokens[i].kind == LANG_TOK_EOF) {
        return 0;
      }
      i++;
    }
    if (depth != 0) {
      return 0;
    }
  }
  while (i + 1u < p->n_tokens &&
         p->tokens[i].kind == LANG_TOK_COLONCOLON &&
         p->tokens[i + 1u].kind == LANG_TOK_IDENT) {
    i += 2u;
  }
  if (i >= p->n_tokens) {
    return 0;
  }
  if (p->tokens[i].kind != LANG_TOK_IDENT) {
    return 0;
  }
  i++;
  if (i >= p->n_tokens) {
    return 0;
  }
  return p->tokens[i].kind == LANG_TOK_SEMI ||
         p->tokens[i].kind == LANG_TOK_EQ;
}

static LangStmt *parse_if_stmt(Parser *p, const LangToken *if_tok) {
  LangExpr *cond = parse_expr(p);
  if (cond == NULL) {
    return NULL;
  }
  LangBlock *then_block = parse_block(p);
  if (then_block == NULL) {
    return NULL;
  }
  LangStmt *else_if = NULL;
  LangBlock *else_block = NULL;
  LangSpan end_span = then_block->span;
  if (match(p, LANG_TOK_KW_ELSE)) {
    if (check(p, LANG_TOK_KW_IF)) {
      else_if = parse_stmt(p);
      if (else_if == NULL) {
        return NULL;
      }
      end_span = else_if->span;
    } else {
      else_block = parse_block(p);
      if (else_block == NULL) {
        return NULL;
      }
      end_span = else_block->span;
    }
  }
  LangStmt *st =
      new_stmt(p, LANG_STMT_IF, span_join(tok_span(if_tok), end_span));
  if (st == NULL) {
    return NULL;
  }
  st->as.if_stmt.cond = cond;
  st->as.if_stmt.then_block = then_block;
  st->as.if_stmt.else_if = else_if;
  st->as.if_stmt.else_block = else_block;
  return st;
}

static LangStmt *parse_stmt(Parser *p) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *tok = peek(p);
  if (!depth_push(p, tok)) {
    return NULL;
  }
  const char *loop_label = NULL;
  const LangToken *loop_start = tok;
  if (tok->kind == LANG_TOK_IDENT &&
      peek_at(p, 1)->kind == LANG_TOK_COLON) {
    loop_start = tok;
    loop_label = copy_token_text(p, tok);
    if (loop_label == NULL) {
      depth_pop(p);
      return NULL;
    }
    advance(p);
    advance(p);
    tok = peek(p);
    if (tok->kind != LANG_TOK_KW_WHILE && tok->kind != LANG_TOK_KW_FOR &&
        tok->kind != LANG_TOK_KW_LOOP) {
      parse_error_at(p, tok, "E0001",
                     "label must precede a loop statement");
      depth_pop(p);
      return NULL;
    }
  }
  LangStmt *result = NULL;
  switch (tok->kind) {
    case LANG_TOK_KW_IF: {
      advance(p);
      result = parse_if_stmt(p, tok);
      break;
    }
    case LANG_TOK_KW_WHILE: {
      advance(p);
      LangExpr *cond = parse_expr(p);
      if (cond == NULL) {
        break;
      }
      LangBlock *body = parse_block(p);
      if (body == NULL) {
        break;
      }
      LangStmt *st = new_stmt(
          p, LANG_STMT_WHILE,
          span_join(tok_span(loop_start), body->span));
      if (st == NULL) {
        break;
      }
      st->as.while_stmt.cond = cond;
      st->as.while_stmt.body = body;
      st->as.while_stmt.label = loop_label;
      result = st;
      break;
    }
    case LANG_TOK_KW_LOOP: {
      advance(p);
      LangBlock *body = parse_block(p);
      if (body == NULL) {
        break;
      }
      LangStmt *st = new_stmt(
          p, LANG_STMT_LOOP,
          span_join(tok_span(loop_start), body->span));
      if (st == NULL) {
        break;
      }
      st->as.loop_stmt.body = body;
      st->as.loop_stmt.label = loop_label;
      result = st;
      break;
    }
    case LANG_TOK_KW_FOR: {
      advance(p);
      const LangToken *var_tok = peek(p);
      const char *var = expect_ident(p, "loop variable");
      if (var == NULL) {
        break;
      }
      if (!match(p, LANG_TOK_KW_IN)) {
        parse_error_at(p, peek(p), "E0001",
                       "expected 'in' in for loop, found %s",
                       lang_token_kind_name(peek(p)->kind));
        break;
      }
      LangExpr *iter = parse_expr(p);
      if (iter == NULL) {
        break;
      }
      p_lex_enter(p);
      p_lex_push(p, var);
      LangBlock *body = parse_block(p);
      p_lex_leave(p);
      if (body == NULL) {
        break;
      }
      LangStmt *st = new_stmt(
          p, LANG_STMT_FOR,
          span_join(tok_span(loop_start), body->span));
      if (st == NULL) {
        break;
      }
      st->as.for_stmt.var = var;
      st->as.for_stmt.var_span = tok_span(var_tok);
      st->as.for_stmt.iter = iter;
      st->as.for_stmt.body = body;
      st->as.for_stmt.label = loop_label;
      result = st;
      break;
    }
    case LANG_TOK_KW_RETURN: {
      advance(p);
      LangExpr *value = NULL;
      if (!check(p, LANG_TOK_SEMI)) {
        value = parse_expr(p);
        if (value == NULL) {
          break;
        }
      }
      const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
      if (semi == NULL) {
        break;
      }
      LangStmt *st = new_stmt(p, LANG_STMT_RETURN,
                              span_join(tok_span(tok), tok_span(semi)));
      if (st == NULL) {
        break;
      }
      st->as.return_stmt.value = value;
      result = st;
      break;
    }
    case LANG_TOK_KW_BREAK:
    case LANG_TOK_KW_CONTINUE: {
      LangStmtKind kind = tok->kind == LANG_TOK_KW_BREAK ? LANG_STMT_BREAK
                                                         : LANG_STMT_CONTINUE;
      advance(p);
      const char *label = NULL;
      if (check(p, LANG_TOK_IDENT)) {
        const LangToken *lt = advance(p);
        label = copy_token_text(p, lt);
        if (label == NULL) {
          break;
        }
      }
      const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
      if (semi == NULL) {
        break;
      }
      LangStmt *st =
          new_stmt(p, kind, span_join(tok_span(tok), tok_span(semi)));
      if (st == NULL) {
        break;
      }
      st->as.break_continue.label = label;
      result = st;
      break;
    }
    case LANG_TOK_KW_DEFER:
    case LANG_TOK_KW_ERRDEFER: {
      int is_err = tok->kind == LANG_TOK_KW_ERRDEFER ? 1 : 0;
      advance(p);
      LangBlock *body = parse_block(p);
      if (body == NULL) {
        break;
      }
      LangStmt *st = new_stmt(p, LANG_STMT_DEFER,
                              span_join(tok_span(tok), body->span));
      if (st == NULL) {
        break;
      }
      st->as.defer_stmt.body = body;
      st->as.defer_stmt.is_errdefer = is_err;
      result = st;
      break;
    }
    case LANG_TOK_KW_UNCHECKED: {
      advance(p);
      const char *reason = parse_unchecked_reason(p, "block");
      if (reason == NULL) {
        break;
      }
      LangExpr *requires = NULL;
      if (tok_is_ident(p, peek(p), "requires")) {
        advance(p);
        requires = parse_expr(p);
        if (requires == NULL) {
          break;
        }
      }
      p->unchecked_depth++;
      LangExpr *body_requires = NULL;
      LangBlock *body = parse_block_impl(p, &body_requires);
      p->unchecked_depth--;
      if (body == NULL) {
        break;
      }
      if (requires != NULL && body_requires != NULL) {
        parse_error_at(p, tok, "E0001",
                       "unchecked block has more than one requires clause");
        break;
      }
      if (body_requires != NULL) {
        requires = body_requires;
      }
      LangStmt *st = new_stmt(p, LANG_STMT_UNCHECKED,
                              span_join(tok_span(tok), body->span));
      if (st == NULL) {
        break;
      }
      st->as.unchecked_stmt.reason = reason;
      st->as.unchecked_stmt.requires = requires;
      st->as.unchecked_stmt.body = body;
      result = st;
      break;
    }
    case LANG_TOK_KW_MATCH: {
      advance(p);
      LangExpr *scrut = parse_expr(p);
      if (scrut == NULL) {
        break;
      }
      if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
        break;
      }
      LangMatchArm *arms = NULL;
      size_t n_arms = 0;
      size_t cap = 0;
      while (!check(p, LANG_TOK_RBRACE) && !check(p, LANG_TOK_EOF) &&
             !p->failed) {
        LangPattern pat = parse_pattern(p);
        if (p->failed) {
          break;
        }
        p_lex_enter(p);
        p_lex_push_pattern(p, &pat);
        LangExpr *guard = NULL;
        if (match(p, LANG_TOK_KW_IF)) {
          guard = parse_expr(p);
          if (guard == NULL) {
            break;
          }
        }
        if (expect_tok(p, LANG_TOK_FATARROW, "'=>'") == NULL) {
          break;
        }
        LangBlock *body = NULL;
        LangExpr *expr = NULL;
        LangSpan arm_end;
        if (check(p, LANG_TOK_LBRACE)) {
          body = parse_block(p);
          if (body == NULL) {
            break;
          }
          arm_end = body->span;
        } else {
          expr = parse_expr(p);
          if (expr == NULL) {
            break;
          }
          arm_end = expr->span;
        }
        (void)match(p, LANG_TOK_COMMA);
        LangMatchArm arm;
        memset(&arm, 0, sizeof(arm));
        arm.pattern = pat;
        arm.guard = guard;
        arm.block = body;
        arm.expr = expr;
        arm.span = span_join(pat.span, arm_end);
        LangMatchArm *grown =
            (LangMatchArm *)p_grow(p, arms, &cap, sizeof(*arms), n_arms + 1u);
        if (grown == NULL) {
          break;
        }
        arms = grown;
        arms[n_arms++] = arm;
        p_lex_leave(p);
      }
      if (p->failed) {
        free(arms);
        break;
      }
      if (check(p, LANG_TOK_EOF)) {
        parse_error_at(p, peek(p), "E0001",
                       "unterminated match, expected '}'");
        free(arms);
        break;
      }
      const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
      if (rb == NULL) {
        free(arms);
        break;
      }
      LangStmt *st = new_stmt(
          p, LANG_STMT_MATCH,
          span_join(tok_span(tok), tok_span(rb)));
      if (st == NULL) {
        free(arms);
        break;
      }
      if (n_arms > 0) {
        st->as.match_stmt.arms =
            (LangMatchArm *)p_copy_array(p, arms, n_arms, sizeof(*arms));
        if (st->as.match_stmt.arms == NULL) {
          free(arms);
          break;
        }
      }
      free(arms);
      st->as.match_stmt.scrutinee = scrut;
      st->as.match_stmt.n_arms = n_arms;
      result = st;
      break;
    }
    case LANG_TOK_SEMI:
      parse_error_at(p, tok, "E0002", "unexpected token ';'");
      break;
    default: {
      if (tok_is_ident(p, tok, "goto")) {
        parse_error_at(p, tok, "E0001",
                       "goto is deferred and not supported by the grammar");
        break;
      }
      if (tok_is_ident(p, tok, "scope") &&
          peek_at(p, 1)->kind == LANG_TOK_LBRACE) {
        advance(p); /* contextual `scope` */
        LangBlock *body = parse_block(p);
        if (body == NULL) {
          break;
        }
        LangStmt *st = new_stmt(
            p, LANG_STMT_SCOPE, span_join(tok_span(tok), body->span));
        if (st == NULL) {
          break;
        }
        st->as.scope_stmt.body = body;
        result = st;
        break;
      }
      if (looks_like_local_decl(p)) {
        LangType *type = parse_type(p);
        if (type == NULL) {
          break;
        }
        const LangToken *name_tok = peek(p);
        const char *name = expect_ident(p, "variable name");
        if (name == NULL) {
          break;
        }
        LangExpr *init = NULL;
        if (match(p, LANG_TOK_EQ)) {
          init = parse_expr(p);
          if (init == NULL) {
            break;
          }
        }
        const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
        if (semi == NULL) {
          break;
        }
        LangStmt *st = new_stmt(
            p, LANG_STMT_LOCAL,
            span_join(type->span, tok_span(semi)));
        if (st == NULL) {
          break;
        }
        st->as.local.type = type;
        st->as.local.name = name;
        st->as.local.name_span = tok_span(name_tok);
        st->as.local.init = init;
        p_lex_push(p, name);
        result = st;
        break;
      }
      if (tok->kind == LANG_TOK_KW_ELSE ||
          tok->kind == LANG_TOK_KW_FN ||
          tok->kind == LANG_TOK_KW_STRUCT ||
          tok->kind == LANG_TOK_KW_ENUM) {
        parse_error_at(p, tok, "E0002", "unexpected token %s",
                       lang_token_kind_name(tok->kind));
        break;
      }
      LangExpr *expr = parse_expr(p);
      if (expr == NULL) {
        break;
      }
      const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
      if (semi == NULL) {
        break;
      }
      LangStmt *st = new_stmt(p, LANG_STMT_EXPR,
                              span_join(expr->span, tok_span(semi)));
      if (st == NULL) {
        break;
      }
      st->as.expr_stmt.expr = expr;
      result = st;
      break;
    }
  }
  depth_pop(p);
  return result;
}

/* Parse a parenthesized payload pattern list after '(' has been consumed.
 * An empty list `()` yields zero sub-patterns. */
static int parse_pattern_list(Parser *p, LangPattern **out_pats,
                              size_t *out_n) {
  *out_pats = NULL;
  *out_n = 0;
  if (match(p, LANG_TOK_RPAREN)) {
    return 1;
  }
  LangPattern *subs = NULL;
  size_t n = 0;
  size_t cap = 0;
  for (;;) {
    LangPattern sub = parse_pattern(p);
    if (p->failed) {
      free(subs);
      return 0;
    }
    LangPattern *grown = (LangPattern *)p_grow(p, subs, &cap, sizeof(*subs),
                                               n + 1u);
    if (grown == NULL) {
      free(subs);
      return 0;
    }
    subs = grown;
    subs[n++] = sub;
    if (match(p, LANG_TOK_COMMA)) {
      if (match(p, LANG_TOK_RPAREN)) {
        break;
      }
      continue;
    }
    if (expect_tok(p, LANG_TOK_RPAREN, "')'") == NULL) {
      free(subs);
      return 0;
    }
    break;
  }
  LangPattern *copy =
      (LangPattern *)p_copy_array(p, subs, n, sizeof(*subs));
  free(subs);
  if (copy == NULL && !p->failed) {
    parse_oom(p);
  }
  if (p->failed) {
    return 0;
  }
  *out_pats = copy;
  *out_n = n;
  return 1;
}

static LangPattern parse_pattern(Parser *p) {
  LangPattern pat;
  memset(&pat, 0, sizeof(pat));
  if (p->failed) {
    return pat;
  }
  const LangToken *tok = peek(p);
  if (tok_is_ident(p, tok, "_")) {
    advance(p);
    pat.kind = LANG_PAT_WILD;
    pat.span = tok_span(tok);
    return pat;
  }
  if (tok->kind == LANG_TOK_KW_TRUE || tok->kind == LANG_TOK_KW_FALSE) {
    advance(p);
    pat.kind = LANG_PAT_BOOL;
    pat.span = tok_span(tok);
    pat.bool_value = tok->kind == LANG_TOK_KW_TRUE ? 1 : 0;
    return pat;
  }
  if (tok->kind == LANG_TOK_INT) {
    advance(p);
    pat.kind = LANG_PAT_INT;
    pat.span = tok_span(tok);
    pat.int_value = tok->int_value;
    pat.int_suffix = tok->int_suffix;
    return pat;
  }
  if (tok->kind == LANG_TOK_FLOAT) {
    advance(p);
    pat.kind = LANG_PAT_FLOAT;
    pat.span = tok_span(tok);
    pat.float_suffix = tok->float_suffix;
    size_t off = (size_t)tok->offset;
    size_t len = (size_t)tok->length;
    if (p->src != NULL && off <= p->src_len && len <= p->src_len - off &&
        len < 128u) {
      char buf[128];
      size_t out = 0;
      for (size_t i = 0; i < len; i++) {
        if (p->src[off + i] != '_') {
          buf[out++] = p->src[off + i];
        }
      }
      buf[out] = '\0';
      pat.float_value = strtod(buf, NULL);
      if (tok->float_suffix == LANG_FLOAT_SUFFIX_F32) {
        pat.float_value = (double)(float)pat.float_value;
      }
    }
    return pat;
  }
  if (tok->kind == LANG_TOK_STRING) {
    size_t slen = 0;
    const char *decoded = decode_string_token(p, tok, &slen);
    if (decoded == NULL) {
      return pat;
    }
    if (tok->is_byte_string) {
      parse_error_at(p, tok, "E0001",
                     "byte strings are not supported in patterns");
      return pat;
    }
    advance(p);
    pat.kind = LANG_PAT_STRING;
    pat.span = tok_span(tok);
    pat.string_data = decoded;
    pat.string_length = slen;
    pat.string_is_byte = 0;
    return pat;
  }
  if (tok->kind == LANG_TOK_IDENT) {
    if (peek_at(p, 1)->kind == LANG_TOK_COLONCOLON) {
      LangNamePath path = parse_path(p);
      if (p->failed) {
        return pat;
      }
      pat.kind = LANG_PAT_PATH;
      pat.path = path;
      pat.span = path.span;
      if (match(p, LANG_TOK_LPAREN)) {
        LangPattern *subs = NULL;
        size_t n_subs = 0;
        if (!parse_pattern_list(p, &subs, &n_subs)) {
          return pat;
        }
        pat.subpatterns = subs;
        pat.n_subpatterns = n_subs;
      }
      return pat;
    }
    if (peek_at(p, 1)->kind == LANG_TOK_LPAREN) {
      advance(p); /* struct name */
      const char *sname = copy_token_text(p, tok);
      if (sname == NULL) {
        return pat;
      }
      advance(p); /* '(' */
      LangPattern *subs = NULL;
      size_t n_subs = 0;
      if (!parse_pattern_list(p, &subs, &n_subs)) {
        return pat;
      }
      pat.kind = LANG_PAT_STRUCT;
      pat.name = sname;
      pat.span = tok_span(tok);
      if (n_subs > 0) {
        pat.span = span_join(pat.span, subs[n_subs - 1u].span);
      }
      pat.subpatterns = subs;
      pat.n_subpatterns = n_subs;
      return pat;
    }
    advance(p);
    const char *name = copy_token_text(p, tok);
    if (name == NULL) {
      return pat;
    }
    pat.kind = LANG_PAT_IDENT;
    pat.name = name;
    pat.span = tok_span(tok);
    return pat;
  }
  if (tok->kind == LANG_TOK_LPAREN) {
    const LangToken *lp = advance(p);
    if (check(p, LANG_TOK_RPAREN)) {
      parse_error_at(p, peek(p), "E0001",
                     "empty tuple pattern is not supported");
      return pat;
    }
    LangPattern *subs = NULL;
    size_t n_subs = 0;
    size_t cap_subs = 0;
    for (;;) {
      LangPattern sub = parse_pattern(p);
      if (p->failed) {
        free(subs);
        return pat;
      }
      LangPattern *grown = (LangPattern *)p_grow(
          p, subs, &cap_subs, sizeof(*subs), n_subs + 1u);
      if (grown == NULL) {
        free(subs);
        return pat;
      }
      subs = grown;
      subs[n_subs++] = sub;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, LANG_TOK_RPAREN)) {
          break;
        }
        continue;
      }
      break;
    }
    const LangToken *rp = expect_tok(p, LANG_TOK_RPAREN, "')'");
    if (rp == NULL) {
      free(subs);
      return pat;
    }
    if (n_subs < 2) {
      parse_error_at(p, lp, "E0001",
                     "single-element tuple patterns are not supported");
      free(subs);
      return pat;
    }
    pat.kind = LANG_PAT_TUPLE;
    pat.span = span_join(tok_span(lp), tok_span(rp));
    pat.subpatterns =
        (LangPattern *)p_copy_array(p, subs, n_subs, sizeof(*subs));
    if (pat.subpatterns == NULL) {
      free(subs);
      return pat;
    }
    free(subs);
    pat.n_subpatterns = n_subs;
    return pat;
  }
  parse_error_at(p, tok, "E0001", "expected pattern, found %s",
                 lang_token_kind_name(tok->kind));
  return pat;
}

/* ---- items ------------------------------------------------------------ */

static LangItem *new_item(Parser *p, LangItemKind kind, LangSpan span) {
  LangItem *it = (LangItem *)p_alloc(p, sizeof(LangItem));
  if (it == NULL) {
    return NULL;
  }
  it->kind = kind;
  it->span = span;
  return it;
}

static LangType *parse_return_type(Parser *p) {
  if (match(p, LANG_TOK_ARROW)) {
    return parse_type(p);
  }
  return NULL;
}

/* Parse an optional contextual effect clause `needs { A, B }` or
 * `provide { A, B }`. Sets *matched when the contextual keyword was present.
 * Returns 1 on success (including absent clause), 0 on syntax/OOM error. */
static int parse_effect_clause(Parser *p, const char *kw, LangNamePath **out,
                               size_t *out_n, int *matched,
                               LangSpan *out_span) {
  *out = NULL;
  *out_n = 0;
  *matched = 0;
  if (!match_contextual(p, kw)) {
    return 1;
  }
  *matched = 1;
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    return 0;
  }
  LangNamePath *list = NULL;
  size_t n = 0;
  size_t cap = 0;
  if (!check(p, LANG_TOK_RBRACE)) {
    for (;;) {
      LangNamePath np = parse_path(p);
      if (p->failed) {
        free(list);
        return 0;
      }
      LangNamePath *grown = (LangNamePath *)p_grow(
          p, list, &cap, sizeof(*list), n + 1u);
      if (grown == NULL) {
        free(list);
        return 0;
      }
      list = grown;
      list[n++] = np;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, LANG_TOK_RBRACE)) {
          break;
        }
        continue;
      }
      break;
    }
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(list);
    return 0;
  }
  if (out_span != NULL) {
    *out_span = tok_span(rb);
  }
  if (n > 0) {
    *out = list;
    *out_n = n;
  } else {
    free(list);
  }
  return 1;
}

/* Parse an optional `provide { Service [= Provider], ... }` clause. Bare
 * labels mark a service available for call checking; bindings select the
 * compile-time provider implementation used for operation calls in the
 * declaration. */
static int parse_provide_clause(Parser *p, LangEffectProvide **out,
                                size_t *out_n, int *matched,
                                LangSpan *out_span) {
  *out = NULL;
  *out_n = 0;
  *matched = 0;
  if (!match_contextual(p, "provide")) {
    return 1;
  }
  *matched = 1;
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    return 0;
  }
  LangEffectProvide *list = NULL;
  size_t n = 0;
  size_t cap = 0;
  if (!check(p, LANG_TOK_RBRACE)) {
    for (;;) {
      const LangToken *start = peek(p);
      LangNamePath service = parse_path(p);
      if (p->failed) {
        free(list);
        return 0;
      }
      LangEffectProvide entry;
      memset(&entry, 0, sizeof(entry));
      entry.service = service;
      entry.span = service.span;
      if (match(p, LANG_TOK_EQ)) {
        LangNamePath provider = parse_path(p);
        if (p->failed) {
          free(list);
          return 0;
        }
        entry.provider = provider;
        entry.has_provider = 1;
        entry.span = span_join(service.span, provider.span);
      }
      (void)start;
      LangEffectProvide *grown = (LangEffectProvide *)p_grow(
          p, list, &cap, sizeof(*list), n + 1u);
      if (grown == NULL) {
        free(list);
        return 0;
      }
      list = grown;
      list[n++] = entry;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, LANG_TOK_RBRACE)) {
          break;
        }
        continue;
      }
      break;
    }
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(list);
    return 0;
  }
  if (out_span != NULL) {
    *out_span = tok_span(rb);
  }
  if (n > 0) {
    *out = list;
    *out_n = n;
  } else {
    free(list);
  }
  return 1;
}

static LangItem *parse_fn_item(Parser *p, int is_pub, LangToken start_tok,
                               int signature_only) {
  if (expect_tok(p, LANG_TOK_KW_FN, "'fn'") == NULL) {
    return NULL;
  }
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "function name");
  if (name == NULL) {
    return NULL;
  }
  size_t n_generics = 0;
  LangGenericParam *generics = parse_generics(p, &n_generics);
  if (p->failed) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_LPAREN, "'('") == NULL) {
    return NULL;
  }
  size_t n_params = 0;
  LangParam *params = parse_params(p, &n_params);
  if (p->failed) {
    return NULL;
  }
  const LangToken *rp = expect_tok(p, LANG_TOK_RPAREN, "')'");
  if (rp == NULL) {
    return NULL;
  }
  size_t lex_saved = p->n_lex_names;
  unsigned lex_depth_saved = p->lex_depth;
  unsigned generic_saved = p->generic_context;
  if (n_generics > 0) {
    p->generic_context++;
  }
  for (size_t i = 0; i < n_params; i++) {
    p_lex_push(p, params[i].name);
  }
  LangType *ret = parse_return_type(p);
  if (p->failed) {
    return NULL;
  }
  int has_error_set = 0;
  LangNamePath *error_set = NULL;
  size_t n_error_set = 0;
  LangSpan end_span = ret != NULL ? ret->span : tok_span(rp);
  if (tok_is_ident(p, peek(p), "fails")) {
    advance(p);
    has_error_set = 1;
    if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
      return NULL;
    }
    if (check(p, LANG_TOK_RBRACE)) {
      parse_error_at(p, peek(p), "E0200",
                     "error-set annotation 'fails' requires at least one "
                     "error type");
      return NULL;
    }
    size_t cap_e = 0;
    for (;;) {
      const LangToken *estart = peek(p);
      LangNamePath ep = parse_path(p);
      if (p->failed) {
        free(error_set);
        return NULL;
      }
      LangNamePath *grown =
          (LangNamePath *)p_grow(p, error_set, &cap_e, sizeof(*error_set),
                                 n_error_set + 1u);
      if (grown == NULL) {
        free(error_set);
        return NULL;
      }
      error_set = grown;
      error_set[n_error_set++] = ep;
      (void)estart;
      if (match(p, LANG_TOK_COMMA)) {
        if (check(p, LANG_TOK_RBRACE)) {
          break;
        }
        continue;
      }
      break;
    }
    const LangToken *erb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
    if (erb == NULL) {
      free(error_set);
      return NULL;
    }
    end_span = tok_span(erb);
  }
  LangNamePath *needs = NULL;
  size_t n_needs = 0;
  LangEffectProvide *provides = NULL;
  size_t n_provides = 0;
  int seen_needs = 0;
  if (!parse_effect_clause(p, "needs", &needs, &n_needs, &seen_needs,
                           &end_span)) {
    return NULL;
  }
  int seen_provides = 0;
  if (!parse_provide_clause(p, &provides, &n_provides, &seen_provides,
                            &end_span)) {
    free(needs);
    return NULL;
  }
  if (!seen_needs) {
    if (!parse_effect_clause(p, "needs", &needs, &n_needs, &seen_needs,
                             &end_span)) {
      free(provides);
      return NULL;
    }
  }
  (void)seen_provides;
  LangContractClause *contracts = NULL;
  size_t n_contracts = 0;
  size_t cap_c = 0;
  while (tok_is_ident(p, peek(p), "requires") ||
         tok_is_ident(p, peek(p), "ensures") ||
         tok_is_ident(p, peek(p), "invariant") ||
         tok_is_ident(p, peek(p), "decreases")) {
    const LangToken *kw_tok = advance(p);
    const char *kw = copy_token_text(p, kw_tok);
    if (kw == NULL) {
      free(needs);
      free(provides);
      free(contracts);
      return NULL;
    }
    LangExpr *ce = parse_expr(p);
    if (ce == NULL) {
      free(needs);
      free(provides);
      free(contracts);
      return NULL;
    }
    LangContractClause *grown = (LangContractClause *)p_grow(
        p, contracts, &cap_c, sizeof(*contracts), n_contracts + 1u);
    if (grown == NULL) {
      free(needs);
      free(provides);
      free(contracts);
      return NULL;
    }
    contracts = grown;
    contracts[n_contracts].keyword = kw;
    contracts[n_contracts].span = span_join(tok_span(kw_tok), ce->span);
    contracts[n_contracts].expr = ce;
    n_contracts++;
    end_span = ce->span;
  }
  LangBlock *body = NULL;
  if (signature_only) {
    if (check(p, LANG_TOK_LBRACE)) {
      body = parse_block(p);
      if (body == NULL) {
        free(needs);
        free(provides);
        free(contracts);
        return NULL;
      }
      end_span = body->span;
    } else {
      const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
      if (semi == NULL) {
        free(needs);
        free(provides);
        free(contracts);
        return NULL;
      }
      end_span = tok_span(semi);
    }
  } else {
    body = parse_block(p);
    if (body == NULL) {
      free(needs);
      free(provides);
      free(contracts);
      return NULL;
    }
    end_span = body->span;
  }
  LangSpan stored_needs_span = end_span;
  LangItem *it = new_item(p, LANG_ITEM_FN,
                          span_join(tok_span(&start_tok),
                                    stored_needs_span));
  if (it == NULL) {
    free(needs);
    free(provides);
    free(contracts);
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->generics = generics;
  it->n_generics = n_generics;
  it->as.fn.params = params;
  it->as.fn.n_params = n_params;
  it->as.fn.return_type = ret;
  it->as.fn.has_error_set = has_error_set;
  if (n_error_set > 0) {
    LangNamePath *stored = (LangNamePath *)p_copy_array(
        p, error_set, n_error_set, sizeof(*error_set));
    if (stored == NULL) {
      free(error_set);
      free(needs);
      free(provides);
      free(contracts);
      return NULL;
    }
    it->as.fn.error_set = stored;
  }
  it->as.fn.n_error_set = n_error_set;
  free(error_set);
  if (n_needs > 0) {
    LangNamePath *stored =
        (LangNamePath *)p_copy_array(p, needs, n_needs, sizeof(*needs));
    if (stored == NULL) {
      free(needs);
      free(provides);
      free(contracts);
      return NULL;
    }
    it->as.fn.needs = stored;
  }
  it->as.fn.n_needs = n_needs;
  free(needs);
  if (n_provides > 0) {
    LangEffectProvide *stored =
        (LangEffectProvide *)p_copy_array(p, provides, n_provides,
                                          sizeof(*provides));
    if (stored == NULL) {
      free(provides);
      free(contracts);
      return NULL;
    }
    it->as.fn.provides = stored;
  }
  it->as.fn.n_provides = n_provides;
  free(provides);
  if (n_contracts > 0) {
    LangContractClause *stored = (LangContractClause *)p_copy_array(
        p, contracts, n_contracts, sizeof(*contracts));
    if (stored == NULL) {
      free(contracts);
      return NULL;
    }
    it->as.fn.contracts = stored;
  }
  it->as.fn.n_contracts = n_contracts;
  free(contracts);
  it->as.fn.body = body;
  p->n_lex_names = lex_saved;
  p->lex_depth = lex_depth_saved;
  p->generic_context = generic_saved;
  return it;
}

static LangItem *parse_struct_item(Parser *p, int is_pub,
                                   LangToken start_tok) {
  advance(p); /* struct */
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "struct name");
  if (name == NULL) {
    return NULL;
  }
  size_t n_generics = 0;
  LangGenericParam *generics = parse_generics(p, &n_generics);
  if (p->failed) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    return NULL;
  }
  LangField *fields = NULL;
  size_t n_fields = 0;
  size_t cap = 0;
  while (!check(p, LANG_TOK_RBRACE) && !check(p, LANG_TOK_EOF) &&
         !p->failed) {
    const LangToken *fname_tok = peek(p);
    const char *fname = expect_ident(p, "field name");
    if (fname == NULL) {
      free(fields);
      return NULL;
    }
    if (expect_tok(p, LANG_TOK_COLON, "':'") == NULL) {
      free(fields);
      return NULL;
    }
    LangType *ftype = parse_type(p);
    if (ftype == NULL) {
      free(fields);
      return NULL;
    }
    LangField field;
    memset(&field, 0, sizeof(field));
    field.name = fname;
    field.span = span_join(tok_span(fname_tok), ftype->span);
    field.type = ftype;
    LangField *grown =
        (LangField *)p_grow(p, fields, &cap, sizeof(*fields), n_fields + 1u);
    if (grown == NULL) {
      free(fields);
      return NULL;
    }
    fields = grown;
    fields[n_fields++] = field;
    if (match(p, LANG_TOK_COMMA) || match(p, LANG_TOK_SEMI)) {
      continue;
    }
    /* Commas between fields are optional in grammar.ebnf. */
    if (!check(p, LANG_TOK_RBRACE) && peek(p)->kind != LANG_TOK_IDENT) {
      parse_error_at(p, peek(p), "E0001",
                     "expected ',' or '}' after struct field, found %s",
                     lang_token_kind_name(peek(p)->kind));
      free(fields);
      return NULL;
    }
  }
  if (check(p, LANG_TOK_EOF)) {
    parse_error_at(p, peek(p), "E0001",
                   "unterminated struct, expected '}'");
    free(fields);
    return NULL;
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(fields);
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_STRUCT,
                          span_join(tok_span(&start_tok), tok_span(rb)));
  if (it == NULL) {
    free(fields);
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->generics = generics;
  it->n_generics = n_generics;
  if (n_fields > 0) {
    it->as.struct_decl.fields =
        (LangField *)p_copy_array(p, fields, n_fields, sizeof(*fields));
    if (it->as.struct_decl.fields == NULL) {
      free(fields);
      return NULL;
    }
  }
  free(fields);
  it->as.struct_decl.n_fields = n_fields;
  return it;
}

static LangItem *parse_enum_item(Parser *p, int is_pub,
                                 LangToken start_tok) {
  advance(p); /* enum */
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "enum name");
  if (name == NULL) {
    return NULL;
  }
  size_t n_generics = 0;
  LangGenericParam *generics = parse_generics(p, &n_generics);
  if (p->failed) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    return NULL;
  }
  LangVariant *variants = NULL;
  size_t n_variants = 0;
  size_t cap = 0;
  while (!check(p, LANG_TOK_RBRACE) && !check(p, LANG_TOK_EOF) &&
         !p->failed) {
    const LangToken *vname_tok = peek(p);
    const char *vname = expect_ident(p, "enum variant name");
    if (vname == NULL) {
      free(variants);
      return NULL;
    }
    LangVariant var;
    memset(&var, 0, sizeof(var));
    var.name = vname;
    var.span = tok_span(vname_tok);
    if (match(p, LANG_TOK_LPAREN)) {
      LangType **payload = NULL;
      size_t np = 0;
      size_t pcap = 0;
      if (!check(p, LANG_TOK_RPAREN)) {
        for (;;) {
          LangType *pt = parse_type(p);
          if (pt == NULL) {
            free(payload);
            free(variants);
            return NULL;
          }
          LangType **grown = (LangType **)p_grow(p, payload, &pcap,
                                                 sizeof(*payload), np + 1u);
          if (grown == NULL) {
            free(payload);
            free(variants);
            return NULL;
          }
          payload = grown;
          payload[np++] = pt;
          if (match(p, LANG_TOK_COMMA)) {
            if (check(p, LANG_TOK_RPAREN)) {
              break;
            }
            continue;
          }
          break;
        }
      }
      const LangToken *rp = expect_tok(p, LANG_TOK_RPAREN, "')'");
      if (rp == NULL) {
        free(payload);
        free(variants);
        return NULL;
      }
      var.span = span_join(tok_span(vname_tok), tok_span(rp));
      if (np > 0) {
        var.payload =
            (LangType **)p_copy_array(p, payload, np, sizeof(*payload));
        if (var.payload == NULL) {
          free(payload);
          free(variants);
          return NULL;
        }
      }
      free(payload);
      var.n_payload = np;
    }
    LangVariant *grown = (LangVariant *)p_grow(p, variants, &cap,
                                               sizeof(*variants),
                                               n_variants + 1u);
    if (grown == NULL) {
      free(variants);
      return NULL;
    }
    variants = grown;
    variants[n_variants++] = var;
    if (match(p, LANG_TOK_COMMA)) {
      continue;
    }
    /* Commas between variants are optional in grammar.ebnf. */
    if (!check(p, LANG_TOK_RBRACE) && peek(p)->kind != LANG_TOK_IDENT) {
      parse_error_at(p, peek(p), "E0001",
                     "expected ',' or '}' after enum variant, found %s",
                     lang_token_kind_name(peek(p)->kind));
      free(variants);
      return NULL;
    }
  }
  if (check(p, LANG_TOK_EOF)) {
    parse_error_at(p, peek(p), "E0001", "unterminated enum, expected '}'");
    free(variants);
    return NULL;
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(variants);
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_ENUM,
                          span_join(tok_span(&start_tok), tok_span(rb)));
  if (it == NULL) {
    free(variants);
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->generics = generics;
  it->n_generics = n_generics;
  if (n_variants > 0) {
    it->as.enum_decl.variants = (LangVariant *)p_copy_array(
        p, variants, n_variants, sizeof(*variants));
    if (it->as.enum_decl.variants == NULL) {
      free(variants);
      return NULL;
    }
  }
  free(variants);
  it->as.enum_decl.n_variants = n_variants;
  return it;
}

static LangItem *parse_type_item(Parser *p, int is_pub, LangToken start_tok) {
  advance(p); /* type */
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "type name");
  if (name == NULL) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_EQ, "'='") == NULL) {
    return NULL;
  }
  LangType *type = parse_type(p);
  if (type == NULL) {
    return NULL;
  }
  LangSpan end_span = type->span;
  if (match(p, LANG_TOK_KW_WHERE)) {
    LangExpr *pred = parse_expr(p);
    if (pred == NULL) {
      return NULL;
    }
    end_span = pred->span;
  }
  const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
  if (semi == NULL) {
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_TYPE,
                          span_join(tok_span(&start_tok), tok_span(semi)));
  if (it == NULL) {
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->as.type_decl.type = type;
  (void)end_span;
  return it;
}

static LangItem *parse_const_item(Parser *p, int is_pub, LangToken start_tok,
                                  LangItemKind kind) {
  advance(p); /* const / global */
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "constant name");
  if (name == NULL) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_COLON, "':'") == NULL) {
    return NULL;
  }
  LangType *type = parse_type(p);
  if (type == NULL) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_EQ, "'='") == NULL) {
    return NULL;
  }
  LangExpr *init = parse_expr(p);
  if (init == NULL) {
    return NULL;
  }
  const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
  if (semi == NULL) {
    return NULL;
  }
  LangItem *it = new_item(
      p, kind, span_join(tok_span(&start_tok), tok_span(semi)));
  if (it == NULL) {
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->as.const_decl.type = type;
  it->as.const_decl.init = init;
  return it;
}

static LangItem *parse_test_item(Parser *p, int is_pub, LangToken start_tok) {
  advance(p); /* test */
  const char *test_name = NULL;
  LangSpan name_span = tok_span(&start_tok);
  if (check(p, LANG_TOK_STRING)) {
    const LangToken *name_tok = advance(p);
    name_span = tok_span(name_tok);
    size_t name_len = 0;
    test_name = decode_string_token(p, name_tok, &name_len);
    if (test_name == NULL) {
      return NULL;
    }
  } else {
    /* Optional name: synthesize a deterministic source-position name. */
    char auto_name[48];
    (void)snprintf(auto_name, sizeof(auto_name), "test_%u", start_tok.line);
    test_name = lang_arena_strndup(p->arena, auto_name,
                                   strlen(auto_name));
    if (test_name == NULL) {
      parse_oom(p);
      return NULL;
    }
  }
  LangParam *params = NULL;
  size_t n_params = 0;
  if (match(p, LANG_TOK_LPAREN)) {
    params = parse_params(p, &n_params);
    if (p->failed) {
      return NULL;
    }
    if (expect_tok(p, LANG_TOK_RPAREN, "')'") == NULL) {
      return NULL;
    }
  }
  LangType *return_type = parse_return_type(p);
  if (p->failed) {
    return NULL;
  }
  size_t test_lex_saved = p->n_lex_names;
  unsigned test_depth_saved = p->lex_depth;
  for (size_t i = 0; i < n_params; i++) {
    p_lex_push(p, params[i].name);
  }
  LangNamePath *needs = NULL;
  size_t n_needs = 0;
  LangEffectProvide *provides = NULL;
  size_t n_provides = 0;
  int seen_needs = 0;
  int seen_provides = 0;
  LangSpan effect_span;
  memset(&effect_span, 0, sizeof(effect_span));
  if (!parse_effect_clause(p, "needs", &needs, &n_needs, &seen_needs,
                           &effect_span) ||
      !parse_provide_clause(p, &provides, &n_provides, &seen_provides,
                            &effect_span) ||
      (!seen_needs &&
       !parse_effect_clause(p, "needs", &needs, &n_needs, &seen_needs,
                            &effect_span))) {
    free(needs);
    free(provides);
    return NULL;
  }
  LangBlock *body = parse_block(p);
  if (body == NULL) {
    free(needs);
    free(provides);
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_TEST,
                          span_join(tok_span(&start_tok), body->span));
  if (it == NULL) {
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = test_name;
  it->name_span = name_span;
  it->as.test_decl.test_name = test_name;
  it->as.test_decl.params = params;
  it->as.test_decl.n_params = n_params;
  it->as.test_decl.return_type = return_type;
  if (n_needs > 0) {
    LangNamePath *stored =
        (LangNamePath *)p_copy_array(p, needs, n_needs, sizeof(*needs));
    if (stored == NULL) {
      free(needs);
      free(provides);
      return NULL;
    }
    it->as.test_decl.needs = stored;
  }
  it->as.test_decl.n_needs = n_needs;
  if (n_provides > 0) {
    LangEffectProvide *stored =
        (LangEffectProvide *)p_copy_array(p, provides, n_provides,
                                          sizeof(*provides));
    if (stored == NULL) {
      free(needs);
      free(provides);
      return NULL;
    }
    it->as.test_decl.provides = stored;
  }
  it->as.test_decl.n_provides = n_provides;
  free(needs);
  free(provides);
  it->as.test_decl.body = body;
  p->n_lex_names = test_lex_saved;
  p->lex_depth = test_depth_saved;
  return it;
}

static LangItem *parse_extern_item(Parser *p, int is_pub,
                                   LangToken start_tok) {
  advance(p); /* extern (contextual) */
  const LangToken *str_tok = expect_tok(p, LANG_TOK_STRING, "extern ABI string");
  if (str_tok == NULL) {
    return NULL;
  }
  if (str_tok->is_interpolated) {
    parse_error_at(p, str_tok, "E0001",
                   "interpolated string is only allowed as an expression");
    return NULL;
  }
  const char *extern_name = copy_token_text(p, str_tok);
  if (extern_name == NULL) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_KW_FN, "'fn'") == NULL) {
    return NULL;
  }
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "function name");
  if (name == NULL) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_LPAREN, "'('") == NULL) {
    return NULL;
  }
  size_t n_params = 0;
  LangParam *params = parse_params(p, &n_params);
  if (p->failed) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_RPAREN, "')'") == NULL) {
    return NULL;
  }
  LangType *ret = parse_return_type(p);
  if (p->failed) {
    return NULL;
  }
  const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
  if (semi == NULL) {
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_EXTERN,
                          span_join(tok_span(&start_tok), tok_span(semi)));
  if (it == NULL) {
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->as.extern_decl.extern_name = extern_name;
  it->as.extern_decl.params = params;
  it->as.extern_decl.n_params = n_params;
  it->as.extern_decl.return_type = ret;
  return it;
}

static LangItem *parse_drop_item(Parser *p, int is_pub,
                                 LangToken start_tok) {
  advance(p); /* drop */
  LangType *type = parse_type(p);
  if (type == NULL) {
    return NULL;
  }
  LangBlock *body = parse_block(p);
  if (body == NULL) {
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_DROP,
                          span_join(tok_span(&start_tok), body->span));
  if (it == NULL) {
    return NULL;
  }
  it->is_pub = is_pub;
  it->as.drop_decl.type = type;
  it->as.drop_decl.body = body;
  return it;
}

static LangItem *parse_trait_item(Parser *p, int is_pub,
                                  LangToken start_tok) {
  advance(p); /* trait */
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "trait name");
  if (name == NULL) {
    return NULL;
  }
  size_t n_generics = 0;
  LangGenericParam *generics = parse_generics(p, &n_generics);
  if (p->failed) {
    return NULL;
  }
  unsigned trait_generic_saved = p->generic_context;
  if (n_generics > 0) {
    p->generic_context++;
  }
  LangBound *supertraits = NULL;
  size_t n_supertraits = 0;
  size_t cap_super = 0;
  if (match(p, LANG_TOK_COLON)) {
    for (;;) {
      LangNamePath sp = parse_path(p);
      if (p->failed) {
        free(supertraits);
        return NULL;
      }
      size_t sp_arg_n = 0;
      LangType **sp_args = parse_type_arg_list(p, &sp_arg_n);
      if (p->failed) {
        free(supertraits);
        return NULL;
      }
      LangBound *grown = (LangBound *)p_grow(
          p, supertraits, &cap_super, sizeof(*supertraits),
          n_supertraits + 1u);
      if (grown == NULL) {
        free(supertraits);
        return NULL;
      }
      supertraits = grown;
      memset(&supertraits[n_supertraits], 0, sizeof(supertraits[n_supertraits]));
      supertraits[n_supertraits].path = sp;
      supertraits[n_supertraits].span = sp.span;
      supertraits[n_supertraits].type_args = sp_args;
      supertraits[n_supertraits].n_type_args = sp_arg_n;
      n_supertraits++;
      if (!match(p, LANG_TOK_PLUS)) {
        break;
      }
    }
  }
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    free(supertraits);
    return NULL;
  }
  LangItem **methods = NULL;
  size_t n_methods = 0;
  size_t cap = 0;
  LangAssocType *assoc = NULL;
  size_t n_assoc = 0;
  size_t cap_assoc = 0;
  while (!check(p, LANG_TOK_RBRACE) && !check(p, LANG_TOK_EOF) &&
         !p->failed) {
    if (check(p, LANG_TOK_KW_TYPE)) {
      advance(p); /* type */
      const LangToken *at = peek(p);
      const char *an = expect_ident(p, "associated type name");
      if (an == NULL ||
          expect_tok(p, LANG_TOK_SEMI, "';'") == NULL) {
        free(supertraits);
        free(methods);
        free(assoc);
        return NULL;
      }
      LangAssocType *grown = (LangAssocType *)p_grow(
          p, assoc, &cap_assoc, sizeof(*assoc), n_assoc + 1u);
      if (grown == NULL) {
        free(supertraits);
        free(methods);
        free(assoc);
        return NULL;
      }
      assoc = grown;
      assoc[n_assoc].name = an;
      assoc[n_assoc].span = tok_span(at);
      assoc[n_assoc].type = NULL;
      n_assoc++;
      continue;
    }
    int m_pub = match(p, LANG_TOK_KW_PUB);
    if (!check(p, LANG_TOK_KW_FN)) {
      parse_error_at(p, peek(p), "E0001",
                     "expected 'fn' or 'type' in trait body, found %s",
                     lang_token_kind_name(peek(p)->kind));
      free(supertraits);
      free(methods);
      free(assoc);
      return NULL;
    }
    LangToken fn_tok = *peek(p);
    LangItem *m = parse_fn_item(p, m_pub, fn_tok, 1);
    if (m == NULL) {
      free(supertraits);
      free(methods);
      free(assoc);
      return NULL;
    }
    LangItem **grown = (LangItem **)p_grow(p, methods, &cap,
                                           sizeof(*methods), n_methods + 1u);
    if (grown == NULL) {
      free(supertraits);
      free(methods);
      free(assoc);
      return NULL;
    }
    methods = grown;
    methods[n_methods++] = m;
  }
  if (check(p, LANG_TOK_EOF)) {
    parse_error_at(p, peek(p), "E0001", "unterminated trait, expected '}'");
    free(supertraits);
    free(methods);
    free(assoc);
    return NULL;
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(supertraits);
    free(methods);
    free(assoc);
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_TRAIT,
                          span_join(tok_span(&start_tok), tok_span(rb)));
  if (it == NULL) {
    free(supertraits);
    free(methods);
    free(assoc);
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->generics = generics;
  it->n_generics = n_generics;
  if (n_supertraits > 0) {
    it->supertraits = (LangBound *)p_copy_array(
        p, supertraits, n_supertraits, sizeof(*supertraits));
    if (it->supertraits == NULL) {
      free(supertraits);
      free(methods);
      free(assoc);
      return NULL;
    }
  }
  free(supertraits);
  it->n_supertraits = n_supertraits;
  if (n_methods > 0) {
    it->as.methods.methods =
        (LangItem **)p_copy_array(p, methods, n_methods, sizeof(*methods));
    if (it->as.methods.methods == NULL) {
      free(methods);
      free(assoc);
      return NULL;
    }
  }
  free(methods);
  it->as.methods.n_methods = n_methods;
  if (n_assoc > 0) {
    it->as.methods.assoc =
        (LangAssocType *)p_copy_array(p, assoc, n_assoc, sizeof(*assoc));
    if (it->as.methods.assoc == NULL) {
      free(assoc);
      return NULL;
    }
  }
  free(assoc);
  it->as.methods.n_assoc = n_assoc;
  p->generic_context = trait_generic_saved;
  return it;
}

static LangItem *parse_impl_item(Parser *p, int is_pub,
                                 LangToken start_tok) {
  advance(p); /* impl */
  size_t n_generics = 0;
  LangGenericParam *generics = parse_generics(p, &n_generics);
  if (p->failed) {
    return NULL;
  }
  unsigned impl_generic_saved = p->generic_context;
  if (n_generics > 0) {
    p->generic_context++;
  }
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "impl target name");
  if (name == NULL) {
    return NULL;
  }
  size_t n_trait_args = 0;
  LangType **trait_args = parse_type_arg_list(p, &n_trait_args);
  if (p->failed) {
    return NULL;
  }
  if (!match(p, LANG_TOK_KW_FOR)) {
    parse_error_at(p, peek(p), "E0001", "expected 'for' in impl, found %s",
                   lang_token_kind_name(peek(p)->kind));
    return NULL;
  }
  LangType *for_type = parse_type(p);
  if (for_type == NULL) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    return NULL;
  }
  LangItem **methods = NULL;
  size_t n_methods = 0;
  size_t cap = 0;
  LangAssocType *assoc = NULL;
  size_t n_assoc = 0;
  size_t cap_assoc = 0;
  while (!check(p, LANG_TOK_RBRACE) && !check(p, LANG_TOK_EOF) &&
         !p->failed) {
    if (check(p, LANG_TOK_KW_TYPE)) {
      advance(p); /* type */
      const LangToken *at = peek(p);
      const char *an = expect_ident(p, "associated type name");
      if (an == NULL || expect_tok(p, LANG_TOK_EQ, "'='") == NULL) {
            free(methods);
        free(assoc);
        return NULL;
      }
      LangType *binding = parse_type(p);
      if (binding == NULL ||
          expect_tok(p, LANG_TOK_SEMI, "';'") == NULL) {
            free(methods);
        free(assoc);
        return NULL;
      }
      LangAssocType *grown = (LangAssocType *)p_grow(
          p, assoc, &cap_assoc, sizeof(*assoc), n_assoc + 1u);
      if (grown == NULL) {
            free(methods);
        free(assoc);
        return NULL;
      }
      assoc = grown;
      assoc[n_assoc].name = an;
      assoc[n_assoc].span = tok_span(at);
      assoc[n_assoc].type = binding;
      n_assoc++;
      continue;
    }
    int m_pub = match(p, LANG_TOK_KW_PUB);
    if (!check(p, LANG_TOK_KW_FN)) {
      parse_error_at(p, peek(p), "E0001",
                     "expected 'fn' or 'type' in impl body, found %s",
                     lang_token_kind_name(peek(p)->kind));
        free(methods);
      free(assoc);
      return NULL;
    }
    LangToken fn_tok = *peek(p);
    LangItem *m = parse_fn_item(p, m_pub, fn_tok, 0);
    if (m == NULL) {
        free(methods);
      free(assoc);
      return NULL;
    }
    LangItem **grown = (LangItem **)p_grow(p, methods, &cap,
                                           sizeof(*methods), n_methods + 1u);
    if (grown == NULL) {
        free(methods);
      free(assoc);
      return NULL;
    }
    methods = grown;
    methods[n_methods++] = m;
  }
  if (check(p, LANG_TOK_EOF)) {
    parse_error_at(p, peek(p), "E0001", "unterminated impl, expected '}'");
    free(methods);
    free(assoc);
    return NULL;
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(methods);
    free(assoc);
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_IMPL,
                          span_join(tok_span(&start_tok), tok_span(rb)));
  if (it == NULL) {
    free(methods);
    free(assoc);
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->generics = generics;
  it->n_generics = n_generics;
  if (n_methods > 0) {
    it->as.methods.methods =
        (LangItem **)p_copy_array(p, methods, n_methods, sizeof(*methods));
    if (it->as.methods.methods == NULL) {
        free(methods);
      free(assoc);
      return NULL;
    }
  }
  free(methods);
  it->as.methods.n_methods = n_methods;
  it->as.methods.for_type = for_type;
  it->as.methods.trait_args = trait_args;
  it->as.methods.n_trait_args = n_trait_args;
  if (n_assoc > 0) {
    it->as.methods.assoc =
        (LangAssocType *)p_copy_array(p, assoc, n_assoc, sizeof(*assoc));
    if (it->as.methods.assoc == NULL) {
      free(assoc);
      return NULL;
    }
  }
  free(assoc);
  it->as.methods.n_assoc = n_assoc;
  p->generic_context = impl_generic_saved;
  return it;
}

static LangItem *parse_service_item(Parser *p, int is_pub,
                                    LangToken start_tok) {
  advance(p); /* contextual `service` */
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "service name");
  if (name == NULL) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    return NULL;
  }
  LangItem **methods = NULL;
  size_t n_methods = 0;
  size_t cap = 0;
  while (!check(p, LANG_TOK_RBRACE) && !p->failed) {
    LangToken mtok = *peek(p);
    if (!check(p, LANG_TOK_KW_FN)) {
      parse_error_at(p, peek(p), "E0002",
                     "expected service operation 'fn' or '}', found %s",
                     lang_token_kind_name(peek(p)->kind));
      free(methods);
      return NULL;
    }
    LangItem *mi = parse_fn_item(p, 0, mtok, 1);
    if (mi == NULL) {
      free(methods);
      return NULL;
    }
    if (mi->as.fn.body != NULL) {
      parse_error_at(p, peek_at(p, 0), "E0001",
                     "service operation must end with ';' and has no body");
      free(methods);
      return NULL;
    }
    mi->is_pub = is_pub;
    LangItem **grown = (LangItem **)p_grow(
        p, methods, &cap, sizeof(*methods), n_methods + 1u);
    if (grown == NULL) {
      free(methods);
      return NULL;
    }
    methods = grown;
    methods[n_methods++] = mi;
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(methods);
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_SERVICE,
                          span_join(tok_span(&start_tok), tok_span(rb)));
  if (it == NULL) {
    free(methods);
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  if (n_methods > 0) {
    LangItem **stored = (LangItem **)p_copy_array(p, methods, n_methods,
                                                  sizeof(*methods));
    if (stored == NULL) {
      free(methods);
      return NULL;
    }
    it->as.service_decl.methods = stored;
  }
  it->as.service_decl.n_methods = n_methods;
  free(methods);
  return it;
}

static LangItem *parse_provider_item(Parser *p, int is_pub,
                                     LangToken start_tok) {
  advance(p); /* contextual `provider` */
  const LangToken *name_tok = peek(p);
  const char *name = expect_ident(p, "provider name");
  if (name == NULL) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_COLON, "':'") == NULL) {
    return NULL;
  }
  LangNamePath service = parse_path(p);
  if (p->failed) {
    return NULL;
  }
  if (expect_tok(p, LANG_TOK_LBRACE, "'{'") == NULL) {
    return NULL;
  }
  LangItem **methods = NULL;
  size_t n_methods = 0;
  size_t cap = 0;
  while (!check(p, LANG_TOK_RBRACE) && !p->failed) {
    LangToken mtok = *peek(p);
    if (!check(p, LANG_TOK_KW_FN)) {
      parse_error_at(p, peek(p), "E0002",
                     "expected provider operation 'fn' or '}', found %s",
                     lang_token_kind_name(peek(p)->kind));
      free(methods);
      return NULL;
    }
    LangItem *mi = parse_fn_item(p, 0, mtok, 0);
    if (mi == NULL) {
      free(methods);
      return NULL;
    }
    if (mi->as.fn.body == NULL) {
      parse_error_at(p, peek(p), "E0001",
                     "provider operation requires a body");
      free(methods);
      return NULL;
    }
    mi->is_pub = is_pub;
    LangItem **grown = (LangItem **)p_grow(
        p, methods, &cap, sizeof(*methods), n_methods + 1u);
    if (grown == NULL) {
      free(methods);
      return NULL;
    }
    methods = grown;
    methods[n_methods++] = mi;
  }
  const LangToken *rb = expect_tok(p, LANG_TOK_RBRACE, "'}'");
  if (rb == NULL) {
    free(methods);
    return NULL;
  }
  LangItem *it = new_item(p, LANG_ITEM_PROVIDER,
                          span_join(tok_span(&start_tok), tok_span(rb)));
  if (it == NULL) {
    free(methods);
    return NULL;
  }
  it->is_pub = is_pub;
  it->name = name;
  it->name_span = tok_span(name_tok);
  it->as.provider_decl.service = service;
  it->as.provider_decl.service_span = service.span;
  if (n_methods > 0) {
    LangItem **stored = (LangItem **)p_copy_array(p, methods, n_methods,
                                                  sizeof(*methods));
    if (stored == NULL) {
      free(methods);
      return NULL;
    }
    it->as.provider_decl.methods = stored;
  }
  it->as.provider_decl.n_methods = n_methods;
  free(methods);
  return it;
}

static LangItem *parse_item(Parser *p) {
  if (p->failed) {
    return NULL;
  }
  const LangToken *start_tok = peek(p);
  int is_pub = 0;
  int item_linear = 0;
  int item_copy = 0;
  int attr_skip = 0;
  int attr_seen = 0;
  int attr_deprecated = 0;
  const char *attr_deprecated_replacement = NULL;
  LangSpan attr_deprecated_span;
  int attr_repr = 0;
  const char *attr_repr_tag = NULL;
  LangSpan attr_repr_span;
  LangSpan attr_repr_tag_span;
  int attr_derive = 0;
  int derive_copy = 0;
  int derive_eq = 0;
  LangSpan derive_copy_span;
  LangSpan derive_eq_span;
  memset(&attr_deprecated_span, 0, sizeof(attr_deprecated_span));
  memset(&attr_repr_span, 0, sizeof(attr_repr_span));
  memset(&attr_repr_tag_span, 0, sizeof(attr_repr_tag_span));
  memset(&derive_copy_span, 0, sizeof(derive_copy_span));
  memset(&derive_eq_span, 0, sizeof(derive_eq_span));
  while (match(p, LANG_TOK_AT)) {
    const LangToken *attr_tok = peek(p);
    if (attr_tok->kind != LANG_TOK_IDENT) {
      parse_error_at(p, attr_tok, "E0002",
                     "unexpected token %s at top level",
                     lang_token_kind_name(attr_tok->kind));
      return NULL;
    }
    advance(p);
    const char *attr_name = copy_token_text(p, attr_tok);
    if (attr_name == NULL) {
      return NULL;
    }
    attr_seen = 1;
    if (strcmp(attr_name, "skip") == 0 ||
        strcmp(attr_name, "ignore") == 0) {
      attr_skip = 1;
      if (check(p, LANG_TOK_LPAREN)) {
        parse_error_at(p, peek(p), "E0001",
                       "attribute '@%s' does not take arguments", attr_name);
        return NULL;
      }
    } else if (strcmp(attr_name, "deprecated") == 0) {
      if (attr_deprecated) {
        parse_error_at(p, attr_tok, "E0001",
                       "duplicate attribute '@deprecated'");
        return NULL;
      }
      attr_deprecated = 1;
      attr_deprecated_span = tok_span(attr_tok);
      if (match(p, LANG_TOK_LPAREN)) {
        const LangToken *rep_tok = peek(p);
        if (rep_tok->kind != LANG_TOK_IDENT) {
          parse_error_at(p, rep_tok, "E0001",
                         "expected replacement name in @deprecated(...)");
          return NULL;
        }
        advance(p);
        attr_deprecated_replacement = copy_token_text(p, rep_tok);
        if (attr_deprecated_replacement == NULL) {
          return NULL;
        }
        const LangToken *rp =
            expect_tok(p, LANG_TOK_RPAREN, "')' after @deprecated");
        if (rp == NULL) {
          return NULL;
        }
        attr_deprecated_span =
            span_join(attr_deprecated_span, tok_span(rp));
      }
    } else if (strcmp(attr_name, "derive") == 0) {
      if (attr_derive) {
        parse_error_at(p, attr_tok, "E0001",
                       "duplicate attribute '@derive'");
        return NULL;
      }
      attr_derive = 1;
      if (expect_tok(p, LANG_TOK_LPAREN, "'(' after @derive") == NULL) {
        return NULL;
      }
      int saw_name = 0;
      for (;;) {
        const LangToken *d_tok = peek(p);
        if (d_tok->kind != LANG_TOK_IDENT) {
          parse_error_at(p, d_tok, "E0001",
                         "expected derive name in @derive(...)");
          return NULL;
        }
        advance(p);
        const char *dname = copy_token_text(p, d_tok);
        if (dname == NULL) {
          return NULL;
        }
        if (strcmp(dname, "Copy") == 0) {
          if (derive_copy) {
            parse_error_at(p, d_tok, "E0001",
                           "duplicate derive name 'Copy' in @derive");
            return NULL;
          }
          derive_copy = 1;
          derive_copy_span = tok_span(d_tok);
        } else if (strcmp(dname, "Eq") == 0) {
          if (derive_eq) {
            parse_error_at(p, d_tok, "E0001",
                           "duplicate derive name 'Eq' in @derive");
            return NULL;
          }
          derive_eq = 1;
          derive_eq_span = tok_span(d_tok);
        } else {
          parse_error_at(p, d_tok, "E0001",
                         "unsupported derive '%s' in @derive (supported: "
                         "Copy, Eq)", dname);
          return NULL;
        }
        saw_name = 1;
        if (match(p, LANG_TOK_COMMA)) {
          if (check(p, LANG_TOK_RPAREN)) {
            parse_error_at(p, peek(p), "E0001",
                           "expected derive name after ',' in @derive");
            return NULL;
          }
          continue;
        }
        break;
      }
      if (!saw_name) {
        parse_error_at(p, peek(p), "E0001",
                       "expected derive name in @derive(...)");
        return NULL;
      }
      if (expect_tok(p, LANG_TOK_RPAREN, "')' after @derive") == NULL) {
        return NULL;
      }
    } else if (strcmp(attr_name, "repr") == 0) {
      if (attr_repr) {
        parse_error_at(p, attr_tok, "E0001",
                       "duplicate attribute '@repr'");
        return NULL;
      }
      if (expect_tok(p, LANG_TOK_LPAREN, "'(' after @repr") == NULL) {
        return NULL;
      }
      const LangToken *rep_tok = peek(p);
      if (rep_tok->kind != LANG_TOK_IDENT) {
        parse_error_at(p, rep_tok, "E0001",
                       "expected representation name in @repr(...)");
        return NULL;
      }
      advance(p);
      const char *rep_name = copy_token_text(p, rep_tok);
      if (rep_name == NULL) {
        return NULL;
      }
      if (strcmp(rep_name, "c") != 0) {
        parse_error_at(p, rep_tok, "E0001",
                       "unsupported representation '%s' in @repr "
                       "(expected 'c')", rep_name);
        return NULL;
      }
      attr_repr = 1;
      attr_repr_span = span_join(tok_span(attr_tok), tok_span(rep_tok));
      if (match(p, LANG_TOK_COMMA)) {
        const LangToken *tag_tok = peek(p);
        if (tag_tok->kind != LANG_TOK_IDENT) {
          parse_error_at(p, tag_tok, "E0001",
                         "expected tag type name after ',' in @repr");
          return NULL;
        }
        advance(p);
        attr_repr_tag = copy_token_text(p, tag_tok);
        if (attr_repr_tag == NULL) {
          return NULL;
        }
        attr_repr_tag_span = tok_span(tag_tok);
      }
      const LangToken *rp = expect_tok(p, LANG_TOK_RPAREN, "')' after @repr");
      if (rp == NULL) {
        return NULL;
      }
      attr_repr_span = span_join(attr_repr_span, tok_span(rp));
    } else {
      parse_error_at(p, attr_tok, "E0001", "unknown attribute '@%s'",
                     attr_name);
      return NULL;
    }
  }
  for (;;) {
    if (match(p, LANG_TOK_KW_PUB)) {
      is_pub = 1;
      continue;
    }
    if (match(p, LANG_TOK_KW_LINEAR)) {
      item_linear = 1;
      continue;
    }
    if (match(p, LANG_TOK_KW_COPY)) {
      item_copy = 1;
      continue;
    }
    break;
  }
  const LangToken *tok = peek(p);
  if (attr_skip && tok->kind != LANG_TOK_KW_TEST) {
    parse_error_at(p, tok, "E0001",
                   "skip/ignore attributes are only supported on test "
                   "declarations");
    return NULL;
  }
  if (attr_repr && tok->kind != LANG_TOK_KW_STRUCT &&
      tok->kind != LANG_TOK_KW_ENUM) {
    parse_error_at(p, tok, "E0001",
                   "attribute '@repr' is only supported on struct and enum "
                   "declarations");
    return NULL;
  }
  if (attr_derive && tok->kind != LANG_TOK_KW_STRUCT &&
      tok->kind != LANG_TOK_KW_ENUM) {
    parse_error_at(p, tok, "E0001",
                   "attribute '@derive' is only supported on struct and enum "
                   "declarations");
    return NULL;
  }
  if (attr_repr && attr_repr_tag != NULL && tok->kind == LANG_TOK_KW_STRUCT) {
    parse_error_at(p, peek(p), "E0001",
                   "struct '@repr(c)' does not accept a tag type");
    return NULL;
  }
  if (attr_deprecated && tok->kind != LANG_TOK_KW_FN &&
      tok->kind != LANG_TOK_KW_STRUCT &&
      tok->kind != LANG_TOK_KW_ENUM &&
      tok->kind != LANG_TOK_KW_TRAIT &&
      tok->kind != LANG_TOK_KW_TYPE &&
      tok->kind != LANG_TOK_KW_CONST &&
      tok->kind != LANG_TOK_KW_GLOBAL &&
      tok->kind != LANG_TOK_KW_EXTERN) {
    parse_error_at(p, tok, "E0001",
                   "attribute '@deprecated' is only supported on fn, struct, "
                   "enum, trait, type, const, global, and extern declarations");
    return NULL;
  }
  (void)attr_seen;
  if ((item_linear || item_copy) && tok->kind != LANG_TOK_KW_STRUCT &&
      tok->kind != LANG_TOK_KW_ENUM && tok->kind != LANG_TOK_KW_TYPE) {
    parse_error_at(p, tok, "E0001",
                   "expected struct, enum, or type after item marker, "
                   "found %s",
                   lang_token_kind_name(tok->kind));
    return NULL;
  }
  if (tok->kind == LANG_TOK_KW_UNCHECKED) {
    LangToken start = *tok;
    advance(p); /* unchecked */
    const char *reason = parse_unchecked_reason(p, "impl");
    if (reason == NULL) {
      return NULL;
    }
    LangExpr *requires = NULL;
    if (tok_is_ident(p, peek(p), "requires")) {
      advance(p);
      requires = parse_expr(p);
      if (requires == NULL) {
        return NULL;
      }
    }
    if (!check(p, LANG_TOK_KW_IMPL)) {
      parse_error_at(p, peek(p), "E0001",
                     "expected 'impl' after unchecked impl header, found %s",
                     lang_token_kind_name(peek(p)->kind));
      return NULL;
    }
    LangItem *it = parse_impl_item(p, is_pub, start);
    if (it == NULL) {
      return NULL;
    }
    it->as.methods.is_unchecked = 1;
    it->as.methods.unchecked_reason = reason;
    it->as.methods.unchecked_requires = requires;
    it->as.methods.unchecked_span = tok_span(&start);
    return it;
  }
  LangItem *result = NULL;
  LangToken start = *start_tok;
  if (tok_is_ident(p, tok, "service")) {
    return parse_service_item(p, is_pub, start);
  }
  if (tok_is_ident(p, tok, "provider")) {
    return parse_provider_item(p, is_pub, start);
  }
  switch (tok->kind) {
    case LANG_TOK_KW_FN:
      result = parse_fn_item(p, is_pub, start, 0);
      break;
    case LANG_TOK_KW_STRUCT:
      result = parse_struct_item(p, is_pub, start);
      if (result != NULL) {
        result->is_linear = item_linear;
        result->is_copy = item_copy;
        result->repr_c = attr_repr;
        result->repr_span = attr_repr_span;
        result->repr_tag_name = attr_repr_tag;
        result->repr_tag_span = attr_repr_tag_span;
      }
      break;
    case LANG_TOK_KW_ENUM:
      result = parse_enum_item(p, is_pub, start);
      if (result != NULL) {
        result->is_linear = item_linear;
        result->is_copy = item_copy;
        result->repr_c = attr_repr;
        result->repr_span = attr_repr_span;
        result->repr_tag_name = attr_repr_tag;
        result->repr_tag_span = attr_repr_tag_span;
      }
      break;
    case LANG_TOK_KW_TYPE:
      result = parse_type_item(p, is_pub, start);
      if (result != NULL) {
        result->is_linear = item_linear;
        result->is_copy = item_copy;
      }
      break;
    case LANG_TOK_KW_CONST:
      result = parse_const_item(p, is_pub, start, LANG_ITEM_CONST);
      break;
    case LANG_TOK_KW_GLOBAL:
      result = parse_const_item(p, is_pub, start, LANG_ITEM_GLOBAL);
      break;
    case LANG_TOK_KW_TEST:
      result = parse_test_item(p, is_pub, start);
      if (result != NULL) {
        result->attr_skip = attr_skip;
      }
      break;
    case LANG_TOK_KW_TRAIT:
      result = parse_trait_item(p, is_pub, start);
      break;
    case LANG_TOK_KW_IMPL:
      result = parse_impl_item(p, is_pub, start);
      break;
    case LANG_TOK_KW_DROP:
      result = parse_drop_item(p, is_pub, start);
      break;
    case LANG_TOK_KW_EXTERN:
      result = parse_extern_item(p, is_pub, start);
      break;
    default:
      break;
  }
  if (result == NULL) {
    if (!p->failed) {
      parse_error_at(p, tok, "E0002", "unexpected token %s at top level",
                     lang_token_kind_name(tok->kind));
    }
    return NULL;
  }
  if (attr_derive) {
    result->derive_copy = derive_copy;
    result->derive_eq = derive_eq;
    result->derive_copy_span = derive_copy_span;
    result->derive_eq_span = derive_eq_span;
  }
  if (attr_deprecated) {
    result->deprecated = 1;
    result->deprecated_replacement = attr_deprecated_replacement;
    result->deprecated_span = attr_deprecated_span;
    if (attr_deprecated_replacement != NULL && result->name != NULL &&
        strcmp(attr_deprecated_replacement, result->name) == 0) {
      parse_error_at(p, tok, "E0001",
                     "@deprecated replacement must differ from the "
                     "declaration name");
      return NULL;
    }
  }
  return result;
}

/* Parse the path of an import declaration. A trailing `::*` marks a wildcard
 * import (the star is not part of the module path). */
static LangNamePath parse_import_path(Parser *p, int *out_wildcard) {
  LangNamePath path;
  memset(&path, 0, sizeof(path));
  *out_wildcard = 0;
  if (p->failed) {
    return path;
  }
  const LangToken *tok = peek(p);
  if (tok->kind != LANG_TOK_IDENT) {
    parse_error_at(p, tok, "E0001", "expected import path, found %s",
                   lang_token_kind_name(tok->kind));
    return path;
  }
  advance(p);
  const char **parts = NULL;
  size_t count = 0;
  size_t cap = 0;
  const char *first = copy_token_text(p, tok);
  if (first == NULL) {
    return path;
  }
  LangSpan start_span = tok_span(tok);
  LangSpan end_span = start_span;
  const char **grown =
      (const char **)p_grow(p, parts, &cap, sizeof(*parts), count + 1u);
  if (grown == NULL) {
    free(parts);
    return path;
  }
  parts = grown;
  parts[count++] = first;
  while (check(p, LANG_TOK_COLONCOLON)) {
    advance(p); /* :: */
    if (check(p, LANG_TOK_STAR)) {
      const LangToken *star = advance(p);
      end_span = tok_span(star);
      *out_wildcard = 1;
      break;
    }
    const LangToken *seg = peek(p);
    if (seg->kind != LANG_TOK_IDENT) {
      parse_error_at(p, seg, "E0001",
                     "expected identifier or '*' after '::', found %s",
                     lang_token_kind_name(seg->kind));
      free(parts);
      return path;
    }
    advance(p);
    const char *seg_copy = copy_token_text(p, seg);
    if (seg_copy == NULL) {
      free(parts);
      return path;
    }
    grown = (const char **)p_grow(p, parts, &cap, sizeof(*parts), count + 1u);
    if (grown == NULL) {
      free(parts);
      return path;
    }
    parts = grown;
    parts[count++] = seg_copy;
    end_span = tok_span(seg);
  }
  path.parts = (const char **)p_copy_array(p, parts, count, sizeof(*parts));
  free(parts);
  if (path.parts == NULL) {
    return path;
  }
  path.count = count;
  path.span = span_join(start_span, end_span);
  return path;
}

/* Parse one leading import declaration: `[pub] (import|use) path [as IDENT];`
 * or `[pub] (import|use) path::*;`. Returns 1 on success. */
static int parse_import(Parser *p) {
  const LangToken *start = peek(p);
  int is_pub = 0;
  if (match(p, LANG_TOK_KW_PUB)) {
    is_pub = 1;
  }
  int is_use = 0;
  if (match(p, LANG_TOK_KW_IMPORT)) {
    is_use = 0;
  } else if (match_contextual(p, "use")) {
    is_use = 1;
  } else {
    parse_error_at(p, peek(p), "E0001", "expected 'import' or 'use'");
    return 0;
  }
  int is_wildcard = 0;
  LangNamePath path = parse_import_path(p, &is_wildcard);
  if (p->failed) {
    return 0;
  }
  const char *alias = NULL;
  if (match(p, LANG_TOK_KW_AS)) {
    if (is_wildcard) {
      parse_error_at(p, peek(p), "E0001",
                     "wildcard import cannot have an alias");
      return 0;
    }
    const LangToken *atok = peek(p);
    alias = expect_ident(p, "import alias");
    if (alias == NULL) {
      return 0;
    }
    if (tok_is_ident(p, atok, "self") || tok_is_ident(p, atok, "super") ||
        tok_is_ident(p, atok, "use")) {
      parse_error_at(p, atok, "E0001", "'%s' is not a valid import alias",
                     alias);
      return 0;
    }
  }
  const LangToken *semi = expect_tok(p, LANG_TOK_SEMI, "';'");
  if (semi == NULL) {
    return 0;
  }
  LangImport imp;
  memset(&imp, 0, sizeof(imp));
  imp.path = path;
  imp.span = span_join(tok_span(start), tok_span(semi));
  imp.alias = alias;
  imp.is_pub = is_pub;
  imp.is_wildcard = is_wildcard;
  imp.is_use = is_use;
  LangImport *grown = (LangImport *)p_grow(
      p, p->tmp_imports, &p->cap_imports, sizeof(*p->tmp_imports),
      p->n_imports + 1u);
  if (grown == NULL) {
    return 0;
  }
  p->tmp_imports = grown;
  p->tmp_imports[p->n_imports++] = imp;
  return 1;
}

/* True when the next token begins an import declaration (`import`, `use`, or
 * `pub` followed by either). */
static int at_import_start(Parser *p) {
  if (check(p, LANG_TOK_KW_IMPORT)) {
    return 1;
  }
  if (tok_is_ident(p, peek(p), "use")) {
    return 1;
  }
  if (check(p, LANG_TOK_KW_PUB)) {
    const LangToken *next = peek_at(p, 1);
    if (next->kind == LANG_TOK_KW_IMPORT ||
        tok_is_ident(p, next, "use")) {
      return 1;
    }
  }
  return 0;
}

int lang_parse_tokens(const char *path, const char *src,
                      const LangToken *tokens, size_t n_tokens,
                      LangModule **out_module, LangDiag *out_diag) {
  return lang_parse_tokens_cancellable(path, src, tokens, n_tokens,
                                       out_module, out_diag, NULL, NULL,
                                       NULL);
}

int lang_parse_tokens_cancellable(const char *path, const char *src,
                                  const LangToken *tokens, size_t n_tokens,
                                  LangModule **out_module, LangDiag *out_diag,
                                  LangCancelFn cancel, void *cancel_ud,
                                  int *out_cancelled) {
  if (out_cancelled != NULL) {
    *out_cancelled = 0;
  }
  LangDiag local_diag;
  LangDiag *diag = out_diag != NULL ? out_diag : &local_diag;
  lang_diag_init(diag);
  if (out_module != NULL) {
    *out_module = NULL;
  }
  if (src == NULL) {
    src = "";
  }
  if (tokens == NULL || n_tokens == 0) {
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 1;
    (void)lang_diag_set(diag, "E0001", path, sp, "empty token stream");
    return 1;
  }
  LangModule *mod = (LangModule *)calloc(1, sizeof(LangModule));
  if (mod == NULL) {
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    (void)lang_diag_set(diag, "E0001", path, sp, "out of memory");
    return 1;
  }
  lang_arena_init(&mod->arena);
  Parser p;
  memset(&p, 0, sizeof(p));
  p.path = path != NULL ? path : "<input>";
  p.src = src;
  p.src_len = 0;
  /* Determine source length from caller? Token offsets are bounded by the
   * caller's buffer; we avoid strlen so binary-safe NUL checks stay lexical.
   * Callers pass a valid token stream; src_len is computed conservatively as
   * the maximum token end offset. */
  uint32_t max_end = 0;
  for (size_t i = 0; i < n_tokens; i++) {
    uint32_t end = tokens[i].offset + tokens[i].length;
    if (end > max_end) {
      max_end = end;
    }
  }
  p.src_len = (size_t)max_end;
  p.tokens = tokens;
  p.n_tokens = n_tokens;
  p.module = mod;
  p.arena = &mod->arena;
  p.diag = diag;
  p.cancel = cancel;
  p.cancel_ud = cancel_ud;

  while (at_import_start(&p) && !p.failed) {
    if (parser_cancelled(&p)) {
      break;
    }
    if (!parse_import(&p)) {
      break;
    }
  }
  while (!check(&p, LANG_TOK_EOF) && !p.failed) {
    if (parser_cancelled(&p)) {
      break;
    }
    LangItem *it = parse_item(&p);
    if (it == NULL) {
      break;
    }
    LangItem **grown = (LangItem **)p_grow(
        &p, p.tmp_items, &p.cap_items, sizeof(*p.tmp_items),
        p.n_items + 1u);
    if (grown == NULL) {
      break;
    }
    p.tmp_items = grown;
    p.tmp_items[p.n_items++] = it;
  }
  if (p.cancelled) {
    free(p.tmp_imports);
    free(p.tmp_items);
    lang_arena_free(&mod->arena);
    free(mod);
    if (out_cancelled != NULL) {
      *out_cancelled = 1;
    }
    return 2;
  }
  if (p.failed) {
    free(p.tmp_imports);
    free(p.tmp_items);
    lang_arena_free(&mod->arena);
    free(mod);
    return 1;
  }

  if (p.n_imports > 0) {
    mod->imports = (LangImport *)p_copy_array(&p, p.tmp_imports, p.n_imports,
                                              sizeof(LangImport));
    if (mod->imports == NULL) {
      free(p.tmp_imports);
      free(p.tmp_items);
      lang_arena_free(&mod->arena);
      free(mod);
      return 1;
    }
  }
  mod->n_imports = p.n_imports;
  free(p.tmp_imports);
  if (p.n_items > 0) {
    mod->items = (LangItem **)p_copy_array(&p, p.tmp_items, p.n_items,
                                           sizeof(LangItem *));
    if (mod->items == NULL) {
      free(p.tmp_items);
      lang_arena_free(&mod->arena);
      free(mod);
      return 1;
    }
  }
  mod->n_items = p.n_items;
  free(p.tmp_items);
  mod->path = lang_arena_strndup(&mod->arena, p.path, strlen(p.path));
  if (mod->path == NULL) {
    lang_arena_free(&mod->arena);
    free(mod);
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    (void)lang_diag_set(diag, "E0001", path, sp, "out of memory");
    return 1;
  }
  if (out_module != NULL) {
    *out_module = mod;
  } else {
    lang_module_free(mod);
  }
  return 0;
}

int lang_parse_source(const char *path, const char *src, size_t len,
                      LangModule **out_module, LangDiag *out_diag) {
  return lang_parse_source_cancellable(path, src, len, out_module, out_diag,
                                       NULL, NULL, NULL);
}

int lang_parse_source_cancellable(const char *path, const char *src,
                                  size_t len, LangModule **out_module,
                                  LangDiag *out_diag, LangCancelFn cancel,
                                  void *cancel_ud, int *out_cancelled) {
  if (out_cancelled != NULL) {
    *out_cancelled = 0;
  }
  LangDiag local_diag;
  LangDiag *diag = out_diag != NULL ? out_diag : &local_diag;
  lang_diag_init(diag);
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  int lex_cancelled = 0;
  int lrc = lang_lex_buffer_cancellable(src, len, path, &tokens, &n_tokens,
                                        diag, cancel, cancel_ud,
                                        &lex_cancelled);
  if (lrc != 0) {
    if (lrc == 2) {
      if (out_cancelled != NULL) {
        *out_cancelled = 1;
      }
      return 2;
    }
    return 1;
  }
  /* src_len in lang_parse_tokens is derived from token end offsets; if the
   * source ends in whitespace that is fine, identifiers never refer there. */
  int parse_cancelled = 0;
  int rc = lang_parse_tokens_cancellable(path, src, tokens, n_tokens,
                                         out_module, diag, cancel, cancel_ud,
                                         &parse_cancelled);
  lang_tokens_free(tokens);
  if (rc == 2) {
    if (out_cancelled != NULL) {
      *out_cancelled = 1;
    }
    return 2;
  }
  return rc;
}

void lang_module_free(LangModule *mod) {
  if (mod == NULL) {
    return;
  }
  lang_arena_free(&mod->arena);
  free(mod);
}
