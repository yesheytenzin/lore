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
} FmtItems;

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
  while (i < end && !its->oom) {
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
  memset(its, 0, sizeof(*its));
  for (size_t i = 0; i < n_tokens; i++) {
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
  return !its->oom;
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
    case LANG_TOK_KW_NEEDS:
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

static void sb_indent(StrBuf *b, int indent) {
  if (indent <= 0) {
    return;
  }
  size_t n = (size_t)indent * 4u;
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

static int format_items(const char *src, const FmtItems *its, StrBuf *out) {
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

  for (size_t i = 0; i < its->count; i++) {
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
      } else {
        sb_append_block_comment(out, src + it->offset, it->length);
        at_line_start = 0;
        if (!pending_newline) {
          comment_space = 1;
        }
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
    } else if (is_comment && gap_newlines && !at_line_start) {
      ensure_line_break(out, &at_line_start, blank_gap);
      blank_done = blank_gap;
      comment_space = 0;
    }

    if (blank_gap && !blank_done && at_line_start && prev_item != NULL) {
      ensure_blank_line(out);
      blank_done = 1;
    }
    (void)blank_done;

    if (is_comment) {
      if (at_line_start) {
        sb_indent(out, indent);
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
      } else {
        int was_own_line = at_line_start || gap_newlines;
        sb_append_block_comment(out, src + it->offset, it->length);
        at_line_start = 0;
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
      sb_indent(out, indent);
      at_line_start = 0;
      comment_space = 0;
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

  if (out->len > 0 && out->data[out->len - 1u] != '\n') {
    sb_append_char(out, '\n');
  }
  return !out->oom;
}

/* ---- public API ------------------------------------------------------- */

char *lang_fmt_source(const char *src, size_t len, size_t *out_len,
                      int *changed) {
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (changed != NULL) {
    *changed = 0;
  }
  if (src == NULL && len != 0) {
    return NULL;
  }
  if (src == NULL) {
    src = "";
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

  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_buffer(src, len, "<fmt>", &tokens, &n_tokens, &diag) != 0) {
    lang_tokens_free(tokens);
    return NULL;
  }

  FmtItems its;
  int ok = build_items(src, len, tokens, n_tokens, &its);
  lang_tokens_free(tokens);

  StrBuf out;
  sb_init(&out);
  if (!ok) {
    free(its.items);
    return NULL;
  }
  if (!format_items(src, &its, &out)) {
    free(its.items);
    sb_free(&out);
    return NULL;
  }
  free(its.items);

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

int lang_fmt_file(const char *path, int check, int write, int json) {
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
  char *formatted = lang_fmt_source(src, len, &out_len, &changed);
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
