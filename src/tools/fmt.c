#include "fmt.h"

#include "../frontend/diag.h"
#include "../frontend/lexer.h"
#include "../frontend/parser.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- small growable string buffer ------------------------------------ */

typedef struct StrBuf {
  char *data;
  size_t len;
  size_t cap;
  int oom;
} StrBuf;

static void sb_init(StrBuf *b) {
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
  b->oom = 0;
}

static void sb_free(StrBuf *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

static void sb_reserve(StrBuf *b, size_t extra) {
  if (b->oom) {
    return;
  }
  if (extra > SIZE_MAX - b->len - 1u) {
    b->oom = 1;
    return;
  }
  size_t need = b->len + extra + 1u;
  if (need <= b->cap) {
    return;
  }
  size_t cap = b->cap == 0 ? 128u : b->cap;
  while (cap < need) {
    if (cap > SIZE_MAX / 2u) {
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

static void sb_append_n(StrBuf *b, const char *s, size_t n) {
  if (n == 0) {
    return;
  }
  sb_reserve(b, n);
  if (b->oom) {
    return;
  }
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void sb_append_char(StrBuf *b, char c) { sb_append_n(b, &c, 1u); }

/* Insert a line break plus `indent * indent_width` spaces at `pos`.  If the
 * byte already at `pos` is a single separator space, consume it so wrapped
 * continuation lines do not start with a stray blank. */
static void sb_insert_break(StrBuf *b, size_t pos, int indent,
                            int indent_width) {
  if (b->oom || pos > b->len) {
    return;
  }
  size_t skip = (pos < b->len && b->data[pos] == ' ') ? 1u : 0u;
  size_t ind = 0;
  if (indent > 0 && indent_width > 0) {
    ind = (size_t)indent * (size_t)indent_width;
  }
  if (ind > SIZE_MAX - 2u || ind + 1u > SIZE_MAX - b->len) {
    b->oom = 1;
    return;
  }
  size_t add = ind + 1u;
  size_t new_len = b->len - skip + add;
  sb_reserve(b, add);
  if (b->oom) {
    return;
  }
  memmove(b->data + pos + add, b->data + pos + skip, b->len - pos - skip);
  b->data[pos] = '\n';
  if (ind > 0) {
    memset(b->data + pos + 1u, ' ', ind);
  }
  b->len = new_len;
  b->data[b->len] = '\0';
}

/* Current byte column (distance from the last newline). */
static int out_column(const StrBuf *b) {
  size_t start = b->len;
  while (start > 0 && b->data[start - 1u] != '\n') {
    start--;
  }
  return (int)(b->len - start);
}

/* ---- lexer tokens + comments as formatting items --------------------- */

typedef enum FmtItemKind {
  FMT_TOKEN = 0,
  FMT_LINE_COMMENT,
  FMT_BLOCK_COMMENT
} FmtItemKind;

typedef struct FmtItem {
  FmtItemKind kind;
  LangToken tok; /* valid for FMT_TOKEN */
  size_t offset;
  size_t length;
  uint32_t start_line;
  uint32_t end_line;
} FmtItem;

typedef struct FmtItems {
  FmtItem *items;
  size_t count;
  size_t cap;
  int oom;
  int cancelled;
  LangFmtCancelFn cancel;
  void *cancel_ud;
} FmtItems;

static int fmt_cancelled(FmtItems *its) {
  if (its->cancelled) {
    return 1;
  }
  if (its->cancel != NULL && its->cancel(its->cancel_ud) != 0) {
    its->cancelled = 1;
    return 1;
  }
  return 0;
}

static void items_push(FmtItems *its, FmtItem item) {
  if (its->oom) {
    return;
  }
  if (its->count == its->cap) {
    size_t cap = its->cap == 0 ? 64u : its->cap * 2u;
    if (cap < its->cap) {
      its->oom = 1;
      return;
    }
    FmtItem *grown = (FmtItem *)realloc(its->items, cap * sizeof(FmtItem));
    if (grown == NULL) {
      its->oom = 1;
      return;
    }
    its->items = grown;
    its->cap = cap;
  }
  its->items[its->count++] = item;
}

/* Scan the whitespace/comment gap src[*pos..end).  Tokens are already known to
 * be lexically valid, so the gap can only contain whitespace and comments. */
static void scan_gap(const char *src, size_t end, size_t *pos_io,
                     uint32_t *line_io, FmtItems *its) {
  size_t i = *pos_io;
  uint32_t line = *line_io;
  while (i < end && !its->oom && !fmt_cancelled(its)) {
    unsigned char c = (unsigned char)src[i];
    if (i == 0 && end >= 3u && (unsigned char)src[0] == 0xEFu &&
        (unsigned char)src[1] == 0xBBu && (unsigned char)src[2] == 0xBFu) {
      i += 3u;
      continue;
    }
    if (c == '\r') {
      i++;
      if (i < end && src[i] == '\n') {
        i++;
      }
      line++;
      continue;
    }
    if (c == '\n') {
      i++;
      line++;
      continue;
    }
    if (c == ' ' || c == '\t') {
      i++;
      continue;
    }
    if (c == '/' && i + 1u < end && src[i + 1u] == '/') {
      size_t start = i;
      uint32_t sl = line;
      i += 2u;
      while (i < end && src[i] != '\n' && src[i] != '\r') {
        i++;
      }
      FmtItem it;
      memset(&it, 0, sizeof(it));
      it.kind = FMT_LINE_COMMENT;
      it.offset = start;
      it.length = i - start;
      it.start_line = sl;
      it.end_line = sl;
      items_push(its, it);
      continue;
    }
    if (c == '/' && i + 1u < end && src[i + 1u] == '*') {
      size_t start = i;
      uint32_t sl = line;
      unsigned depth = 1u;
      i += 2u;
      while (i < end && depth > 0) {
        if (src[i] == '/' && i + 1u < end && src[i + 1u] == '*') {
          depth++;
          i += 2u;
        } else if (src[i] == '*' && i + 1u < end && src[i + 1u] == '/') {
          depth--;
          i += 2u;
        } else if (src[i] == '\r') {
          i++;
          if (i < end && src[i] == '\n') {
            i++;
          }
          line++;
        } else if (src[i] == '\n') {
          i++;
          line++;
        } else {
          i++;
        }
      }
      FmtItem it;
      memset(&it, 0, sizeof(it));
      it.kind = FMT_BLOCK_COMMENT;
      it.offset = start;
      it.length = i - start;
      it.start_line = sl;
      it.end_line = line;
      items_push(its, it);
      continue;
    }
    /* Unreachable for lexically valid input; skip defensively. */
    i++;
  }
  *pos_io = i;
  *line_io = line;
}

static int build_items(const char *src, size_t len, const LangToken *tokens,
                       size_t n_tokens, FmtItems *its) {
  size_t pos = 0;
  uint32_t line = 1;
  for (size_t i = 0; i < n_tokens; i++) {
    if ((i & 63u) == 0u && fmt_cancelled(its)) {
      return 0;
    }
    if (tokens[i].kind == LANG_TOK_EOF) {
      break;
    }
    size_t off = (size_t)tokens[i].offset;
    size_t tlen = (size_t)tokens[i].length;
    if (off < pos || off + tlen > len) {
      return 0;
    }
    scan_gap(src, off, &pos, &line, its);
    if (its->oom) {
      return 0;
    }
    FmtItem it;
    memset(&it, 0, sizeof(it));
    it.kind = FMT_TOKEN;
    it.tok = tokens[i];
    it.offset = off;
    it.length = tlen;
    it.start_line = tokens[i].line;
    it.end_line = tokens[i].end_line;
    items_push(its, it);
    pos = off + tlen;
    line = tokens[i].end_line;
  }
  scan_gap(src, len, &pos, &line, its);
  return !its->oom && !its->cancelled;
}

/* ---- token classification and spacing -------------------------------- */

static int is_word_kind(LangTokenKind k) {
  return k == LANG_TOK_IDENT || k == LANG_TOK_INT || k == LANG_TOK_FLOAT ||
         k == LANG_TOK_STRING ||
         (k >= LANG_TOK_KW_FN && k <= LANG_TOK_KW_WHERE);
}

static int is_binary_op(LangTokenKind k) {
  switch (k) {
    case LANG_TOK_PLUS:
    case LANG_TOK_MINUS:
    case LANG_TOK_STAR:
    case LANG_TOK_SLASH:
    case LANG_TOK_PERCENT:
    case LANG_TOK_AMP:
    case LANG_TOK_AMPAMP:
    case LANG_TOK_PIPE:
    case LANG_TOK_PIPEPIPE:
    case LANG_TOK_CARET:
    case LANG_TOK_LT:
    case LANG_TOK_GT:
    case LANG_TOK_LE:
    case LANG_TOK_GE:
    case LANG_TOK_EQEQ:
    case LANG_TOK_NE:
    case LANG_TOK_SHL:
    case LANG_TOK_SHR:
    case LANG_TOK_EQ:
    case LANG_TOK_PLUSEQ:
    case LANG_TOK_MINUSEQ:
    case LANG_TOK_STAREQ:
    case LANG_TOK_SLASHEQ:
    case LANG_TOK_PERCENTEQ:
    case LANG_TOK_QUESTIONQUESTION:
      return 1;
    default:
      return 0;
  }
}

static int is_unary_start_prev(LangTokenKind prev) {
  if (is_binary_op(prev)) {
    return 1;
  }
  switch (prev) {
    case LANG_TOK_LPAREN:
    case LANG_TOK_LBRACKET:
    case LANG_TOK_LBRACE:
    case LANG_TOK_COMMA:
    case LANG_TOK_SEMI:
    case LANG_TOK_COLON:
    case LANG_TOK_COLONCOLON:
    case LANG_TOK_DOT:
    case LANG_TOK_DOTDOT:
    case LANG_TOK_ARROW:
    case LANG_TOK_FATARROW:
    case LANG_TOK_QUESTION:
    case LANG_TOK_KW_RETURN:
    case LANG_TOK_KW_IF:
    case LANG_TOK_KW_WHILE:
    case LANG_TOK_KW_FOR:
    case LANG_TOK_KW_MATCH:
    case LANG_TOK_KW_ELSE:
    case LANG_TOK_KW_MOVE:
    case LANG_TOK_KW_MUT:
    case LANG_TOK_KW_DEFER:
    case LANG_TOK_KW_ERRDEFER:
    case LANG_TOK_KW_WHERE:
    case LANG_TOK_KW_AS:
      return 1;
    default:
      return 0;
  }
}

static int is_unary_operator(LangTokenKind k, LangTokenKind prev,
                             int have_prev) {
  if (k == LANG_TOK_BANG || k == LANG_TOK_TILDE) {
    return 1;
  }
  if (k == LANG_TOK_PLUS || k == LANG_TOK_MINUS || k == LANG_TOK_AMP ||
      k == LANG_TOK_STAR) {
    if (!have_prev) {
      return 1;
    }
    return is_unary_start_prev(prev);
  }
  return 0;
}

static int is_closing_token(LangTokenKind k) {
  switch (k) {
    case LANG_TOK_RPAREN:
    case LANG_TOK_RBRACKET:
    case LANG_TOK_RBRACE:
    case LANG_TOK_COMMA:
    case LANG_TOK_SEMI:
    case LANG_TOK_DOT:
    case LANG_TOK_QUESTION:
    case LANG_TOK_COLON:
    case LANG_TOK_COLONCOLON:
      return 1;
    default:
      return 0;
  }
}

static int is_control_keyword(LangTokenKind k) {
  switch (k) {
    case LANG_TOK_KW_IF:
    case LANG_TOK_KW_WHILE:
    case LANG_TOK_KW_FOR:
    case LANG_TOK_KW_MATCH:
    case LANG_TOK_KW_RETURN:
    case LANG_TOK_KW_ELSE:
      return 1;
    default:
      return 0;
  }
}

/* Decide whether one space is needed between prev and curr. */
static int space_before(LangTokenKind curr, int curr_unary,
                        LangTokenKind prev, int prev_unary, int have_prev) {
  if (!have_prev) {
    return 0;
  }
  if (is_closing_token(curr)) {
    return 0;
  }
  if (prev == LANG_TOK_LPAREN || prev == LANG_TOK_LBRACKET ||
      prev == LANG_TOK_DOT || prev == LANG_TOK_COLONCOLON ||
      prev == LANG_TOK_AT || prev == LANG_TOK_HASH ||
      prev == LANG_TOK_BANG || prev == LANG_TOK_TILDE) {
    return 0;
  }
  if (prev_unary) {
    if (is_binary_op(curr) || curr == LANG_TOK_BANG ||
        curr == LANG_TOK_TILDE || curr == LANG_TOK_ARROW ||
        curr == LANG_TOK_FATARROW) {
      return 1; /* keep unary sequences from merging into a token */
    }
    return 0;
  }
  if (prev == LANG_TOK_COLON || prev == LANG_TOK_COMMA ||
      prev == LANG_TOK_ARROW || prev == LANG_TOK_FATARROW ||
      prev == LANG_TOK_DOTDOT || is_binary_op(prev)) {
    return 1;
  }
  if (curr == LANG_TOK_ARROW || curr == LANG_TOK_FATARROW ||
      curr == LANG_TOK_DOTDOT) {
    return 1;
  }
  if (is_binary_op(curr) || curr == LANG_TOK_BANG ||
      curr == LANG_TOK_TILDE) {
    if (curr_unary) {
      return is_word_kind(prev) || prev == LANG_TOK_RPAREN ||
             prev == LANG_TOK_RBRACKET || prev == LANG_TOK_RBRACE;
    }
    return 1;
  }
  if (curr == LANG_TOK_LPAREN) {
    if (is_control_keyword(prev) || prev == LANG_TOK_STRING ||
        prev == LANG_TOK_KW_TEST) {
      return 1;
    }
    return 0;
  }
  if (curr == LANG_TOK_LBRACKET) {
    return is_control_keyword(prev) || prev == LANG_TOK_KW_MOVE;
  }
  if (curr == LANG_TOK_LBRACE) {
    return 1;
  }
  if (is_word_kind(curr)) {
    if (is_word_kind(prev) || prev == LANG_TOK_RPAREN ||
        prev == LANG_TOK_RBRACKET || prev == LANG_TOK_RBRACE ||
        prev == LANG_TOK_QUESTION) {
      return 1;
    }
    return 0;
  }
  return 0;
}

/* ---- emitter ---------------------------------------------------------- */

static void sb_indent(StrBuf *b, int indent, int indent_width) {
  if (indent <= 0 || indent_width <= 0) {
    return;
  }
  size_t n = (size_t)indent * (size_t)indent_width;
  for (size_t i = 0; i < n; i++) {
    sb_append_char(b, ' ');
  }
}

/* Append a block comment, normalizing line endings and trimming trailing
 * horizontal whitespace on each line. */
static void sb_append_block_comment(StrBuf *b, const char *text, size_t len) {
  size_t i = 0;
  while (i < len) {
    size_t start = i;
    while (i < len && text[i] != '\n' && text[i] != '\r') {
      i++;
    }
    size_t end = i;
    while (end > start && (text[end - 1u] == ' ' || text[end - 1u] == '\t')) {
      end--;
    }
    sb_append_n(b, text + start, end - start);
    if (i < len) {
      if (text[i] == '\r' && i + 1u < len && text[i + 1u] == '\n') {
        i += 2u;
      } else {
        i++;
      }
      sb_append_char(b, '\n');
    }
  }
}

static void sb_append_line_comment(StrBuf *b, const char *text, size_t len) {
  while (len > 0 && (text[len - 1u] == ' ' || text[len - 1u] == '\t' ||
                     text[len - 1u] == '\r')) {
    len--;
  }
  sb_append_n(b, text, len);
}

static void ensure_line_break(StrBuf *b, int *at_line_start, int blank_gap) {
  if (b->len > 0) {
    if (b->data[b->len - 1u] != '\n') {
      sb_append_char(b, '\n');
    }
    if (blank_gap) {
      if (!(b->len >= 2u && b->data[b->len - 1u] == '\n' &&
            b->data[b->len - 2u] == '\n')) {
        sb_append_char(b, '\n');
      }
    }
  }
  *at_line_start = 1;
}

static void ensure_blank_line(StrBuf *b) {
  if (b->len == 0) {
    return;
  }
  if (!(b->len >= 2u && b->data[b->len - 1u] == '\n' &&
        b->data[b->len - 2u] == '\n')) {
    if (b->data[b->len - 1u] != '\n') {
      sb_append_char(b, '\n');
    }
    sb_append_char(b, '\n');
  }
}

static LangTokenKind next_token_kind(const FmtItems *its, size_t from) {
  for (size_t j = from; j < its->count; j++) {
    if (its->items[j].kind == FMT_TOKEN) {
      return its->items[j].tok.kind;
    }
  }
  return LANG_TOK_EOF;
}

typedef struct FmtImportStmt {
  size_t start;
  size_t end; /* exclusive */
  char *key;
} FmtImportStmt;

static void free_import_stmts(FmtImportStmt *stmts, size_t n) {
  if (stmts == NULL) {
    return;
  }
  for (size_t i = 0; i < n; i++) {
    free(stmts[i].key);
    stmts[i].key = NULL;
  }
  free(stmts);
}

/* Sort and deduplicate the leading contiguous block of `import path;`
 * statements.  Comments inside or attached to the block, multi-statement
 * lines, and blank-line-separated groups are left untouched so the transform
 * is always safe and deterministic.  Returns 1 on success (including when no
 * change is applied), 0 on allocation failure. */
static int organize_imports(const char *src, FmtItems *its) {
  if (its->count == 0 || its->oom) {
    return !its->oom;
  }
  size_t first_import = 0;
  while (first_import < its->count &&
         its->items[first_import].kind != FMT_TOKEN) {
    first_import++;
  }
  if (first_import >= its->count ||
      its->items[first_import].tok.kind != LANG_TOK_KW_IMPORT) {
    return 1;
  }

  FmtImportStmt *stmts = NULL;
  size_t n = 0;
  size_t cap = 0;
  size_t pos = first_import;
  uint32_t prev_semi_line = 0;
  int have_prev = 0;
  size_t block_end = first_import;
  int skip = 0;

  while (pos < its->count && !skip) {
    if (fmt_cancelled(its)) {
      free_import_stmts(stmts, n);
      return 0;
    }
    const FmtItem *it = &its->items[pos];
    if (it->kind != FMT_TOKEN) {
      /* A comment after the import region is fine, but a comment between
       * imports means the block is not safely reorderable. */
      int later_import = 0;
      for (size_t z = pos + 1u; z < its->count; z++) {
        if (its->items[z].kind != FMT_TOKEN) {
          continue;
        }
        if (its->items[z].tok.kind == LANG_TOK_KW_IMPORT) {
          later_import = 1;
        }
        break;
      }
      if (later_import) {
        skip = 1;
      }
      break;
    }
    if (it->tok.kind != LANG_TOK_KW_IMPORT) {
      break;
    }
    if (have_prev && it->start_line > prev_semi_line + 1u) {
      break; /* blank line separates groups: keep only the first group */
    }
    if (have_prev && it->start_line <= prev_semi_line) {
      skip = 1; /* multiple imports on one physical line: not safe */
      break;
    }
    size_t j = pos;
    int found_semi = 0;
    while (j < its->count) {
      if (its->items[j].kind != FMT_TOKEN) {
        skip = 1;
        break;
      }
      if (its->items[j].tok.kind == LANG_TOK_SEMI) {
        found_semi = 1;
        break;
      }
      j++;
    }
    if (skip) {
      break;
    }
    if (!found_semi) {
      skip = 1;
      break;
    }
    if (j + 1u < its->count &&
        its->items[j + 1u].kind != FMT_TOKEN &&
        its->items[j + 1u].start_line == its->items[j].end_line) {
      skip = 1; /* trailing comment attached to an import line */
      break;
    }
    size_t klen = 0;
    for (size_t k = pos + 1u; k < j; k++) {
      klen += its->items[k].length;
    }
    char *key = (char *)malloc(klen + 1u);
    if (key == NULL) {
      free_import_stmts(stmts, n);
      return 0;
    }
    size_t ko = 0;
    for (size_t k = pos + 1u; k < j; k++) {
      memcpy(key + ko, src + its->items[k].offset, its->items[k].length);
      ko += its->items[k].length;
    }
    key[klen] = '\0';
    if (n == cap) {
      size_t ncap = cap == 0 ? 8u : cap * 2u;
      FmtImportStmt *grown = (FmtImportStmt *)realloc(
          stmts, ncap * sizeof(FmtImportStmt));
      if (grown == NULL) {
        free(key);
        free_import_stmts(stmts, n);
        return 0;
      }
      stmts = grown;
      cap = ncap;
    }
    stmts[n].start = pos;
    stmts[n].end = j + 1u;
    stmts[n].key = key;
    n++;
    prev_semi_line = its->items[j].end_line;
    have_prev = 1;
    pos = j + 1u;
    block_end = pos;
  }
  if (skip || n < 2) {
    free_import_stmts(stmts, n);
    return 1;
  }

  int already = 1;
  for (size_t i = 0; i + 1u < n; i++) {
    if (strcmp(stmts[i].key, stmts[i + 1u].key) >= 0) {
      already = 0;
      break;
    }
  }
  if (already) {
    free_import_stmts(stmts, n);
    return 1;
  }

  /* Deterministic insertion sort by canonical import path. */
  for (size_t i = 1; i < n; i++) {
    FmtImportStmt cur = stmts[i];
    size_t j = i;
    while (j > 0 && strcmp(stmts[j - 1u].key, cur.key) > 0) {
      stmts[j] = stmts[j - 1u];
      j--;
    }
    stmts[j] = cur;
  }
  size_t uniq = 0;
  for (size_t i = 0; i < n; i++) {
    if (uniq > 0 && strcmp(stmts[uniq - 1u].key, stmts[i].key) == 0) {
      free(stmts[i].key);
      stmts[i].key = NULL;
    } else {
      if (uniq != i) {
        stmts[uniq] = stmts[i];
        stmts[i].key = NULL;
      }
      uniq++;
    }
  }

  size_t block_items = block_end - first_import;
  size_t new_block_items = 0;
  for (size_t i = 0; i < uniq; i++) {
    new_block_items += stmts[i].end - stmts[i].start;
  }
  size_t new_count = its->count - block_items + new_block_items;
  FmtItem *arr = (FmtItem *)malloc(new_count * sizeof(FmtItem));
  if (arr == NULL) {
    free_import_stmts(stmts, uniq);
    return 0;
  }
  size_t out = 0;
  for (size_t i = 0; i < first_import; i++) {
    arr[out++] = its->items[i];
  }
  uint32_t base_line = its->items[first_import].start_line;
  uint32_t new_last_line = base_line + (uint32_t)(uniq - 1u);
  for (size_t i = 0; i < uniq; i++) {
    uint32_t ln = base_line + (uint32_t)i;
    for (size_t k = stmts[i].start; k < stmts[i].end; k++) {
      FmtItem item = its->items[k];
      item.start_line = ln;
      item.end_line = ln;
      arr[out++] = item;
    }
  }
  for (size_t i = block_end; i < its->count; i++) {
    FmtItem item = its->items[i];
    if (item.start_line >= prev_semi_line) {
      uint32_t diff = item.start_line - prev_semi_line;
      item.start_line = new_last_line + diff;
    }
    if (item.end_line >= prev_semi_line) {
      uint32_t diff = item.end_line - prev_semi_line;
      item.end_line = new_last_line + diff;
    }
    arr[out++] = item;
  }
  if (out != new_count) {
    free(arr);
    free_import_stmts(stmts, uniq);
    return 0;
  }
  free(its->items);
  its->items = arr;
  its->count = new_count;
  its->cap = new_count;
  free_import_stmts(stmts, uniq);
  return 1;
}

static int can_break_after(LangTokenKind k, int unary) {
  if (k == LANG_TOK_COMMA) {
    return 1;
  }
  if (is_binary_op(k) && !unary) {
    return 1;
  }
  return k == LANG_TOK_ARROW || k == LANG_TOK_FATARROW;
}

static int format_items(const char *src, FmtItems *its,
                        const LangFmtOptions *opts, StrBuf *out) {
  int indent = 0;
  int at_line_start = 1;
  int pending_newline = 0;
  int paren_depth = 0;
  int bracket_depth = 0;
  int have_prev_tok = 0;
  int prev_unary = 0;
  LangTokenKind prev_tok = LANG_TOK_EOF;
  int comment_space = 0;
  const FmtItem *prev_item = NULL;
  uint32_t prev_item_end_line = 0;
  int cand_valid = 0;
  size_t cand_pos = 0;
  int cand_indent = 0;

  for (size_t i = 0; i < its->count; i++) {
    if ((i & 63u) == 0u && fmt_cancelled(its)) {
      return 0;
    }
    const FmtItem *it = &its->items[i];
    int is_comment = it->kind != FMT_TOKEN;
    int same_line = prev_item != NULL && it->start_line == prev_item_end_line;
    int gap_newlines = prev_item != NULL && it->start_line > prev_item_end_line;
    int blank_gap =
        prev_item != NULL && it->start_line > prev_item_end_line + 1u;
    int blank_done = 0;

    /* Trailing comment attached to the current output line (e.g. after ';'). */
    if (pending_newline && is_comment && same_line && !at_line_start) {
      if (out->len > 0 && out->data[out->len - 1u] != ' ' &&
          out->data[out->len - 1u] != '\n') {
        sb_append_char(out, ' ');
      }
      if (it->kind == FMT_LINE_COMMENT) {
        sb_append_line_comment(out, src + it->offset, it->length);
        sb_append_char(out, '\n');
        at_line_start = 1;
        pending_newline = 0;
        comment_space = 0;
        cand_valid = 0;
      } else {
        sb_append_block_comment(out, src + it->offset, it->length);
        at_line_start = 0;
        if (!pending_newline) {
          comment_space = 1;
        }
        cand_valid = 0;
      }
      prev_item = it;
      prev_item_end_line = it->end_line;
      continue;
    }

    if (pending_newline) {
      ensure_line_break(out, &at_line_start, blank_gap);
      blank_done = blank_gap;
      pending_newline = 0;
      comment_space = 0;
      cand_valid = 0;
    } else if (is_comment && gap_newlines && !at_line_start) {
      ensure_line_break(out, &at_line_start, blank_gap);
      blank_done = blank_gap;
      comment_space = 0;
      cand_valid = 0;
    }

    if (blank_gap && !blank_done && at_line_start && prev_item != NULL) {
      ensure_blank_line(out);
      blank_done = 1;
    }
    (void)blank_done;

    if (is_comment) {
      if (at_line_start) {
        sb_indent(out, indent, opts->indent_width);
      } else if (out->len > 0 && out->data[out->len - 1u] != ' ' &&
                 out->data[out->len - 1u] != '\n') {
        sb_append_char(out, ' ');
      }
      if (it->kind == FMT_LINE_COMMENT) {
        sb_append_line_comment(out, src + it->offset, it->length);
        sb_append_char(out, '\n');
        at_line_start = 1;
        pending_newline = 0;
        comment_space = 0;
        cand_valid = 0;
      } else {
        int was_own_line = at_line_start || gap_newlines;
        sb_append_block_comment(out, src + it->offset, it->length);
        at_line_start = 0;
        cand_valid = 0;
        if (was_own_line) {
          pending_newline = 1;
          comment_space = 0;
        } else {
          pending_newline = 0;
          comment_space = 1;
        }
      }
      prev_item = it;
      prev_item_end_line = it->end_line;
      continue;
    }

    /* Token. */
    LangTokenKind k = it->tok.kind;
    int curr_unary = is_unary_operator(k, prev_tok, have_prev_tok);

    if (k == LANG_TOK_RBRACE && indent > 0) {
      indent--;
    }

    if (at_line_start) {
      sb_indent(out, indent, opts->indent_width);
      at_line_start = 0;
      comment_space = 0;
      cand_valid = 0;
    } else {
      if (comment_space) {
        if (!is_closing_token(k)) {
          sb_append_char(out, ' ');
        }
        comment_space = 0;
        if (is_closing_token(k)) {
          /* no automatic spacing before closing punctuation */
        }
      } else if (space_before(k, curr_unary, prev_tok, prev_unary,
                              have_prev_tok)) {
        sb_append_char(out, ' ');
      }
    }

    sb_append_n(out, src + it->offset, it->length);

    /* Soft-wrap long lines at the last safe token boundary.  This depends
     * only on the token stream and output columns, so formatting remains
     * deterministic and idempotent. */
    if (opts->line_width > 0 && cand_valid && !is_closing_token(k) &&
        out_column(out) > opts->line_width && cand_pos < out->len) {
      sb_insert_break(out, cand_pos, cand_indent, opts->indent_width);
      if (out->oom) {
        return 0;
      }
      cand_valid = 0;
    }
    if (can_break_after(k, curr_unary)) {
      cand_pos = out->len;
      cand_indent = indent + 1;
      cand_valid = 1;
    }

    /* Update depth/scheduling based on the token just emitted. */
    if (k == LANG_TOK_LBRACE) {
      indent++;
      int next_is_rbrace =
          (i + 1u < its->count && its->items[i + 1u].kind == FMT_TOKEN &&
           its->items[i + 1u].tok.kind == LANG_TOK_RBRACE);
      pending_newline = next_is_rbrace ? 0 : 1;
      comment_space = 0;
    } else if (k == LANG_TOK_RBRACE) {
      LangTokenKind nk = next_token_kind(its, i + 1u);
      if (nk == LANG_TOK_KW_ELSE || nk == LANG_TOK_SEMI ||
          nk == LANG_TOK_COMMA || nk == LANG_TOK_RPAREN ||
          nk == LANG_TOK_RBRACKET || nk == LANG_TOK_DOT ||
          nk == LANG_TOK_QUESTION) {
        pending_newline = 0;
      } else {
        pending_newline = 1;
      }
      comment_space = 0;
    } else if (k == LANG_TOK_SEMI) {
      pending_newline = paren_depth == 0 && bracket_depth == 0 ? 1 : 0;
      comment_space = 0;
    } else if (k == LANG_TOK_COMMA) {
      if (paren_depth == 0 && bracket_depth == 0) {
        pending_newline = 1;
      } else {
        pending_newline = 0;
      }
      comment_space = 0;
    } else {
      if (paren_depth == 0 && bracket_depth == 0) {
        pending_newline = 0;
      }
    }

    if (k == LANG_TOK_LPAREN) {
      paren_depth++;
    } else if (k == LANG_TOK_RPAREN) {
      if (paren_depth > 0) {
        paren_depth--;
      }
    } else if (k == LANG_TOK_LBRACKET) {
      bracket_depth++;
    } else if (k == LANG_TOK_RBRACKET) {
      if (bracket_depth > 0) {
        bracket_depth--;
      }
    }

    prev_tok = k;
    have_prev_tok = 1;
    prev_unary = curr_unary && (is_binary_op(k) || k == LANG_TOK_BANG ||
                                k == LANG_TOK_TILDE);
    prev_item = it;
    prev_item_end_line = it->end_line;
  }

  if (opts->trailing_newline) {
    if (out->len > 0 && out->data[out->len - 1u] != '\n') {
      sb_append_char(out, '\n');
    }
  } else {
    while (out->len > 0 && out->data[out->len - 1u] == '\n') {
      out->len--;
    }
    if (out->data != NULL) {
      out->data[out->len] = '\0';
    }
  }
  return !out->oom;
}

/* ---- public API ------------------------------------------------------- */

void lang_fmt_options_init(LangFmtOptions *opts) {
  if (opts == NULL) {
    return;
  }
  opts->line_width = 0;       /* no soft wrap: preserve historical default */
  opts->indent_width = 4;
  opts->organize_imports = 0;
  opts->trailing_newline = 1;
}

static char *fmt_source_common(const char *src, size_t len,
                               const LangFmtOptions *opts, size_t *out_len,
                               int *changed, int *out_cancelled,
                               LangFmtCancelFn cancel, void *cancel_ud) {
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (changed != NULL) {
    *changed = 0;
  }
  if (out_cancelled != NULL) {
    *out_cancelled = 0;
  }
  if (src == NULL && len != 0) {
    return NULL;
  }
  if (src == NULL) {
    src = "";
  }
  LangFmtOptions defaults;
  if (opts == NULL) {
    lang_fmt_options_init(&defaults);
    opts = &defaults;
  }
  if (opts->line_width < 0 || opts->indent_width < 0 ||
      opts->indent_width > 16) {
    return NULL;
  }
  if (cancel != NULL && cancel(cancel_ud) != 0) {
    if (out_cancelled != NULL) {
      *out_cancelled = 1;
    }
    return NULL;
  }

  /* Refuse to format files that do not parse. */
  LangDiag diag;
  lang_diag_init(&diag);
  LangModule *mod = NULL;
  if (lang_parse_source("<fmt>", src, len, &mod, &diag) != 0) {
    if (mod != NULL) {
      lang_module_free(mod);
    }
    return NULL;
  }
  if (mod != NULL) {
    lang_module_free(mod);
  }
  if (cancel != NULL && cancel(cancel_ud) != 0) {
    if (out_cancelled != NULL) {
      *out_cancelled = 1;
    }
    return NULL;
  }

  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_buffer(src, len, "<fmt>", &tokens, &n_tokens, &diag) != 0) {
    lang_tokens_free(tokens);
    return NULL;
  }
  if (cancel != NULL && cancel(cancel_ud) != 0) {
    lang_tokens_free(tokens);
    if (out_cancelled != NULL) {
      *out_cancelled = 1;
    }
    return NULL;
  }

  FmtItems its;
  memset(&its, 0, sizeof(its));
  its.cancel = cancel;
  its.cancel_ud = cancel_ud;
  int ok = build_items(src, len, tokens, n_tokens, &its);
  lang_tokens_free(tokens);

  StrBuf out;
  sb_init(&out);
  if (its.cancelled) {
    free(its.items);
    if (out_cancelled != NULL) {
      *out_cancelled = 1;
    }
    return NULL;
  }
  if (!ok) {
    free(its.items);
    return NULL;
  }
  if (opts->organize_imports && !organize_imports(src, &its)) {
    int cancelled = its.cancelled;
    free(its.items);
    if (out_cancelled != NULL) {
      *out_cancelled = cancelled ? 1 : 0;
    }
    return NULL;
  }
  if (!format_items(src, &its, opts, &out)) {
    int cancelled = its.cancelled;
    free(its.items);
    sb_free(&out);
    if (out_cancelled != NULL) {
      *out_cancelled = cancelled ? 1 : 0;
    }
    return NULL;
  }
  free(its.items);

  if (cancel != NULL && cancel(cancel_ud) != 0) {
    sb_free(&out);
    if (out_cancelled != NULL) {
      *out_cancelled = 1;
    }
    return NULL;
  }
  size_t result_len = out.len;
  int differs = (result_len != len) || (len > 0 && memcmp(out.data, src, len) != 0);
  if (out.data == NULL) {
    out.data = (char *)malloc(1u);
    if (out.data == NULL) {
      return NULL;
    }
    out.data[0] = '\0';
  }
  if (out_len != NULL) {
    *out_len = result_len;
  }
  if (changed != NULL) {
    *changed = differs;
  }
  return out.data;
}

char *lang_fmt_source_with_options(const char *src, size_t len,
                                   const LangFmtOptions *opts,
                                   size_t *out_len, int *changed) {
  return fmt_source_common(src, len, opts, out_len, changed, NULL, NULL,
                           NULL);
}

char *lang_fmt_source_cancellable(const char *src, size_t len,
                                  size_t *out_len, int *changed,
                                  int *out_cancelled, LangFmtCancelFn cancel,
                                  void *ud) {
  return fmt_source_common(src, len, NULL, out_len, changed, out_cancelled,
                           cancel, ud);
}

char *lang_fmt_source(const char *src, size_t len, size_t *out_len,
                      int *changed) {
  LangFmtOptions opts;
  lang_fmt_options_init(&opts);
  return lang_fmt_source_with_options(src, len, &opts, out_len, changed);
}

static void print_json_string(FILE *out, const char *s) {
  fputc('"', out);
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
  fputc('"', out);
}

/* Read a whole file. Returns 0 ok, -1 I/O error, -2 too large. */
static int read_whole_file(const char *path, char **out_buf, size_t *out_len) {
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

/* ---- strict config loader -------------------------------------------- */

static int fmt_cfg_fail(char *err, size_t cap, int line, const char *msg) {
  if (err != NULL && cap > 0) {
    (void)snprintf(err, cap, "line %d: %s", line, msg);
  }
  return -1;
}

static void fmt_cfg_trim(const char *text, size_t *start, size_t *end) {
  while (*start < *end &&
         (text[*start] == ' ' || text[*start] == '\t')) {
    (*start)++;
  }
  while (*end > *start &&
         (text[*end - 1u] == ' ' || text[*end - 1u] == '\t')) {
    (*end)--;
  }
}

static int fmt_cfg_parse_uint(const char *text, size_t start, size_t end,
                              int *out) {
  if (start >= end || end - start > 9u) {
    return 0;
  }
  long v = 0;
  for (size_t i = start; i < end; i++) {
    char c = text[i];
    if (c < '0' || c > '9') {
      return 0;
    }
    v = v * 10 + (long)(c - '0');
    if (v > 1000000L) {
      return 0;
    }
  }
  *out = (int)v;
  return 1;
}

static int fmt_cfg_parse_bool(const char *text, size_t start, size_t end,
                              int *out) {
  size_t n = end - start;
  if (n == 4u && memcmp(text + start, "true", 4u) == 0) {
    *out = 1;
    return 1;
  }
  if (n == 5u && memcmp(text + start, "false", 5u) == 0) {
    *out = 0;
    return 1;
  }
  return 0;
}

int lang_fmt_parse_config(const char *text, size_t len, LangFmtOptions *opts,
                          char *err, size_t err_cap) {
  LangFmtOptions tmp;
  lang_fmt_options_init(&tmp);
  if (text == NULL && len != 0) {
    if (err != NULL && err_cap > 0) {
      (void)snprintf(err, err_cap, "missing config text");
    }
    return -1;
  }
  if (text == NULL) {
    text = "";
  }
  if (err != NULL && err_cap > 0) {
    err[0] = '\0';
  }
  size_t i = 0;
  if (len >= 3u && (unsigned char)text[0] == 0xEFu &&
      (unsigned char)text[1] == 0xBBu && (unsigned char)text[2] == 0xBFu) {
    i = 3u;
  }
  int line = 1;
  unsigned seen = 0;
  while (i < len) {
    size_t ls = i;
    while (i < len && text[i] != '\n') {
      i++;
    }
    size_t le = i;
    if (i < len) {
      i++;
    }
    if (le > ls && text[le - 1u] == '\r') {
      le--;
    }
    size_t hash = ls;
    while (hash < le && text[hash] != '#') {
      hash++;
    }
    le = hash;
    fmt_cfg_trim(text, &ls, &le);
    if (ls == le) {
      line++;
      continue;
    }
    if (text[ls] == '[') {
      size_t ns = ls + 1u;
      size_t ne = le;
      if (ne > ns && text[ne - 1u] == ']') {
        ne--;
      } else {
        return fmt_cfg_fail(err, err_cap, line,
                            "malformed section header");
      }
      fmt_cfg_trim(text, &ns, &ne);
      size_t nlen = ne - ns;
      int known = (nlen == 3u && memcmp(text + ns, "fmt", 3u) == 0) ||
                  (nlen == 6u && memcmp(text + ns, "format", 6u) == 0);
      if (!known) {
        return fmt_cfg_fail(err, err_cap, line, "unknown section header");
      }
      line++;
      continue;
    }
    size_t eq = ls;
    while (eq < le && text[eq] != '=') {
      eq++;
    }
    if (eq == le) {
      return fmt_cfg_fail(err, err_cap, line, "expected 'key = value'");
    }
    size_t ks = ls;
    size_t ke = eq;
    fmt_cfg_trim(text, &ks, &ke);
    size_t vs = eq + 1u;
    size_t ve = le;
    fmt_cfg_trim(text, &vs, &ve);
    if (ks == ke) {
      return fmt_cfg_fail(err, err_cap, line, "missing key");
    }
    if (vs == ve) {
      return fmt_cfg_fail(err, err_cap, line, "missing value");
    }
    size_t klen = ke - ks;
    const char *key = text + ks;
    if ((klen == 10u && memcmp(key, "line_width", 10u) == 0) ||
        (klen == 5u && memcmp(key, "width", 5u) == 0)) {
      if ((seen & 1u) != 0) {
        return fmt_cfg_fail(err, err_cap, line, "duplicate key 'line_width'");
      }
      int v = 0;
      if (!fmt_cfg_parse_uint(text, vs, ve, &v) || v > 10000) {
        return fmt_cfg_fail(err, err_cap, line,
                            "invalid line_width (expected 0..10000)");
      }
      tmp.line_width = v;
      seen |= 1u;
    } else if ((klen == 6u && memcmp(key, "indent", 6u) == 0) ||
               (klen == 12u && memcmp(key, "indent_width", 12u) == 0)) {
      if ((seen & 2u) != 0) {
        return fmt_cfg_fail(err, err_cap, line, "duplicate key 'indent'");
      }
      int v = 0;
      if (!fmt_cfg_parse_uint(text, vs, ve, &v) || v > 16) {
        return fmt_cfg_fail(err, err_cap, line,
                            "invalid indent (expected 0..16)");
      }
      tmp.indent_width = v;
      seen |= 2u;
    } else if (klen == 16u &&
               memcmp(key, "organize_imports", 16u) == 0) {
      if ((seen & 4u) != 0) {
        return fmt_cfg_fail(err, err_cap, line,
                            "duplicate key 'organize_imports'");
      }
      int v = 0;
      if (!fmt_cfg_parse_bool(text, vs, ve, &v)) {
        return fmt_cfg_fail(err, err_cap, line,
                            "invalid organize_imports (expected true/false)");
      }
      tmp.organize_imports = v;
      seen |= 4u;
    } else if (klen == 16u &&
               memcmp(key, "trailing_newline", 16u) == 0) {
      if ((seen & 8u) != 0) {
        return fmt_cfg_fail(err, err_cap, line,
                            "duplicate key 'trailing_newline'");
      }
      int v = 0;
      if (!fmt_cfg_parse_bool(text, vs, ve, &v)) {
        return fmt_cfg_fail(err, err_cap, line,
                            "invalid trailing_newline (expected true/false)");
      }
      tmp.trailing_newline = v;
      seen |= 8u;
    } else {
      return fmt_cfg_fail(err, err_cap, line, "unknown key");
    }
    line++;
  }
  if (opts != NULL) {
    *opts = tmp;
  }
  return 0;
}

int lang_fmt_load_config(const char *path, LangFmtOptions *opts, char *err,
                         size_t err_cap) {
  if (err != NULL && err_cap > 0) {
    err[0] = '\0';
  }
  if (path == NULL) {
    if (err != NULL && err_cap > 0) {
      (void)snprintf(err, err_cap, "missing config path");
    }
    return -1;
  }
  char *buf = NULL;
  size_t len = 0;
  int rr = read_whole_file(path, &buf, &len);
  if (rr == -2) {
    if (err != NULL && err_cap > 0) {
      (void)snprintf(err, err_cap, "%s: config file too large", path);
    }
    return -2;
  }
  if (rr != 0) {
    if (err != NULL && err_cap > 0) {
      (void)snprintf(err, err_cap, "%s: cannot read config file", path);
    }
    return -1;
  }
  if (len > 65536u) {
    free(buf);
    if (err != NULL && err_cap > 0) {
      (void)snprintf(err, err_cap, "%s: config file too large", path);
    }
    return -2;
  }
  char perr[256];
  perr[0] = '\0';
  int rc = lang_fmt_parse_config(buf, len, opts, perr, sizeof(perr));
  free(buf);
  if (rc != 0) {
    if (err != NULL && err_cap > 0) {
      (void)snprintf(err, err_cap, "%s: %s", path, perr);
    }
    return -2;
  }
  return 0;
}

static int write_whole_file_atomic(const char *path, const char *data,
                                   size_t len) {
  size_t plen = strlen(path);
  const char *suffix = ".tmp.XXXXXX";
  size_t slen = strlen(suffix);
  char *tmp = (char *)malloc(plen + slen + 1u);
  if (tmp == NULL) {
    return 0;
  }
  memcpy(tmp, path, plen);
  memcpy(tmp + plen, suffix, slen + 1u);
  int fd = mkstemp(tmp);
  if (fd < 0) {
    free(tmp);
    return 0;
  }
  mode_t mode = 0;
  struct stat st;
  int have_mode = stat(path, &st) == 0;
  if (have_mode) {
    mode = st.st_mode & 07777;
  }
  size_t off = 0;
  int ok = 1;
  while (off < len) {
    ssize_t w = write(fd, data + off, len - off);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      ok = 0;
      break;
    }
    off += (size_t)w;
  }
  if (ok && have_mode) {
    if (fchmod(fd, mode) != 0) {
      ok = 0;
    }
  }
  if (ok && fsync(fd) != 0) {
    ok = 0;
  }
  if (close(fd) != 0) {
    ok = 0;
  }
  if (ok) {
    if (rename(tmp, path) != 0) {
      ok = 0;
    }
  }
  if (!ok) {
    unlink(tmp);
  }
  free(tmp);
  return ok;
}

static void emit_fmt_json(int ok, int changed, const char *path, int json) {
  if (json) {
    fputs("{\"schema_version\":1,\"command\":\"fmt\",\"ok\":", stdout);
    fputs(ok ? "true" : "false", stdout);
    fputs(",\"changed\":", stdout);
    fputs(changed ? "true" : "false", stdout);
    fputs(",\"files\":[{\"path\":", stdout);
    print_json_string(stdout, path != NULL ? path : "");
    fputs(",\"changed\":", stdout);
    fputs(changed ? "true" : "false", stdout);
    fputs("}]}\n", stdout);
  }
}

int lang_fmt_file_with_options(const char *path, int check, int write, int json,
                               const LangFmtOptions *opts) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file for 'fmt'\n");
    return 2;
  }
  char *src = NULL;
  size_t len = 0;
  int rr = read_whole_file(path, &src, &len);
  if (rr == -2) {
    LangDiag d;
    lang_diag_init(&d);
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 2;
    (void)lang_diag_set(&d, "E0001", path, sp,
                        "file exceeds maximum size (256 MiB)");
    if (!json) {
      lang_diag_render_human(stderr, &d, NULL, 0);
    }
    emit_fmt_json(0, 0, path, json);
    return 1;
  }
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }

  size_t out_len = 0;
  int changed = 0;
  char *formatted =
      lang_fmt_source_with_options(src, len, opts, &out_len, &changed);
  if (formatted == NULL) {
    /* Produce the syntax diagnostic for the user. */
    LangDiag d;
    lang_diag_init(&d);
    LangModule *mod = NULL;
    int prc = lang_parse_source(path, src, len, &mod, &d);
    if (mod != NULL) {
      lang_module_free(mod);
    }
    if (prc != 0 && d.has_error) {
      if (!json) {
        lang_diag_render_human(stderr, &d, src, len);
      }
    } else {
      fprintf(stderr, "lang: error: cannot format '%s'\n", path);
    }
    free(src);
    emit_fmt_json(0, 0, path, json);
    return 1;
  }

  int do_write = write && !check;
  int rc = 0;
  if (check) {
    rc = changed ? 1 : 0;
    if (changed && !json) {
      fprintf(stderr, "%s: would reformat\n", path);
    }
  } else if (do_write) {
    if (changed && !write_whole_file_atomic(path, formatted, out_len)) {
      fprintf(stderr, "lang: error: cannot write '%s': %s\n", path,
              strerror(errno));
      rc = 2;
    }
  } else {
    rc = changed ? 1 : 0;
  }
  if (rc == 0 || rc == 1) {
    emit_fmt_json(rc != 2, changed, path, json);
  }
  free(formatted);
  free(src);
  return rc;
}

int lang_fmt_file(const char *path, int check, int write, int json) {
  LangFmtOptions opts;
  lang_fmt_options_init(&opts);
  return lang_fmt_file_with_options(path, check, write, json, &opts);
}
