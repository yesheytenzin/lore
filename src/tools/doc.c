#include "doc.h"

#include "../frontend/ast.h"
#include "../frontend/diag.h"
#include "../frontend/lexer.h"
#include "../frontend/parser.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LANG_DOC_MAX_ITEMS 100000u
#define LANG_DOC_MAX_OUTPUT (64u * 1024u * 1024u)

/* ---- small growable string buffer ------------------------------------ */

typedef struct DocBuf {
  char *data;
  size_t len;
  size_t cap;
  int oom;
  int limit_hit;
} DocBuf;

static void db_init(DocBuf *b) {
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
  b->oom = 0;
  b->limit_hit = 0;
}

static void db_free(DocBuf *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

static void db_reserve(DocBuf *b, size_t extra) {
  if (b->oom || b->limit_hit) {
    return;
  }
  if (extra > SIZE_MAX - b->len - 1u) {
    b->limit_hit = 1;
    return;
  }
  size_t need = b->len + extra + 1u;
  if (need > LANG_DOC_MAX_OUTPUT) {
    b->limit_hit = 1;
    return;
  }
  if (need <= b->cap) {
    return;
  }
  size_t cap = b->cap == 0 ? 128u : b->cap;
  while (cap < need) {
    if (cap > LANG_DOC_MAX_OUTPUT / 2u) {
      cap = need;
      break;
    }
    cap *= 2u;
  }
  char *grown = (char *)realloc(b->data, cap);
  if (grown == NULL) {
    b->oom = 1;
    return;
  }
  b->data = grown;
  b->cap = cap;
}

static void db_append_n(DocBuf *b, const char *s, size_t n) {
  if (n == 0 || b->oom || b->limit_hit) {
    return;
  }
  db_reserve(b, n);
  if (b->oom || b->limit_hit) {
    return;
  }
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void db_append_char(DocBuf *b, char c) { db_append_n(b, &c, 1u); }

static void db_append_cstr(DocBuf *b, const char *s) {
  if (s != NULL) {
    db_append_n(b, s, strlen(s));
  }
}

static char *doc_strdup_n(const char *s, size_t n) {
  char *out = (char *)malloc(n + 1u);
  if (out == NULL) {
    return NULL;
  }
  if (n > 0) {
    memcpy(out, s, n);
  }
  out[n] = '\0';
  return out;
}

static char *doc_take_buf(DocBuf *b) {
  if (b->oom || b->limit_hit) {
    db_free(b);
    return NULL;
  }
  if (b->data == NULL) {
    b->data = doc_strdup_n("", 0);
    if (b->data == NULL) {
      return NULL;
    }
  }
  char *out = b->data;
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
  return out;
}

/* ---- comment scanner (uses lexer tokens so strings are skipped) ------- */

typedef struct DocComment {
  size_t offset;
  size_t length;
  uint32_t start_line;
  uint32_t end_line;
  uint32_t start_col;
  int is_block;
  int own_line;
} DocComment;

typedef struct DocComments {
  DocComment *items;
  size_t count;
  size_t cap;
  int oom;
} DocComments;

static void comments_push(DocComments *cs, DocComment c) {
  if (cs->oom) {
    return;
  }
  if (cs->count == cs->cap) {
    size_t cap = cs->cap == 0 ? 32u : cs->cap * 2u;
    if (cap < cs->cap) {
      cs->oom = 1;
      return;
    }
    DocComment *grown = (DocComment *)realloc(cs->items, cap * sizeof(*grown));
    if (grown == NULL) {
      cs->oom = 1;
      return;
    }
    cs->items = grown;
    cs->cap = cap;
  }
  cs->items[cs->count++] = c;
}

/* Advance over one UTF-8 scalar in a comment (no line breaks). */
static size_t utf8_width(const char *src, size_t i, size_t end) {
  unsigned char c = (unsigned char)src[i];
  size_t width = 1;
  if ((c & 0xE0u) == 0xC0u) {
    width = 2;
  } else if ((c & 0xF0u) == 0xE0u) {
    width = 3;
  } else if ((c & 0xF8u) == 0xF0u) {
    width = 4;
  }
  if (i + width > end) {
    width = end - i;
  }
  return width;
}

static void scan_comments(const char *src, size_t len,
                          const LangToken *tokens, size_t n_tokens,
                          DocComments *out) {
  memset(out, 0, sizeof(*out));
  size_t pos = 0;
  uint32_t line = 1;
  uint32_t col = 1;
  int line_has_token = 0;

  for (size_t ti = 0; ti < n_tokens; ti++) {
    const LangToken *tok = &tokens[ti];
    size_t gap_end = (size_t)tok->offset;
    if (gap_end > len) {
      gap_end = len;
    }
    size_t i = pos;
    while (i < gap_end) {
      unsigned char c = (unsigned char)src[i];
      if (i == 0 && gap_end >= 3u && (unsigned char)src[0] == 0xEFu &&
          (unsigned char)src[1] == 0xBBu && (unsigned char)src[2] == 0xBFu) {
        i += 3u;
        continue;
      }
      if (c == '\r') {
        i++;
        if (i < gap_end && src[i] == '\n') {
          i++;
        }
        line++;
        col = 1;
        line_has_token = 0;
        continue;
      }
      if (c == '\n') {
        i++;
        line++;
        col = 1;
        line_has_token = 0;
        continue;
      }
      if (c == ' ' || c == '\t') {
        i++;
        col++;
        continue;
      }
      if (c == '/' && i + 1u < gap_end && src[i + 1u] == '/') {
        DocComment dc;
        memset(&dc, 0, sizeof(dc));
        dc.offset = i;
        dc.start_line = line;
        dc.end_line = line;
        dc.start_col = col;
        dc.is_block = 0;
        dc.own_line = !line_has_token;
        i += 2u;
        col += 2u;
        while (i < gap_end && src[i] != '\n' && src[i] != '\r') {
          size_t w = utf8_width(src, i, gap_end);
          i += w;
          col++;
        }
        dc.length = i - dc.offset;
        comments_push(out, dc);
        line_has_token = 1;
        continue;
      }
      if (c == '/' && i + 1u < gap_end && src[i + 1u] == '*') {
        DocComment dc;
        memset(&dc, 0, sizeof(dc));
        dc.offset = i;
        dc.start_line = line;
        dc.start_col = col;
        dc.is_block = 1;
        dc.own_line = !line_has_token;
        i += 2u;
        col += 2u;
        unsigned depth = 1u;
        while (i < gap_end && depth > 0) {
          if (src[i] == '/' && i + 1u < gap_end && src[i + 1u] == '*') {
            depth++;
            i += 2u;
            col += 2u;
          } else if (src[i] == '*' && i + 1u < gap_end &&
                     src[i + 1u] == '/') {
            depth--;
            i += 2u;
            col += 2u;
          } else if (src[i] == '\r') {
            i++;
            if (i < gap_end && src[i] == '\n') {
              i++;
            }
            line++;
            col = 1;
          } else if (src[i] == '\n') {
            i++;
            line++;
            col = 1;
          } else {
            size_t w = utf8_width(src, i, gap_end);
            i += w;
            col++;
          }
        }
        dc.length = i - dc.offset;
        dc.end_line = line;
        comments_push(out, dc);
        line_has_token = 1;
        continue;
      }
      /* Defensive: not expected in a lexically valid gap. */
      size_t w = utf8_width(src, i, gap_end);
      i += w;
      col++;
      line_has_token = 1;
    }
    if (tok->kind == LANG_TOK_EOF) {
      break;
    }
    size_t tend = (size_t)tok->offset + (size_t)tok->length;
    pos = tend <= len ? tend : len;
    line = tok->end_line;
    col = tok->end_column;
    line_has_token = 1;
  }
}

/* ---- doc comment text helpers ----------------------------------------- */

/* Returns 1 when src[offset..offset+length) is an own-line `///` doc comment
 * (and not `////`). */
static int is_item_doc_comment(const char *src, const DocComment *c) {
  if (c->is_block || !c->own_line || c->length < 3u) {
    return 0;
  }
  if (src[c->offset + 2u] != '/') {
    return 0;
  }
  if (c->length >= 4u && src[c->offset + 3u] == '/') {
    return 0;
  }
  return 1;
}

/* Returns 1 for an own-line `//!` module doc comment. */
static int is_module_doc_comment(const char *src, const DocComment *c) {
  if (c->is_block || !c->own_line || c->length < 3u) {
    return 0;
  }
  if (src[c->offset + 2u] != '!') {
    return 0;
  }
  if (c->length >= 4u && src[c->offset + 3u] == '!') {
    return 0;
  }
  return 1;
}

typedef struct DocSlice {
  const char *data;
  size_t len;
} DocSlice;

/* Extract the text after `///` or `//!`, stripping one leading space and
 * trailing horizontal whitespace/CR. */
static DocSlice doc_comment_text(const char *src, const DocComment *c) {
  DocSlice s;
  size_t start = c->offset + 3u;
  size_t end = c->offset + c->length;
  if (start < end && src[start] == ' ') {
    start++;
  }
  while (end > start &&
         (src[end - 1u] == ' ' || src[end - 1u] == '\t' ||
          src[end - 1u] == '\r')) {
    end--;
  }
  s.data = src + start;
  s.len = end - start;
  return s;
}

static int slice_has_nonspace(const char *s, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != '\r') {
      return 1;
    }
  }
  return 0;
}

/* ---- model ------------------------------------------------------------ */

typedef struct DocBlock {
  uint32_t start_line;
  uint32_t end_line;
  char *text;
  size_t len;
} DocBlock;

typedef struct DocItem {
  char *name;
  const char *kind;
  int is_pub;
  uint32_t line;
  int has_docs;
  char *doc;
  char *signature;
} DocItem;

typedef struct DocModel {
  char *module_doc;
  DocItem *items;
  size_t n_items;
  size_t n_documented;
} DocModel;

static void doc_model_free(DocModel *m) {
  if (m == NULL) {
    return;
  }
  free(m->module_doc);
  if (m->items != NULL) {
    for (size_t i = 0; i < m->n_items; i++) {
      free(m->items[i].name);
      free(m->items[i].doc);
      free(m->items[i].signature);
    }
    free(m->items);
  }
  memset(m, 0, sizeof(*m));
}

static void doc_set_error(LangDiag *diag, const char *path, const char *code,
                          const char *msg) {
  if (diag == NULL) {
    return;
  }
  LangSpan sp;
  memset(&sp, 0, sizeof(sp));
  sp.line = 1;
  sp.column = 1;
  sp.end_line = 1;
  sp.end_column = 2;
  (void)lang_diag_set(diag, code, path, sp, "%s", msg);
}

static const char *doc_item_kind_name(LangItemKind kind) {
  switch (kind) {
    case LANG_ITEM_FN:
      return "fn";
    case LANG_ITEM_STRUCT:
      return "struct";
    case LANG_ITEM_ENUM:
      return "enum";
    case LANG_ITEM_TRAIT:
      return "trait";
    case LANG_ITEM_IMPL:
      return "impl";
    case LANG_ITEM_TYPE:
      return "type";
    case LANG_ITEM_CONST:
      return "const";
    case LANG_ITEM_GLOBAL:
      return "global";
    case LANG_ITEM_EXTERN:
      return "extern";
    case LANG_ITEM_DROP:
      return "drop";
    case LANG_ITEM_TEST:
      return "test";
  }
  return "item";
}

static void sig_append_type(DocBuf *b, const LangType *type) {
  char tmp[512];
  lang_type_format(type, tmp, sizeof(tmp));
  db_append_cstr(b, tmp);
}

static void sig_append_path(DocBuf *b, const LangNamePath *path) {
  for (size_t i = 0; i < path->count; i++) {
    if (i > 0) {
      db_append_cstr(b, "::");
    }
    db_append_cstr(b, path->parts[i] != NULL ? path->parts[i] : "?");
  }
}

static void sig_append_generics(DocBuf *b, const LangGenericParam *generics,
                                size_t n_generics) {
  if (n_generics == 0) {
    return;
  }
  db_append_char(b, '[');
  for (size_t i = 0; i < n_generics; i++) {
    if (i > 0) {
      db_append_cstr(b, ", ");
    }
    db_append_cstr(b, generics[i].name != NULL ? generics[i].name : "?");
    if (generics[i].n_bounds > 0) {
      db_append_char(b, ':');
      for (size_t j = 0; j < generics[i].n_bounds; j++) {
        if (j == 0) {
          db_append_char(b, ' ');
        } else {
          db_append_cstr(b, " + ");
        }
        sig_append_path(b, &generics[i].bounds[j].path);
      }
    }
  }
  db_append_char(b, ']');
}

static void sig_append_params(DocBuf *b, const LangParam *params,
                              size_t n_params) {
  db_append_char(b, '(');
  for (size_t i = 0; i < n_params; i++) {
    if (i > 0) {
      db_append_cstr(b, ", ");
    }
    if (params[i].is_move) {
      db_append_cstr(b, "move ");
    } else if (params[i].is_mut) {
      db_append_cstr(b, "mut ");
    }
    db_append_cstr(b, params[i].name != NULL ? params[i].name : "?");
    db_append_cstr(b, ": ");
    sig_append_type(b, params[i].type);
  }
  db_append_char(b, ')');
}

static char *doc_build_signature(const LangItem *it) {
  DocBuf b;
  db_init(&b);
  if (it->is_pub) {
    db_append_cstr(&b, "pub ");
  }
  const char *name = it->name != NULL ? it->name : "<drop>";
  switch (it->kind) {
    case LANG_ITEM_FN:
      db_append_cstr(&b, "fn ");
      db_append_cstr(&b, name);
      sig_append_generics(&b, it->generics, it->n_generics);
      sig_append_params(&b, it->as.fn.params, it->as.fn.n_params);
      if (it->as.fn.return_type != NULL) {
        db_append_cstr(&b, " -> ");
        sig_append_type(&b, it->as.fn.return_type);
      }
      if (it->as.fn.n_needs > 0) {
        db_append_cstr(&b, " needs { ");
        for (size_t i = 0; i < it->as.fn.n_needs; i++) {
          if (i > 0) {
            db_append_cstr(&b, ", ");
          }
          sig_append_path(&b, &it->as.fn.needs[i]);
        }
        db_append_cstr(&b, " }");
      }
      break;
    case LANG_ITEM_STRUCT:
      db_append_cstr(&b, "struct ");
      db_append_cstr(&b, name);
      sig_append_generics(&b, it->generics, it->n_generics);
      break;
    case LANG_ITEM_ENUM:
      db_append_cstr(&b, "enum ");
      db_append_cstr(&b, name);
      sig_append_generics(&b, it->generics, it->n_generics);
      break;
    case LANG_ITEM_TRAIT:
      db_append_cstr(&b, "trait ");
      db_append_cstr(&b, name);
      sig_append_generics(&b, it->generics, it->n_generics);
      break;
    case LANG_ITEM_IMPL:
      db_append_cstr(&b, "impl ");
      sig_append_generics(&b, it->generics, it->n_generics);
      db_append_cstr(&b, name);
      db_append_cstr(&b, " for ");
      sig_append_type(&b, it->as.methods.for_type);
      break;
    case LANG_ITEM_TYPE:
      db_append_cstr(&b, "type ");
      db_append_cstr(&b, name);
      db_append_cstr(&b, " = ");
      sig_append_type(&b, it->as.type_decl.type);
      break;
    case LANG_ITEM_CONST:
      db_append_cstr(&b, "const ");
      db_append_cstr(&b, name);
      db_append_cstr(&b, ": ");
      sig_append_type(&b, it->as.const_decl.type);
      break;
    case LANG_ITEM_GLOBAL:
      db_append_cstr(&b, "global ");
      db_append_cstr(&b, name);
      db_append_cstr(&b, ": ");
      sig_append_type(&b, it->as.const_decl.type);
      break;
    case LANG_ITEM_EXTERN:
      db_append_cstr(&b, "extern ");
      db_append_cstr(&b, it->as.extern_decl.extern_name != NULL
                             ? it->as.extern_decl.extern_name
                             : "\"C\"");
      db_append_cstr(&b, " fn ");
      db_append_cstr(&b, name);
      sig_append_params(&b, it->as.extern_decl.params,
                        it->as.extern_decl.n_params);
      if (it->as.extern_decl.return_type != NULL) {
        db_append_cstr(&b, " -> ");
        sig_append_type(&b, it->as.extern_decl.return_type);
      }
      break;
    case LANG_ITEM_DROP:
      db_append_cstr(&b, "drop ");
      sig_append_type(&b, it->as.drop_decl.type);
      break;
    case LANG_ITEM_TEST:
      db_append_cstr(&b, "test ");
      db_append_cstr(&b, name);
      break;
  }
  return doc_take_buf(&b);
}

/* Build module documentation string and grouped `///` blocks. */
static int doc_build_comments(const char *src, const DocComment *comments,
                              size_t n_comments, DocModel *model,
                              DocBlock **out_blocks, size_t *out_n_blocks) {
  DocBuf md;
  db_init(&md);
  int md_lines = 0;
  DocBlock *blocks = NULL;
  size_t n_blocks = 0;
  size_t cap_blocks = 0;
  DocBuf cur;
  db_init(&cur);
  int have_cur = 0;
  uint32_t cur_start = 0;
  uint32_t cur_end = 0;

  for (size_t i = 0; i < n_comments; i++) {
    const DocComment *c = &comments[i];
    if (is_module_doc_comment(src, c)) {
      DocSlice s = doc_comment_text(src, c);
      if (md_lines > 0) {
        db_append_char(&md, '\n');
      }
      db_append_n(&md, s.data, s.len);
      md_lines++;
      continue;
    }
    if (!is_item_doc_comment(src, c)) {
      continue;
    }
    DocSlice s = doc_comment_text(src, c);
    if (have_cur && cur_end != UINT32_MAX && cur_end + 1u == c->start_line) {
      db_append_char(&cur, '\n');
      db_append_n(&cur, s.data, s.len);
      cur_end = c->end_line;
      continue;
    }
    if (have_cur) {
      if (n_blocks == cap_blocks) {
        size_t nc = cap_blocks == 0 ? 16u : cap_blocks * 2u;
        DocBlock *grown =
            (DocBlock *)realloc(blocks, nc * sizeof(*grown));
        if (grown == NULL) {
          free(blocks);
          db_free(&cur);
          db_free(&md);
          return 0;
        }
        blocks = grown;
        cap_blocks = nc;
      }
      DocBlock blk;
      blk.start_line = cur_start;
      blk.end_line = cur_end;
      blk.text = NULL;
      blk.len = 0;
      if (cur.data != NULL && slice_has_nonspace(cur.data, cur.len)) {
        blk.text = doc_take_buf(&cur);
      } else {
        db_free(&cur);
        blk.text = doc_strdup_n("", 0);
      }
      if (blk.text == NULL) {
        free(blocks);
        db_free(&cur);
        db_free(&md);
        return 0;
      }
      blk.len = strlen(blk.text);
      blocks[n_blocks++] = blk;
      db_init(&cur);
    }
    have_cur = 1;
    cur_start = c->start_line;
    cur_end = c->end_line;
    db_append_n(&cur, s.data, s.len);
    if (cur.oom || cur.limit_hit) {
      free(blocks);
      db_free(&cur);
      db_free(&md);
      return 0;
    }
  }
  if (have_cur) {
    if (n_blocks == cap_blocks) {
      size_t nc = cap_blocks == 0 ? 16u : cap_blocks * 2u;
      DocBlock *grown = (DocBlock *)realloc(blocks, nc * sizeof(*grown));
      if (grown == NULL) {
        free(blocks);
        db_free(&cur);
        db_free(&md);
        return 0;
      }
      blocks = grown;
      cap_blocks = nc;
    }
    DocBlock blk;
    blk.start_line = cur_start;
    blk.end_line = cur_end;
    blk.text = NULL;
    blk.len = 0;
    if (cur.data != NULL && slice_has_nonspace(cur.data, cur.len)) {
      blk.text = doc_take_buf(&cur);
    } else {
      db_free(&cur);
      blk.text = doc_strdup_n("", 0);
    }
    if (blk.text == NULL) {
      free(blocks);
      db_free(&cur);
      db_free(&md);
      return 0;
    }
    blk.len = strlen(blk.text);
    blocks[n_blocks++] = blk;
    db_init(&cur);
  }
  db_free(&cur);

  if (md.oom || md.limit_hit) {
    for (size_t i = 0; i < n_blocks; i++) {
      free(blocks[i].text);
    }
    free(blocks);
    db_free(&md);
    return 0;
  }
  if (md.data != NULL && slice_has_nonspace(md.data, md.len)) {
    model->module_doc = doc_take_buf(&md);
  } else {
    db_free(&md);
    model->module_doc = doc_strdup_n("", 0);
  }
  if (model->module_doc == NULL) {
    for (size_t i = 0; i < n_blocks; i++) {
      free(blocks[i].text);
    }
    free(blocks);
    return 0;
  }
  *out_blocks = blocks;
  *out_n_blocks = n_blocks;
  return 1;
}

static void doc_free_blocks(DocBlock *blocks, size_t n_blocks) {
  if (blocks != NULL) {
    for (size_t i = 0; i < n_blocks; i++) {
      free(blocks[i].text);
    }
    free(blocks);
  }
}

static const DocBlock *doc_find_block(const DocBlock *blocks, size_t n_blocks,
                                      uint32_t end_line) {
  size_t lo = 0;
  size_t hi = n_blocks;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2u;
    if (blocks[mid].end_line < end_line) {
      lo = mid + 1u;
    } else {
      hi = mid;
    }
  }
  if (lo < n_blocks && blocks[lo].end_line == end_line) {
    return &blocks[lo];
  }
  return NULL;
}

/* Returns 0 on success, 1 on source/limit error (diag set). */
static int doc_build_model(const char *src, size_t len, const char *path,
                           DocModel *out, LangDiag *diag) {
  memset(out, 0, sizeof(*out));
  const char *p = path != NULL ? path : "<doc>";
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  LangDiag local;
  LangDiag *d = diag != NULL ? diag : &local;
  lang_diag_init(d);
  if (lang_lex_buffer(src, len, p, &tokens, &n_tokens, d) != 0) {
    lang_tokens_free(tokens);
    return 1;
  }
  LangModule *mod = NULL;
  if (lang_parse_tokens(p, src, tokens, n_tokens, &mod, d) != 0) {
    lang_tokens_free(tokens);
    if (mod != NULL) {
      lang_module_free(mod);
    }
    return 1;
  }
  if (mod->n_items > LANG_DOC_MAX_ITEMS) {
    doc_set_error(d, p, "E0001",
                  "top-level item count exceeds documentation limit");
    lang_module_free(mod);
    lang_tokens_free(tokens);
    return 1;
  }
  DocComments comments;
  scan_comments(src, len, tokens, n_tokens, &comments);
  if (comments.oom) {
    free(comments.items);
    doc_set_error(d, p, "E0001", "out of memory");
    lang_module_free(mod);
    lang_tokens_free(tokens);
    return 1;
  }
  DocBlock *blocks = NULL;
  size_t n_blocks = 0;
  if (!doc_build_comments(src, comments.items, comments.count, out, &blocks,
                          &n_blocks)) {
    free(comments.items);
    doc_set_error(d, p, "E0001", "out of memory or documentation size limit");
    doc_model_free(out);
    lang_module_free(mod);
    lang_tokens_free(tokens);
    return 1;
  }
  free(comments.items);

  if (mod->n_items > 0) {
    out->items = (DocItem *)calloc(mod->n_items, sizeof(DocItem));
    if (out->items == NULL) {
      doc_free_blocks(blocks, n_blocks);
      doc_set_error(d, p, "E0001", "out of memory");
      doc_model_free(out);
      lang_module_free(mod);
      lang_tokens_free(tokens);
      return 1;
    }
  }
  out->n_items = mod->n_items;
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    DocItem *di = &out->items[i];
    const char *base_name = it->name != NULL ? it->name : "<drop>";
    di->name = doc_strdup_n(base_name, strlen(base_name));
    di->kind = doc_item_kind_name(it->kind);
    di->is_pub = it->is_pub;
    di->line = it->span.line;
    const DocBlock *blk = NULL;
    if (it->span.line > 1u) {
      blk = doc_find_block(blocks, n_blocks, it->span.line - 1u);
    }
    const char *doc_text = "";
    int has_docs = 0;
    if (blk != NULL && blk->text != NULL &&
        slice_has_nonspace(blk->text, blk->len)) {
      has_docs = 1;
      doc_text = blk->text;
    }
    di->has_docs = has_docs;
    di->doc = doc_strdup_n(doc_text, strlen(doc_text));
    di->signature = doc_build_signature(it);
    if (di->name == NULL || di->doc == NULL || di->signature == NULL) {
      doc_free_blocks(blocks, n_blocks);
      doc_set_error(d, p, "E0001", "out of memory");
      doc_model_free(out);
      lang_module_free(mod);
      lang_tokens_free(tokens);
      return 1;
    }
    if (has_docs) {
      out->n_documented++;
    }
  }
  doc_free_blocks(blocks, n_blocks);
  lang_module_free(mod);
  lang_tokens_free(tokens);
  return 0;
}

/* ---- Markdown rendering ----------------------------------------------- */

static void doc_module_heading(DocBuf *b, const char *path) {
  const char *name = path != NULL ? path : "module";
  const char *slash = strrchr(name, '/');
  if (slash != NULL) {
    name = slash + 1;
  }
  size_t n = strlen(name);
  if (n >= 5u && memcmp(name + n - 5u, ".lore", 5u) == 0) {
    n -= 5u;
  }
  db_append_char(b, '#');
  db_append_char(b, ' ');
  if (n == 0) {
    db_append_cstr(b, "module");
  } else {
    db_append_n(b, name, n);
  }
  db_append_char(b, '\n');
}

static char *doc_model_markdown(const DocModel *m, const char *path,
                                size_t *out_len) {
  DocBuf b;
  db_init(&b);
  doc_module_heading(&b, path);
  if (m->module_doc != NULL && slice_has_nonspace(m->module_doc,
                                                  strlen(m->module_doc))) {
    db_append_char(&b, '\n');
    db_append_cstr(&b, m->module_doc);
    db_append_char(&b, '\n');
  }
  for (size_t i = 0; i < m->n_items; i++) {
    const DocItem *it = &m->items[i];
    db_append_cstr(&b, "\n## ");
    db_append_cstr(&b, it->kind);
    db_append_char(&b, ' ');
    db_append_cstr(&b, it->name);
    db_append_cstr(&b, "\n\n```lang\n");
    db_append_cstr(&b, it->signature);
    db_append_cstr(&b, "\n```\n");
    if (it->has_docs) {
      db_append_char(&b, '\n');
      db_append_cstr(&b, it->doc);
      db_append_char(&b, '\n');
    }
  }
  if (b.len == 0 || (b.data != NULL && b.data[b.len - 1u] != '\n')) {
    db_append_char(&b, '\n');
  }
  char *out = doc_take_buf(&b);
  if (out_len != NULL) {
    *out_len = out != NULL ? strlen(out) : 0;
  }
  return out;
}

/* ---- JSON helpers ------------------------------------------------------ */

static void doc_json_string(FILE *out, const char *s) {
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
        case '\b':
          fputs("\\b", out);
          break;
        case '\f':
          fputs("\\f", out);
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

static void doc_emit_model_json(FILE *out, const DocModel *m, int ok,
                                int include_signature) {
  fputs("{\"schema_version\":1,\"command\":\"doc\",\"ok\":", out);
  fputs(ok ? "true" : "false", out);
  fputs(",\"module_doc\":", out);
  doc_json_string(out, m->module_doc != NULL ? m->module_doc : "");
  fputs(",\"items\":[", out);
  for (size_t i = 0; i < m->n_items; i++) {
    const DocItem *it = &m->items[i];
    if (i > 0) {
      fputc(',', out);
    }
    fputs("{\"name\":", out);
    doc_json_string(out, it->name);
    fputs(",\"kind\":", out);
    doc_json_string(out, it->kind);
    fputs(",\"is_pub\":", out);
    fputs(it->is_pub ? "true" : "false", out);
    fprintf(out, ",\"line\":%lu", (unsigned long)it->line);
    fputs(",\"has_docs\":", out);
    fputs(it->has_docs ? "true" : "false", out);
    fputs(",\"doc\":", out);
    doc_json_string(out, it->doc);
    if (include_signature) {
      fputs(",\"signature\":", out);
      doc_json_string(out, it->signature);
    }
    fputc('}', out);
  }
  fputs("]}\n", out);
}

static void doc_emit_error_json(FILE *out, const LangDiag *d) {
  fputs("{\"schema_version\":1,\"command\":\"doc\",\"ok\":false,"
        "\"module_doc\":\"\",\"items\":[],\"diagnostics\":[{\"code\":",
        out);
  doc_json_string(out, d != NULL ? d->code : "E0001");
  fputs(",\"message\":", out);
  doc_json_string(out, d != NULL ? d->message : "documentation failure");
  fputs(",\"file\":", out);
  doc_json_string(out, d != NULL ? d->file : "<input>");
  fprintf(out, ",\"line\":%lu,\"column\":%lu,\"severity\":\"error\"}]}\n",
          d != NULL ? (unsigned long)d->span.line : 1ul,
          d != NULL ? (unsigned long)d->span.column : 1ul);
}

/* ---- file reading ------------------------------------------------------ */

/* Returns 0 ok, -1 I/O error, -2 too large. */
static int doc_read_file(const char *path, char **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t n = (size_t)sz;
  char *buf = (char *)malloc(n + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = 0;
  if (n > 0) {
    got = fread(buf, 1, n, f);
  }
  if (got != n || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[n] = '\0';
  *out_buf = buf;
  *out_len = n;
  return 0;
}

static void doc_emit_size_error(const char *path, int json, LangDiag *diag) {
  doc_set_error(diag, path, "E0001", "file exceeds maximum size (256 MiB)");
  if (json) {
    doc_emit_error_json(stdout, diag);
  } else {
    lang_diag_render_human(stderr, diag, NULL, 0);
  }
}

/* ---- public API -------------------------------------------------------- */

char *lang_doc_extract_source(const char *src, size_t len, const char *path,
                              size_t *out_len, int *out_items,
                              int *out_documented) {
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (out_items != NULL) {
    *out_items = 0;
  }
  if (out_documented != NULL) {
    *out_documented = 0;
  }
  if (src == NULL && len != 0) {
    return NULL;
  }
  if (src == NULL) {
    src = "";
  }
  DocModel model;
  LangDiag diag;
  if (doc_build_model(src, len, path, &model, &diag) != 0) {
    doc_model_free(&model);
    return NULL;
  }
  if (out_items != NULL) {
    *out_items = (int)model.n_items;
  }
  if (out_documented != NULL) {
    *out_documented = (int)model.n_documented;
  }
  char *md = doc_model_markdown(&model, path, out_len);
  doc_model_free(&model);
  return md;
}

int lang_doc_check_file(const char *path, int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file for 'doc'\n");
    return 2;
  }
  char *src = NULL;
  size_t len = 0;
  int rr = doc_read_file(path, &src, &len);
  LangDiag diag;
  lang_diag_init(&diag);
  if (rr == -2) {
    doc_emit_size_error(path, json, &diag);
    return 1;
  }
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  DocModel model;
  if (doc_build_model(src, len, path, &model, &diag) != 0) {
    if (json) {
      doc_emit_error_json(stdout, &diag);
    } else {
      lang_diag_render_human(stderr, &diag, src, len);
    }
    free(src);
    doc_model_free(&model);
    return 1;
  }
  int ok = 1;
  for (size_t i = 0; i < model.n_items; i++) {
    if (model.items[i].is_pub && !model.items[i].has_docs) {
      ok = 0;
      if (!json) {
        fprintf(stderr,
                "%s:%lu: error: missing doc comment for pub %s '%s'\n", path,
                (unsigned long)model.items[i].line, model.items[i].kind,
                model.items[i].name);
      }
    }
  }
  if (json) {
    doc_emit_model_json(stdout, &model, ok, 0);
  }
  doc_model_free(&model);
  free(src);
  return ok ? 0 : 1;
}

int lang_doc_file(const char *path, int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file for 'doc'\n");
    return 2;
  }
  char *src = NULL;
  size_t len = 0;
  int rr = doc_read_file(path, &src, &len);
  LangDiag diag;
  lang_diag_init(&diag);
  if (rr == -2) {
    doc_emit_size_error(path, json, &diag);
    return 1;
  }
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  DocModel model;
  if (doc_build_model(src, len, path, &model, &diag) != 0) {
    if (json) {
      doc_emit_error_json(stdout, &diag);
    } else {
      lang_diag_render_human(stderr, &diag, src, len);
    }
    doc_model_free(&model);
    free(src);
    return 1;
  }
  if (json) {
    doc_emit_model_json(stdout, &model, 1, 1);
  } else {
    size_t md_len = 0;
    char *md = doc_model_markdown(&model, path, &md_len);
    if (md == NULL) {
      fprintf(stderr, "lang: error: out of memory generating docs for '%s'\n",
              path);
      doc_model_free(&model);
      free(src);
      return 1;
    }
    if (md_len > 0) {
      (void)fwrite(md, 1, md_len, stdout);
    }
    free(md);
  }
  doc_model_free(&model);
  free(src);
  return 0;
}
