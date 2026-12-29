#include "doc.h"

#include "../frontend/ast.h"
#include "../frontend/diag.h"
#include "../frontend/frontend.h"
#include "../frontend/lexer.h"
#include "../frontend/parser.h"
#include "../vm/vm.h"

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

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
  uint32_t doc_line;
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
      if (it->as.fn.n_provides > 0) {
        db_append_cstr(&b, " provide { ");
        for (size_t i = 0; i < it->as.fn.n_provides; i++) {
          if (i > 0) {
            db_append_cstr(&b, ", ");
          }
          sig_append_path(&b, &it->as.fn.provides[i]);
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
      db_append_cstr(&b, "test \"");
      db_append_cstr(&b, name);
      db_append_cstr(&b, "\"");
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
    di->doc_line = 0;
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
    if (has_docs && blk != NULL) {
      di->doc_line = blk->start_line;
    }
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
    if (strcmp(it->kind, "test") == 0) {
      db_append_char(&b, '"');
      db_append_cstr(&b, it->name);
      db_append_char(&b, '"');
    } else {
      db_append_cstr(&b, it->name);
    }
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

/* ---- reference tree generation ---------------------------------------- */

static const char DOC_GENERATED_MARKER[] =
    "<!-- generated by lang doc; do not edit -->\n";

typedef struct DocPathList {
  char **items;
  size_t n;
  size_t cap;
} DocPathList;

static void doc_paths_free(DocPathList *l) {
  if (l == NULL) {
    return;
  }
  for (size_t i = 0; i < l->n; i++) {
    free(l->items[i]);
  }
  free(l->items);
  memset(l, 0, sizeof(*l));
}

static int doc_paths_push(DocPathList *l, char *s) {
  if (l->n == l->cap) {
    size_t nc = l->cap == 0 ? 8u : l->cap * 2u;
    char **grown = (char **)realloc(l->items, nc * sizeof(*grown));
    if (grown == NULL) {
      return 0;
    }
    l->items = grown;
    l->cap = nc;
  }
  l->items[l->n++] = s;
  return 1;
}

static int doc_cmp_str_ptr(const void *a, const void *b) {
  const char *sa = *(const char *const *)a;
  const char *sb = *(const char *const *)b;
  return strcmp(sa, sb);
}

static char *doc_strdup(const char *s) {
  if (s == NULL) {
    s = "";
  }
  return doc_strdup_n(s, strlen(s));
}

static char *doc_path_join(const char *a, const char *b) {
  size_t na = strlen(a);
  size_t nb = strlen(b);
  int slash = na > 0 && a[na - 1u] != '/';
  char *out = (char *)malloc(na + (size_t)slash + nb + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, a, na);
  size_t pos = na;
  if (slash) {
    out[pos++] = '/';
  }
  memcpy(out + pos, b, nb);
  out[pos + nb] = '\0';
  return out;
}

static int doc_has_suffix(const char *s, const char *suffix) {
  size_t ns = strlen(s);
  size_t nf = strlen(suffix);
  return ns >= nf && strcmp(s + ns - nf, suffix) == 0;
}

static int doc_mkdir_p(const char *path) {
  struct stat st;
  if (stat(path, &st) == 0) {
    return S_ISDIR(st.st_mode) ? 0 : -1;
  }
  char *tmp = doc_strdup(path);
  if (tmp == NULL) {
    return -1;
  }
  size_t n = strlen(tmp);
  while (n > 1 && tmp[n - 1u] == '/') {
    tmp[--n] = '\0';
  }
  for (char *p = tmp + 1; *p != '\0'; p++) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        free(tmp);
        return -1;
      }
      *p = '/';
    }
  }
  int rc = 0;
  if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
    rc = -1;
  }
  if (rc == 0 && stat(tmp, &st) == 0 && !S_ISDIR(st.st_mode)) {
    rc = -1;
  }
  free(tmp);
  return rc;
}

static int doc_collect_lore(const char *path, int root_list, DocPathList *out) {
  struct stat st;
  if (stat(path, &st) != 0) {
    return -1;
  }
  if (S_ISREG(st.st_mode)) {
    if (root_list != 0 && !doc_has_suffix(path, ".lore")) {
      return 0;
    }
    char *copy = doc_strdup(path);
    if (copy == NULL || !doc_paths_push(out, copy)) {
      free(copy);
      return -1;
    }
    return 0;
  }
  if (!S_ISDIR(st.st_mode)) {
    return -1;
  }
  DIR *d = opendir(path);
  if (d == NULL) {
    return -1;
  }
  DocPathList names;
  memset(&names, 0, sizeof(names));
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
      continue;
    }
    char *copy = doc_strdup(ent->d_name);
    if (copy == NULL || !doc_paths_push(&names, copy)) {
      free(copy);
      closedir(d);
      doc_paths_free(&names);
      return -1;
    }
  }
  closedir(d);
  if (names.n > 1) {
    qsort(names.items, names.n, sizeof(char *), doc_cmp_str_ptr);
  }
  int rc = 0;
  for (size_t i = 0; i < names.n && rc == 0; i++) {
    char *child = doc_path_join(path, names.items[i]);
    if (child == NULL) {
      rc = -1;
      break;
    }
    rc = doc_collect_lore(child, 1, out);
    free(child);
  }
  doc_paths_free(&names);
  return rc;
}

static char *doc_sanitize_filename(const char *s) {
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '-') {
      out[i] = (char)c;
    } else {
      out[i] = '_';
    }
  }
  out[n] = '\0';
  return out;
}

static char *doc_module_id(const char *root, const char *path) {
  const char *rel = path;
  if (root != NULL && strcmp(root, ".") != 0) {
    size_t nr = strlen(root);
    if (strncmp(path, root, nr) == 0 && path[nr] == '/') {
      rel = path + nr + 1u;
    }
  } else if (root != NULL && strcmp(root, ".") == 0) {
    if (strncmp(path, "./", 2) == 0) {
      rel = path + 2;
    }
  } else {
    const char *slash = strrchr(path, '/');
    if (slash != NULL) {
      rel = slash + 1;
    }
  }
  size_t n = strlen(rel);
  if (n >= 5u && memcmp(rel + n - 5u, ".lore", 5u) == 0) {
    n -= 5u;
  }
  char *tmp = doc_strdup_n(rel, n);
  if (tmp == NULL) {
    return NULL;
  }
  size_t m = strlen(tmp);
  for (size_t i = 0; i < m; i++) {
    char c = tmp[i];
    if (c == '/' || c == '\\' || c == '.') {
      tmp[i] = '-';
    } else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-')) {
      tmp[i] = '_';
    }
  }
  if (m == 0) {
    free(tmp);
    return doc_strdup("module");
  }
  return tmp;
}

typedef struct DocFileOut {
  char *rel;
  char *content;
  size_t len;
} DocFileOut;

typedef struct DocOutList {
  DocFileOut *items;
  size_t n;
  size_t cap;
} DocOutList;

static void doc_out_free(DocOutList *l) {
  if (l == NULL) {
    return;
  }
  for (size_t i = 0; i < l->n; i++) {
    free(l->items[i].rel);
    free(l->items[i].content);
  }
  free(l->items);
  memset(l, 0, sizeof(*l));
}

static int doc_out_add(DocOutList *l, DocBuf *content, const char *rel) {
  if (content->oom || content->limit_hit) {
    return 0;
  }
  if (l->n == l->cap) {
    size_t nc = l->cap == 0 ? 8u : l->cap * 2u;
    DocFileOut *grown = (DocFileOut *)realloc(l->items, nc * sizeof(*grown));
    if (grown == NULL) {
      return 0;
    }
    l->items = grown;
    l->cap = nc;
  }
  char *rel_copy = doc_strdup(rel);
  char *body = doc_take_buf(content);
  if (rel_copy == NULL || body == NULL) {
    free(rel_copy);
    free(body);
    return 0;
  }
  l->items[l->n].rel = rel_copy;
  l->items[l->n].content = body;
  l->items[l->n].len = strlen(body);
  l->n++;
  return 1;
}

static int doc_name_is_used(const DocOutList *l, const char *rel) {
  for (size_t i = 0; i < l->n; i++) {
    if (strcmp(l->items[i].rel, rel) == 0) {
      return 1;
    }
  }
  return 0;
}

static int doc_cmp_items(const void *a, const void *b) {
  const DocItem *ia = *(const DocItem *const *)a;
  const DocItem *ib = *(const DocItem *const *)b;
  int k = strcmp(ia->kind, ib->kind);
  if (k != 0) {
    return k;
  }
  int n = strcmp(ia->name, ib->name);
  if (n != 0) {
    return n;
  }
  if (ia->line < ib->line) {
    return -1;
  }
  if (ia->line > ib->line) {
    return 1;
  }
  return 0;
}

typedef struct DocModuleRef {
  char *id;
  char *source;
  DocModel model;
} DocModuleRef;

static int doc_cmp_modules(const void *a, const void *b) {
  const DocModuleRef *ma = (const DocModuleRef *)a;
  const DocModuleRef *mb = (const DocModuleRef *)b;
  return strcmp(ma->id, mb->id);
}

static int doc_write_tree(const char *out_dir, const DocOutList *outs) {
  /* Refuse to touch any existing file that we did not generate. */
  for (size_t i = 0; i < outs->n; i++) {
    char *full = doc_path_join(out_dir, outs->items[i].rel);
    if (full == NULL) {
      return 2;
    }
    FILE *f = fopen(full, "rb");
    if (f != NULL) {
      char prefix[sizeof(DOC_GENERATED_MARKER)];
      size_t got = fread(prefix, 1, sizeof(DOC_GENERATED_MARKER) - 1u, f);
      fclose(f);
      if (got != sizeof(DOC_GENERATED_MARKER) - 1u ||
          memcmp(prefix, DOC_GENERATED_MARKER,
                 sizeof(DOC_GENERATED_MARKER) - 1u) != 0) {
        fprintf(stderr,
                "lang: error: refusing to overwrite non-generated file '%s'\n",
                full);
        free(full);
        return 2;
      }
    }
    free(full);
  }
  for (size_t i = 0; i < outs->n; i++) {
    char *full = doc_path_join(out_dir, outs->items[i].rel);
    if (full == NULL) {
      return 2;
    }
    FILE *f = fopen(full, "wb");
    if (f == NULL) {
      fprintf(stderr, "lang: error: cannot write '%s': %s\n", full,
              strerror(errno));
      free(full);
      return 2;
    }
    size_t wrote = outs->items[i].len > 0
                       ? fwrite(outs->items[i].content, 1, outs->items[i].len,
                                f)
                       : 0;
    int close_rc = fclose(f);
    if (wrote != outs->items[i].len || close_rc != 0) {
      fprintf(stderr, "lang: error: failed writing '%s'\n", full);
      free(full);
      return 2;
    }
    free(full);
  }
  return 0;
}

int lang_doc_reference_tree(const char *path, const char *out_dir) {
  if (path == NULL || out_dir == NULL) {
    fprintf(stderr, "lang: error: missing input or output directory for doc\n");
    return 2;
  }
  struct stat in_st;
  if (stat(path, &in_st) != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  int input_is_dir = S_ISDIR(in_st.st_mode) ? 1 : 0;
  DocPathList files;
  memset(&files, 0, sizeof(files));
  if (doc_collect_lore(path, 0, &files) != 0) {
    fprintf(stderr, "lang: error: cannot scan '%s'\n", path);
    doc_paths_free(&files);
    return 2;
  }
  if (files.n > 1) {
    qsort(files.items, files.n, sizeof(char *), doc_cmp_str_ptr);
  }
  if (input_is_dir && path[0] == '.' && path[1] == '/' && path[2] != '\0') {
    /* Keep ids relative to the directory argument as spelled. */
  }
  const char *root = input_is_dir ? path : NULL;
  DocModuleRef *mods = NULL;
  size_t n_mods = 0;
  if (files.n > 0) {
    mods = (DocModuleRef *)calloc(files.n, sizeof(*mods));
    if (mods == NULL) {
      doc_paths_free(&files);
      fprintf(stderr, "lang: error: out of memory generating docs\n");
      return 1;
    }
  }
  int rc = 0;
  for (size_t i = 0; i < files.n && rc == 0; i++) {
    char *src = NULL;
    size_t len = 0;
    int rr = doc_read_file(files.items[i], &src, &len);
    LangDiag diag;
    lang_diag_init(&diag);
    if (rr == -2) {
      doc_emit_size_error(files.items[i], 0, &diag);
      rc = 1;
      break;
    }
    if (rr != 0) {
      fprintf(stderr, "lang: error: cannot read '%s': %s\n", files.items[i],
              strerror(errno));
      rc = 2;
      break;
    }
    DocModuleRef *mr = &mods[n_mods];
    if (doc_build_model(src, len, files.items[i], &mr->model, &diag) != 0) {
      lang_diag_render_human(stderr, &diag, src, len);
      doc_model_free(&mr->model);
      free(src);
      rc = 1;
      break;
    }
    free(src);
    mr->source = doc_strdup(files.items[i]);
    mr->id = doc_module_id(root, files.items[i]);
    if (mr->source == NULL || mr->id == NULL) {
      doc_model_free(&mr->model);
      free(mr->source);
      free(mr->id);
      fprintf(stderr, "lang: error: out of memory generating docs\n");
      rc = 1;
      break;
    }
    n_mods++;
  }
  if (rc == 0 && doc_mkdir_p(out_dir) != 0) {
    fprintf(stderr, "lang: error: cannot create output directory '%s'\n",
            out_dir);
    rc = 2;
  }
  /* Make module ids unique using deterministic suffixes. */
  for (size_t i = 0; i < n_mods && rc == 0; i++) {
    for (size_t j = 0; j < i; j++) {
      if (strcmp(mods[i].id, mods[j].id) == 0) {
        char suffix[32];
        (void)snprintf(suffix, sizeof(suffix), "-%lu",
                       (unsigned long)(i + 1u));
        size_t need = strlen(mods[j].id) + strlen(suffix) + 1u;
        char *fresh = (char *)malloc(need);
        if (fresh == NULL) {
          rc = 1;
          break;
        }
        (void)snprintf(fresh, need, "%s%s", mods[j].id, suffix);
        free(mods[i].id);
        mods[i].id = fresh;
        break;
      }
    }
  }
  if (rc == 0 && n_mods > 1) {
    qsort(mods, n_mods, sizeof(*mods), doc_cmp_modules);
  }
  DocOutList outs;
  memset(&outs, 0, sizeof(outs));
  DocBuf index;
  db_init(&index);
  db_append_cstr(&index, DOC_GENERATED_MARKER);
  db_append_cstr(&index, "# Lang API reference\n");
  if (n_mods == 0) {
    db_append_cstr(&index, "\nNo modules.\n");
  }
  for (size_t mi = 0; mi < n_mods && rc == 0; mi++) {
    DocModuleRef *mr = &mods[mi];
    const DocItem **sorted = NULL;
    if (mr->model.n_items > 0) {
      sorted = (const DocItem **)calloc(mr->model.n_items, sizeof(*sorted));
      if (sorted == NULL) {
        rc = 1;
        break;
      }
      for (size_t i = 0; i < mr->model.n_items; i++) {
        sorted[i] = &mr->model.items[i];
      }
      qsort(sorted, mr->model.n_items, sizeof(*sorted), doc_cmp_items);
    }
    char module_page[512];
    (void)snprintf(module_page, sizeof(module_page), "%s.md", mr->id);
    db_append_cstr(&index, "\n## ");
    db_append_cstr(&index, mr->id);
    db_append_cstr(&index, "\n\n");
    db_append_cstr(&index, "[");
    db_append_cstr(&index, mr->id);
    db_append_cstr(&index, "](");
    db_append_cstr(&index, module_page);
    db_append_cstr(&index, ")\n");
    if (mr->model.module_doc != NULL &&
        slice_has_nonspace(mr->model.module_doc,
                           strlen(mr->model.module_doc))) {
      db_append_cstr(&index, "\n");
      db_append_cstr(&index, mr->model.module_doc);
      db_append_cstr(&index, "\n");
    }
    DocBuf modpage;
    db_init(&modpage);
    db_append_cstr(&modpage, DOC_GENERATED_MARKER);
    db_append_cstr(&modpage, "# ");
    db_append_cstr(&modpage, mr->id);
    db_append_cstr(&modpage, "\n");
    if (mr->model.module_doc != NULL &&
        slice_has_nonspace(mr->model.module_doc,
                           strlen(mr->model.module_doc))) {
      db_append_cstr(&modpage, "\n");
      db_append_cstr(&modpage, mr->model.module_doc);
      db_append_cstr(&modpage, "\n");
    }
    db_append_cstr(&modpage, "\n## Items\n\n");
    for (size_t i = 0; i < mr->model.n_items && rc == 0; i++) {
      const DocItem *it = sorted[i];
      char *safe = doc_sanitize_filename(it->name);
      if (safe == NULL) {
        rc = 1;
        break;
      }
      char rel[768];
      (void)snprintf(rel, sizeof(rel), "%s.%s.%s.md", mr->id, it->kind,
                     safe);
      if (doc_name_is_used(&outs, rel)) {
        size_t extra = strlen(rel) + 32u;
        char *unique = (char *)malloc(extra);
        if (unique == NULL) {
          free(safe);
          rc = 1;
          break;
        }
        (void)snprintf(unique, extra, "%s.%lu.md", rel,
                       (unsigned long)it->line);
        size_t ulen = strlen(unique) + 32u;
        char *unique2 = (char *)malloc(ulen);
        if (unique2 == NULL) {
          free(unique);
          free(safe);
          rc = 1;
          break;
        }
        (void)snprintf(unique2, ulen, "%s.%lu.md", unique,
                       (unsigned long)outs.n);
        free(unique);
        if (strlen(unique2) < sizeof(rel)) {
          memcpy(rel, unique2, strlen(unique2) + 1u);
        }
        free(unique2);
      }
      free(safe);
      DocBuf item;
      db_init(&item);
      db_append_cstr(&item, DOC_GENERATED_MARKER);
      db_append_cstr(&item, "# ");
      db_append_cstr(&item, it->kind);
      db_append_cstr(&item, " ");
      db_append_cstr(&item, it->name);
      db_append_cstr(&item, "\n\n[Back to ");
      db_append_cstr(&item, mr->id);
      db_append_cstr(&item, "](");
      db_append_cstr(&item, module_page);
      db_append_cstr(&item, ")\n\n```lang\n");
      db_append_cstr(&item, it->signature);
      db_append_cstr(&item, "\n```\n");
      if (it->has_docs) {
        db_append_cstr(&item, "\n");
        db_append_cstr(&item, it->doc);
        db_append_cstr(&item, "\n");
      }
      if (item.oom || item.limit_hit || !doc_out_add(&outs, &item, rel)) {
        db_free(&item);
        rc = 1;
        break;
      }
      db_append_cstr(&modpage, "- [");
      db_append_cstr(&modpage, it->kind);
      db_append_cstr(&modpage, " ");
      db_append_cstr(&modpage, it->name);
      db_append_cstr(&modpage, "](");
      db_append_cstr(&modpage, rel);
      db_append_cstr(&modpage, ") - `");
      db_append_cstr(&modpage, it->signature);
      db_append_cstr(&modpage, "`\n");
      db_append_cstr(&index, "- [");
      db_append_cstr(&index, it->kind);
      db_append_cstr(&index, " ");
      db_append_cstr(&index, it->name);
      db_append_cstr(&index, "](");
      db_append_cstr(&index, rel);
      db_append_cstr(&index, ")\n");
    }
    free(sorted);
    if (rc == 0) {
      if (modpage.oom || modpage.limit_hit ||
          !doc_out_add(&outs, &modpage, module_page)) {
        db_free(&modpage);
        rc = 1;
      }
    } else {
      db_free(&modpage);
    }
  }
  if (rc == 0) {
    if (index.oom || index.limit_hit || !doc_out_add(&outs, &index, "index.md")) {
      db_free(&index);
      rc = 1;
    }
  } else {
    db_free(&index);
  }
  if (rc == 0) {
    rc = doc_write_tree(out_dir, &outs);
  } else if (rc == 1) {
    fprintf(stderr, "lang: error: out of memory generating docs\n");
  }
  doc_out_free(&outs);
  for (size_t i = 0; i < n_mods; i++) {
    free(mods[i].id);
    free(mods[i].source);
    doc_model_free(&mods[i].model);
  }
  free(mods);
  doc_paths_free(&files);
  return rc;
}

/* ---- doc-tests --------------------------------------------------------- */

typedef struct DocTestResult {
  char *file;
  uint32_t line;
  char *mode;
  char *message;
  int skipped;
  int passed;
} DocTestResult;

typedef struct DocTestList {
  DocTestResult *items;
  size_t n;
  size_t cap;
} DocTestList;

static void doc_tests_free(DocTestList *l) {
  if (l == NULL) {
    return;
  }
  for (size_t i = 0; i < l->n; i++) {
    free(l->items[i].file);
    free(l->items[i].mode);
    free(l->items[i].message);
  }
  free(l->items);
  memset(l, 0, sizeof(*l));
}

static int doc_tests_push(DocTestList *l, const char *file, uint32_t line,
                          const char *mode, int skipped, int passed,
                          const char *message) {
  if (l->n == l->cap) {
    size_t nc = l->cap == 0 ? 8u : l->cap * 2u;
    DocTestResult *grown =
        (DocTestResult *)realloc(l->items, nc * sizeof(*grown));
    if (grown == NULL) {
      return 0;
    }
    l->items = grown;
    l->cap = nc;
  }
  DocTestResult *r = &l->items[l->n];
  memset(r, 0, sizeof(*r));
  r->file = doc_strdup(file);
  r->mode = doc_strdup(mode);
  r->message = doc_strdup(message != NULL ? message : "");
  r->line = line;
  r->skipped = skipped;
  r->passed = passed;
  if (r->file == NULL || r->mode == NULL || r->message == NULL) {
    free(r->file);
    free(r->mode);
    free(r->message);
    return 0;
  }
  l->n++;
  return 1;
}

/* Linear line scanner state over a NUL-terminated doc text. */
static size_t doc_line_end(const char *s, size_t start) {
  size_t i = start;
  while (s[i] != '\0' && s[i] != '\n') {
    i++;
  }
  return i;
}

static int doc_trimmed_fence(const char *s, size_t start, size_t end,
                             size_t *out_after) {
  size_t i = start;
  while (i < end && (s[i] == ' ' || s[i] == '\t')) {
    i++;
  }
  if (end - i < 3u || s[i] != '`' || s[i + 1u] != '`' || s[i + 2u] != '`') {
    return 0;
  }
  if (out_after != NULL) {
    *out_after = i + 3u;
  }
  return 1;
}

static int doc_scan_item_tests(const char *file, const DocItem *it,
                               DocTestList *out) {
  if (it->doc == NULL) {
    return 1;
  }
  const char *doc = it->doc;
  size_t pos = 0;
  size_t line_index = 0;
  while (doc[pos] != '\0') {
    size_t le = doc_line_end(doc, pos);
    size_t after = 0;
    if (!doc_trimmed_fence(doc, pos, le, &after)) {
      pos = doc[le] == '\n' ? le + 1u : le;
      line_index++;
      continue;
    }
    size_t open_line = line_index;
    /* Parse info string (trimmed). */
    size_t ie = le;
    while (ie > after && (doc[ie - 1u] == ' ' || doc[ie - 1u] == '\t')) {
      ie--;
    }
    size_t info_start = after;
    while (info_start < ie &&
           (doc[info_start] == ' ' || doc[info_start] == '\t')) {
      info_start++;
    }
    size_t tok_end = info_start;
    while (tok_end < ie && doc[tok_end] != ' ' && doc[tok_end] != '\t' &&
           doc[tok_end] != ',') {
      tok_end++;
    }
    int recognized = 0;
    const char *mode_ptr = NULL;
    size_t mode_len = 0;
    char mode_buf[32];
    mode_buf[0] = '\0';
    size_t tok_len = tok_end - info_start;
    const char prefix_lang[] = "lang-doc-test";
    const char prefix_lore[] = "lore-doc-test";
    if (tok_len >= sizeof(prefix_lang) - 1u &&
        memcmp(doc + info_start, prefix_lang, sizeof(prefix_lang) - 1u) == 0 &&
        (tok_len == sizeof(prefix_lang) - 1u ||
         doc[info_start + sizeof(prefix_lang) - 1u] == ':')) {
      recognized = 1;
      if (tok_len > sizeof(prefix_lang) - 1u) {
        mode_ptr = doc + info_start + sizeof(prefix_lang);
        mode_len = tok_len - sizeof(prefix_lang);
      }
    } else if (tok_len >= sizeof(prefix_lore) - 1u &&
               memcmp(doc + info_start, prefix_lore,
                      sizeof(prefix_lore) - 1u) == 0 &&
               (tok_len == sizeof(prefix_lore) - 1u ||
                doc[info_start + sizeof(prefix_lore) - 1u] == ':')) {
      recognized = 1;
      if (tok_len > sizeof(prefix_lore) - 1u) {
        mode_ptr = doc + info_start + sizeof(prefix_lore);
        mode_len = tok_len - sizeof(prefix_lore);
      }
    }
    /* Find the closing fence so both supported and unsupported fences skip
     * their body deterministically. */
    size_t scan = doc[le] == '\n' ? le + 1u : le;
    size_t code_start = scan;
    size_t close_line_start = scan;
    int closed = 0;
    size_t close_after = 0;
    while (doc[scan] != '\0') {
      size_t sle = doc_line_end(doc, scan);
      if (doc_trimmed_fence(doc, scan, sle, &close_after)) {
        close_line_start = scan;
        closed = 1;
        break;
      }
      scan = doc[sle] == '\n' ? sle + 1u : sle;
    }
    if (!closed) {
      close_line_start = scan;
    }
    size_t next_pos = scan;
    if (closed) {
      size_t sle = doc_line_end(doc, scan);
      next_pos = doc[sle] == '\n' ? sle + 1u : sle;
    }
    size_t lines_in_block = 0;
    if (closed) {
      for (size_t k = code_start; k < close_line_start; k++) {
        if (doc[k] == '\n') {
          lines_in_block++;
        }
      }
      if (lines_in_block > 0 && close_line_start > code_start &&
          doc[close_line_start - 1u] == '\n') {
        /* newline count already includes the final separator */
      }
    }
    if (!recognized) {
      pos = next_pos;
      line_index = open_line + 1u + lines_in_block + (closed ? 1u : 0u);
      continue;
    }
    /* Determine requested mode. */
    const char *mode = "check";
    if (mode_ptr == NULL) {
      size_t mstart = tok_end;
      while (mstart < ie && (doc[mstart] == ' ' || doc[mstart] == '\t' ||
                             doc[mstart] == ',')) {
        mstart++;
      }
      size_t mend = mstart;
      while (mend < ie && doc[mend] != ' ' && doc[mend] != '\t' &&
             doc[mend] != ',') {
        mend++;
      }
      mode_ptr = doc + mstart;
      mode_len = mend - mstart;
    }
    if (mode_len > 0) {
      size_t copy_len = mode_len < sizeof(mode_buf) - 1u
                            ? mode_len
                            : sizeof(mode_buf) - 1u;
      memcpy(mode_buf, mode_ptr, copy_len);
      mode_buf[copy_len] = '\0';
      mode = mode_buf;
    }
    uint32_t fence_line =
        (it->doc_line > 0 ? it->doc_line : 1u) + (uint32_t)open_line;
    int skip_mode = strcmp(mode, "ignore") == 0 ||
                    strcmp(mode, "skip") == 0;
    int check_mode = strcmp(mode, "check") == 0 ||
                     strcmp(mode, "compile") == 0 ||
                     strcmp(mode, "run") == 0 ||
                     strcmp(mode, "expect-fail") == 0 ||
                     strcmp(mode, "fail") == 0;
    if (!skip_mode && !check_mode) {
      if (!doc_tests_push(out, file, fence_line, mode, 1, 0,
                          "unsupported doc-test mode")) {
        return 0;
      }
      pos = next_pos;
      line_index = open_line + 1u + lines_in_block + (closed ? 1u : 0u);
      continue;
    }
    if (skip_mode) {
      if (!doc_tests_push(out, file, fence_line, mode, 1, 0, "skipped")) {
        return 0;
      }
      pos = next_pos;
      line_index = open_line + 1u + lines_in_block + (closed ? 1u : 0u);
      continue;
    }
    size_t code_len = close_line_start > code_start
                          ? close_line_start - code_start
                          : 0;
    const char *code = doc + code_start;
    int pass = 0;
    char msg[512];
    msg[0] = '\0';
    if (strcmp(mode, "run") == 0) {
      int exit_code = 0;
      char *captured = NULL;
      int status = closed
                       ? lang_vm_run_source("<doc-test>", code, code_len,
                                            &exit_code, &captured)
                       : 1;
      free(captured);
      pass = closed && status == 0 && exit_code == 0;
      if (!pass) {
        (void)snprintf(msg, sizeof(msg), "run failed (status=%d exit=%d)",
                       status, exit_code);
      }
    } else {
      LangDiag diag;
      lang_diag_init(&diag);
      int rc = closed ? lang_check_source("<doc-test>", code, code_len, &diag)
                      : 1;
      int expect_fail = strcmp(mode, "expect-fail") == 0 ||
                        strcmp(mode, "fail") == 0;
      if (expect_fail) {
        pass = rc != 0;
        if (!pass) {
          (void)snprintf(msg, sizeof(msg),
                         "expected compile failure but snippet checked");
        }
      } else {
        pass = rc == 0;
        if (!pass) {
          (void)snprintf(msg, sizeof(msg), "%s: %s",
                         diag.code[0] != '\0' ? diag.code : "E0001",
                         diag.message[0] != '\0' ? diag.message
                                                 : "compile failed");
        }
      }
    }
    if (!doc_tests_push(out, file, fence_line, mode, 0, pass, msg)) {
      return 0;
    }
    pos = next_pos;
    line_index = open_line + 1u + lines_in_block + (closed ? 1u : 0u);
  }
  return 1;
}

static int doc_test_path(const char *path, DocTestList *results) {
  struct stat st;
  if (stat(path, &st) != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  int is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
  DocPathList files;
  memset(&files, 0, sizeof(files));
  if (doc_collect_lore(path, 0, &files) != 0) {
    fprintf(stderr, "lang: error: cannot scan '%s'\n", path);
    doc_paths_free(&files);
    return 2;
  }
  if (!is_dir) {
    /* Direct file inputs are processed regardless of extension. */
    if (files.n == 0) {
      char *copy = doc_strdup(path);
      if (copy == NULL || !doc_paths_push(&files, copy)) {
        free(copy);
        doc_paths_free(&files);
        return 1;
      }
    } else if (strcmp(files.items[0], path) != 0) {
      /* none */
    }
  }
  if (files.n > 1) {
    qsort(files.items, files.n, sizeof(char *), doc_cmp_str_ptr);
  }
  int rc = 0;
  for (size_t i = 0; i < files.n && rc == 0; i++) {
    char *src = NULL;
    size_t len = 0;
    int rr = doc_read_file(files.items[i], &src, &len);
    LangDiag diag;
    lang_diag_init(&diag);
    if (rr == -2) {
      doc_emit_size_error(files.items[i], 0, &diag);
      rc = 1;
      break;
    }
    if (rr != 0) {
      fprintf(stderr, "lang: error: cannot read '%s': %s\n", files.items[i],
              strerror(errno));
      rc = 2;
      break;
    }
    DocModel model;
    if (doc_build_model(src, len, files.items[i], &model, &diag) != 0) {
      lang_diag_render_human(stderr, &diag, src, len);
      doc_model_free(&model);
      free(src);
      rc = 1;
      break;
    }
    for (size_t k = 0; k < model.n_items; k++) {
      if (!doc_scan_item_tests(files.items[i], &model.items[k], results)) {
        fprintf(stderr, "lang: error: out of memory running doc-tests\n");
        rc = 1;
        break;
      }
    }
    doc_model_free(&model);
    free(src);
  }
  doc_paths_free(&files);
  return rc;
}

int lang_doc_test_path(const char *path, int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file for 'doc'\n");
    return 2;
  }
  DocTestList results;
  memset(&results, 0, sizeof(results));
  int rc = doc_test_path(path, &results);
  size_t passed = 0, failed = 0, skipped = 0;
  for (size_t i = 0; i < results.n; i++) {
    if (results.items[i].skipped) {
      skipped++;
    } else if (results.items[i].passed) {
      passed++;
    } else {
      failed++;
    }
  }
  if (rc == 0 && json) {
    fputs("{\"schema_version\":1,\"command\":\"doc-test\",\"ok\":", stdout);
    fputs(failed == 0 ? "true" : "false", stdout);
    fprintf(stdout,
            ",\"summary\":{\"passed\":%lu,\"failed\":%lu,\"skipped\":%lu},"
            "\"tests\":[",
            (unsigned long)passed, (unsigned long)failed,
            (unsigned long)skipped);
    for (size_t i = 0; i < results.n; i++) {
      const DocTestResult *r = &results.items[i];
      if (i > 0) {
        fputc(',', stdout);
      }
      fputs("{\"file\":", stdout);
      doc_json_string(stdout, r->file);
      fprintf(stdout, ",\"line\":%lu,\"mode\":", (unsigned long)r->line);
      doc_json_string(stdout, r->mode);
      fputs(",\"status\":", stdout);
      doc_json_string(stdout, r->skipped ? "skipped"
                                        : (r->passed ? "pass" : "fail"));
      if (!r->skipped && !r->passed) {
        fputs(",\"message\":", stdout);
        doc_json_string(stdout, r->message);
      }
      fputc('}', stdout);
    }
    fputs("]}\n", stdout);
  } else if (rc == 0) {
    for (size_t i = 0; i < results.n; i++) {
      const DocTestResult *r = &results.items[i];
      if (r->skipped) {
        printf("doc-test %s:%lu %s skipped\n", r->file,
               (unsigned long)r->line, r->mode);
      } else if (r->passed) {
        printf("doc-test %s:%lu %s ok\n", r->file, (unsigned long)r->line,
               r->mode);
      } else {
        printf("doc-test %s:%lu %s FAIL: %s\n", r->file,
               (unsigned long)r->line, r->mode, r->message);
      }
    }
    printf("doc-tests: %lu passed, %lu failed, %lu skipped\n",
           (unsigned long)passed, (unsigned long)failed,
           (unsigned long)skipped);
  }
  doc_tests_free(&results);
  if (rc != 0) {
    return rc;
  }
  return failed == 0 ? 0 : 1;
}
