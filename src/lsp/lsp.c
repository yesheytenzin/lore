#include "lsp.h"

#include "json.h"
#include "../frontend/frontend.h"
#include "../tools/fmt.h"
#include "../tools/lint.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- UTF-8 / UTF-16 position conversion ------------------------------- */

/* Decode one UTF-8 scalar at s[pos]. Returns byte width (1..4) and stores the
 * scalar in *cp. Invalid or truncated sequences consume one byte and yield
 * U+FFFD so that malformed buffers never read out of bounds. */
static size_t utf8_next(const unsigned char *s, size_t len, size_t pos,
                        uint32_t *cp) {
  unsigned char b0 = s[pos];
  if (b0 < 0x80u) {
    *cp = b0;
    return 1;
  }
  size_t need = 0;
  unsigned char lo = 0x80u;
  unsigned char hi = 0xBFu;
  uint32_t value = 0;
  if (b0 >= 0xC2u && b0 <= 0xDFu) {
    need = 2;
    value = (uint32_t)(b0 & 0x1Fu);
  } else if (b0 == 0xE0u) {
    need = 3;
    lo = 0xA0u;
    value = (uint32_t)(b0 & 0x0Fu);
  } else if ((b0 >= 0xE1u && b0 <= 0xECu) ||
             (b0 >= 0xEEu && b0 <= 0xEFu)) {
    need = 3;
    value = (uint32_t)(b0 & 0x0Fu);
  } else if (b0 == 0xEDu) {
    need = 3;
    hi = 0x9Fu;
    value = (uint32_t)(b0 & 0x0Fu);
  } else if (b0 == 0xF0u) {
    need = 4;
    lo = 0x90u;
    value = (uint32_t)(b0 & 0x07u);
  } else if (b0 >= 0xF1u && b0 <= 0xF3u) {
    need = 4;
    value = (uint32_t)(b0 & 0x07u);
  } else if (b0 == 0xF4u) {
    need = 4;
    hi = 0x8Fu;
    value = (uint32_t)(b0 & 0x07u);
  } else {
    *cp = 0xFFFDu;
    return 1;
  }
  if (pos + need > len) {
    *cp = 0xFFFDu;
    return 1;
  }
  unsigned char b1 = s[pos + 1u];
  if (b1 < lo || b1 > hi) {
    *cp = 0xFFFDu;
    return 1;
  }
  value = (value << 6) | (uint32_t)(b1 & 0x3Fu);
  for (size_t k = 2; k < need; k++) {
    unsigned char bk = s[pos + k];
    if (bk < 0x80u || bk > 0xBFu) {
      *cp = 0xFFFDu;
      return 1;
    }
    value = (value << 6) | (uint32_t)(bk & 0x3Fu);
  }
  *cp = value;
  return need;
}

uint32_t lang_lsp_utf16_col(const char *line, size_t line_len,
                            uint32_t scalar_col) {
  if (line == NULL) {
    return 0;
  }
  const unsigned char *s = (const unsigned char *)line;
  size_t pos = 0;
  uint32_t scalars = 0;
  uint64_t units = 0;
  while (pos < line_len && scalars < scalar_col) {
    uint32_t cp = 0;
    size_t width = utf8_next(s, line_len, pos, &cp);
    units += (cp > 0xFFFFu) ? 2u : 1u;
    pos += width;
    scalars++;
  }
  if (units > (uint64_t)UINT32_MAX) {
    return UINT32_MAX;
  }
  return (uint32_t)units;
}

/* ---- document storage ------------------------------------------------ */

typedef struct LspDoc {
  char *uri;
  char *text;
  size_t len;
  long long version;
  int has_version;
} LspDoc;

typedef struct LspSession {
  LspDoc *docs;
  size_t n_docs;
  size_t cap_docs;
  char *workspace_root;
  int shutdown_seen;
  int exit_requested;
  int exit_code;
} LspSession;

typedef struct MsgList {
  char **items;
  size_t count;
  size_t cap;
} MsgList;

static void session_init(LspSession *s) {
  memset(s, 0, sizeof(*s));
}

static void session_free(LspSession *s) {
  for (size_t i = 0; i < s->n_docs; i++) {
    free(s->docs[i].uri);
    free(s->docs[i].text);
  }
  free(s->docs);
  free(s->workspace_root);
  memset(s, 0, sizeof(*s));
}

static LspDoc *session_find_doc(LspSession *s, const char *uri) {
  for (size_t i = 0; i < s->n_docs; i++) {
    if (strcmp(s->docs[i].uri, uri) == 0) {
      return &s->docs[i];
    }
  }
  return NULL;
}

static char *dup_bytes(const char *src, size_t len) {
  char *p = (char *)malloc(len + 1u);
  if (p == NULL) {
    return NULL;
  }
  if (len > 0) {
    memcpy(p, src, len);
  }
  p[len] = '\0';
  return p;
}

static int session_set_doc(LspSession *s, const char *uri,
                           const char *text, size_t len, int has_version,
                           long long version) {
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    if (s->n_docs == s->cap_docs) {
      size_t ncap = s->cap_docs == 0 ? 8u : s->cap_docs * 2u;
      if (ncap > SIZE_MAX / sizeof(LspDoc)) {
        return -1;
      }
      LspDoc *docs =
          (LspDoc *)realloc(s->docs, ncap * sizeof(LspDoc));
      if (docs == NULL) {
        return -1;
      }
      s->docs = docs;
      s->cap_docs = ncap;
    }
    doc = &s->docs[s->n_docs];
    memset(doc, 0, sizeof(*doc));
    doc->uri = dup_bytes(uri, strlen(uri));
    doc->text = dup_bytes(text, len);
    if (doc->uri == NULL || doc->text == NULL) {
      free(doc->uri);
      free(doc->text);
      memset(doc, 0, sizeof(*doc));
      return -1;
    }
    doc->len = len;
    doc->has_version = has_version;
    doc->version = version;
    s->n_docs++;
    return 0;
  }
  char *ntext = dup_bytes(text, len);
  if (ntext == NULL) {
    return -1;
  }
  free(doc->text);
  doc->text = ntext;
  doc->len = len;
  if (has_version) {
    doc->has_version = 1;
    doc->version = version;
  }
  return 0;
}

static void session_remove_doc(LspSession *s, const char *uri) {
  for (size_t i = 0; i < s->n_docs; i++) {
    if (strcmp(s->docs[i].uri, uri) == 0) {
      free(s->docs[i].uri);
      free(s->docs[i].text);
      if (i + 1u < s->n_docs) {
        memmove(&s->docs[i], &s->docs[i + 1u],
                (s->n_docs - i - 1u) * sizeof(LspDoc));
      }
      s->n_docs--;
      return;
    }
  }
}

static void msglist_init(MsgList *l) {
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static void msglist_free(MsgList *l) {
  for (size_t i = 0; i < l->count; i++) {
    free(l->items[i]);
  }
  free(l->items);
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static int msglist_push(MsgList *l, char *msg) {
  if (msg == NULL) {
    return -1;
  }
  if (l->count == l->cap) {
    size_t ncap = l->cap == 0 ? 4u : l->cap * 2u;
    if (ncap > SIZE_MAX / sizeof(char *)) {
      free(msg);
      return -1;
    }
    char **items = (char **)realloc(l->items, ncap * sizeof(char *));
    if (items == NULL) {
      free(msg);
      return -1;
    }
    l->items = items;
    l->cap = ncap;
  }
  l->items[l->count++] = msg;
  return 0;
}

/* ---- response helpers ------------------------------------------------ */

static int push_error(MsgList *out, const JsonValue *id, int code,
                      const char *message) {
  StrBuf sb;
  sb_init(&sb);
  if (sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"id\":") != 0) {
    sb_free(&sb);
    return -1;
  }
  if (json_write_value(&sb, id) != 0 || sb_puts(&sb, ",\"error\":{\"code\":") != 0 ||
      sb_printf(&sb, "%d", code) != 0 || sb_puts(&sb, ",\"message\":") != 0 ||
      json_append_cstr(&sb, message) != 0 || sb_puts(&sb, "}}") != 0) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int response_head(StrBuf *sb, const JsonValue *id) {
  if (sb_puts(sb, "{\"jsonrpc\":\"2.0\",\"id\":") != 0 ||
      json_write_value(sb, id) != 0 || sb_puts(sb, ",\"result\":") != 0) {
    return -1;
  }
  return 0;
}

static int push_result_null(MsgList *out, const JsonValue *id) {
  StrBuf sb;
  sb_init(&sb);
  if (response_head(&sb, id) != 0 || sb_puts(&sb, "null}") != 0) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int push_result_raw(MsgList *out, const JsonValue *id,
                           const char *raw_json, size_t raw_len) {
  StrBuf sb;
  sb_init(&sb);
  if (response_head(&sb, id) != 0 ||
      sb_append(&sb, raw_json, raw_len) != 0 || sb_putc(&sb, '}') != 0) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- line / position helpers ----------------------------------------- */

/* Mirror of the frontend line splitter: 1-based line, honoring \n, \r\n, \r.
 * start/end delimit the line content without the newline bytes. */
static int find_line1_bounds(const char *src, size_t len, uint32_t line1,
                             size_t *out_start, size_t *out_end) {
  size_t start = 0;
  size_t pos = 0;
  uint32_t cur = 1;
  while (cur < line1 && pos < len) {
    unsigned char c = (unsigned char)src[pos];
    pos++;
    if (c == '\r') {
      if (pos < len && src[pos] == '\n') {
        pos++;
      }
      cur++;
      start = pos;
    } else if (c == '\n') {
      cur++;
      start = pos;
    }
  }
  if (cur < line1) {
    *out_start = len;
    *out_end = len;
    return 0;
  }
  size_t end = start;
  while (end < len) {
    unsigned char c = (unsigned char)src[end];
    if (c == '\r' || c == '\n') {
      break;
    }
    end++;
  }
  *out_start = start;
  *out_end = end;
  return 1;
}

/* 0-based line bounds. Returns 0 when the line does not exist. */
static int find_line0_bounds(const char *src, size_t len, long long line0,
                             size_t *out_start, size_t *out_end) {
  if (line0 < 0) {
    return 0;
  }
  if (line0 > (long long)UINT32_MAX - 1) {
    return 0;
  }
  return find_line1_bounds(src, len, (uint32_t)line0 + 1u, out_start,
                           out_end);
}

static void lsp_pos_from_span(const char *src, size_t len, uint32_t line,
                              uint32_t col, long long *out_line,
                              long long *out_char) {
  uint32_t line1 = line > 0 ? line : 1u;
  size_t start = 0;
  size_t end = 0;
  (void)find_line1_bounds(src, len, line1, &start, &end);
  uint32_t col0 = col > 0 ? col - 1u : 0u;
  *out_line = (long long)(line1 - 1u);
  *out_char =
      (long long)lang_lsp_utf16_col(src + start, end - start, col0);
}

static void lsp_pos_from_offset(const char *src, size_t len, size_t offset,
                                long long *out_line, long long *out_char) {
  if (offset > len) {
    offset = len;
  }
  size_t i = 0;
  long long line = 0;
  size_t line_start = 0;
  while (i < offset) {
    unsigned char c = (unsigned char)src[i];
    if (c == '\r') {
      i++;
      if (i < len && i < offset && src[i] == '\n') {
        i++;
      } else if (i == offset && i < len && src[i] == '\n') {
        /* Cursor between \r and \n stays on the previous line. */
        break;
      }
      line++;
      line_start = i;
    } else if (c == '\n') {
      i++;
      line++;
      line_start = i;
    } else {
      i++;
    }
  }
  if (line_start > offset) {
    line_start = offset;
  }
  uint32_t chars = lang_lsp_utf16_col(
      src + line_start, offset - line_start, UINT32_MAX);
  *out_line = line;
  *out_char = (long long)chars;
}

/* Convert an LSP 0-based line / UTF-16 character position into a byte
 * offset. Out-of-range lines/characters clamp to the document end or line
 * end. A character inside a surrogate pair snaps to the scalar start. */
static size_t lsp_offset_from_pos(const char *src, size_t len, long long line,
                                  long long character) {
  size_t line_start = 0;
  size_t line_end = 0;
  if (line < 0 || !find_line0_bounds(src, len, line, &line_start,
                                     &line_end)) {
    return len;
  }
  if (character <= 0) {
    return line_start;
  }
  const unsigned char *s = (const unsigned char *)src;
  size_t p = line_start;
  uint64_t units = 0;
  uint64_t target = (uint64_t)character;
  while (p < line_end && units < target) {
    uint32_t cp = 0;
    size_t width = utf8_next(s, len, p, &cp);
    uint64_t w = (cp > 0xFFFFu) ? 2u : 1u;
    if (units + w > target) {
      break; /* cursor inside surrogate pair: snap to scalar start */
    }
    units += w;
    p += width;
  }
  return p;
}

/* Apply one LSP contentChanges entry to the text/len buffer. A missing or
 * range falls back to replacing the whole buffer with the change text.
 * Ranged edits use UTF-16 positions converted to byte offsets. Returns 0 on
 * success, 1 on invalid params, -1 on allocation failure. */
static int apply_text_change(char **text, size_t *len, const JsonValue *ch) {
  size_t tlen = 0;
  const char *t = json_as_string(json_get(ch, "text"), &tlen);
  if (t == NULL) {
    return 1;
  }
  JsonValue *range = json_get(ch, "range");
  int full = (range == NULL || range->type != JSON_OBJECT);
  size_t start_off = 0;
  size_t end_off = *len;
  if (!full) {
    JsonValue *start = json_get(range, "start");
    JsonValue *end = json_get(range, "end");
    long long sl = 0, sc = 0, el = 0, ec = 0;
    if (!json_as_int(json_get(start, "line"), &sl) ||
        !json_as_int(json_get(start, "character"), &sc) ||
        !json_as_int(json_get(end, "line"), &el) ||
        !json_as_int(json_get(end, "character"), &ec) || sl < 0 || sc < 0 ||
        el < 0 || ec < 0) {
      full = 1;
    } else {
      start_off = lsp_offset_from_pos(*text, *len, sl, sc);
      end_off = lsp_offset_from_pos(*text, *len, el, ec);
      if (start_off > end_off) {
        /* Reversed positions are malformed; fall back to a full replace. */
        full = 1;
      }
    }
  }
  if (full) {
    char *nt = dup_bytes(t, tlen);
    if (nt == NULL) {
      return -1;
    }
    free(*text);
    *text = nt;
    *len = tlen;
    return 0;
  }
  if (start_off > *len) {
    start_off = *len;
  }
  if (end_off > *len) {
    end_off = *len;
  }
  if (end_off < start_off) {
    end_off = start_off;
  }
  size_t tail = *len - end_off;
  if (tlen > SIZE_MAX - start_off - tail - 1u) {
    return -1;
  }
  size_t nlen = start_off + tlen + tail;
  char *nt = (char *)malloc(nlen + 1u);
  if (nt == NULL) {
    return -1;
  }
  if (start_off > 0) {
    memcpy(nt, *text, start_off);
  }
  if (tlen > 0) {
    memcpy(nt + start_off, t, tlen);
  }
  if (tail > 0) {
    memcpy(nt + start_off + tlen, *text + end_off, tail);
  }
  nt[nlen] = '\0';
  free(*text);
  *text = nt;
  *len = nlen;
  return 0;
}

static int append_range_from_pos(StrBuf *sb, long long sl, long long sc,
                                 long long el, long long ec) {
  if (el < sl || (el == sl && ec < sc)) {
    el = sl;
    ec = sc;
  }
  return sb_printf(sb,
                   "{\"start\":{\"line\":%lld,\"character\":%lld},"
                   "\"end\":{\"line\":%lld,\"character\":%lld}}",
                   sl, sc, el, ec);
}

static int append_span_range(StrBuf *sb, const LangSpan *sp, const char *src,
                             size_t len) {
  long long sl = 0;
  long long sc = 0;
  long long el = 0;
  long long ec = 0;
  lsp_pos_from_span(src, len, sp->line, sp->column, &sl, &sc);
  uint32_t eline = sp->end_line != 0 ? sp->end_line : sp->line;
  uint32_t ecol = sp->end_column != 0 ? sp->end_column : sp->column;
  lsp_pos_from_span(src, len, eline, ecol, &el, &ec);
  return append_range_from_pos(sb, sl, sc, el, ec);
}

static int append_offset_range(StrBuf *sb, const char *src, size_t len,
                               size_t start, size_t end) {
  long long sl = 0;
  long long sc = 0;
  long long el = 0;
  long long ec = 0;
  lsp_pos_from_offset(src, len, start, &sl, &sc);
  lsp_pos_from_offset(src, len, end, &el, &ec);
  return append_range_from_pos(sb, sl, sc, el, ec);
}

/* ---- diagnostics ----------------------------------------------------- */

static int append_diag_item(StrBuf *sb, const char *src, size_t len,
                            const LangSpan *span, int severity,
                            const char *code, const char *message) {
  long long sl = 0;
  long long sc = 0;
  long long el = 0;
  long long ec = 0;
  lsp_pos_from_span(src, len, span->line, span->column, &sl, &sc);
  uint32_t eline = span->end_line != 0 ? span->end_line : span->line;
  uint32_t ecol = span->end_column != 0 ? span->end_column : span->column;
  lsp_pos_from_span(src, len, eline, ecol, &el, &ec);
  if (sb_puts(sb, "{\"range\":") != 0 ||
      append_range_from_pos(sb, sl, sc, el, ec) != 0 ||
      sb_printf(sb, ",\"severity\":%d,\"code\":", severity) != 0 ||
      json_append_cstr(sb, code != NULL ? code : "") != 0 ||
      sb_puts(sb, ",\"source\":\"lang\",\"message\":") != 0 ||
      json_append_cstr(sb, message != NULL ? message : "") != 0 ||
      sb_putc(sb, '}') != 0) {
    return -1;
  }
  return 0;
}

static int publish_diagnostics(LspSession *s, LspDoc *doc, MsgList *out) {
  (void)s;
  LangDiag diag;
  lang_diag_init(&diag);
  (void)lang_check_source(doc->uri, doc->text, doc->len, &diag);

  LangLintFinding *findings = NULL;
  size_t n_findings = 0;
  LangDiag lint_diag;
  lang_diag_init(&lint_diag);
  if (lang_lint_findings(doc->text, doc->len, doc->uri, &findings,
                         &n_findings, &lint_diag) != 0) {
    n_findings = 0;
  }

  StrBuf sb;
  sb_init(&sb);
  if (sb_puts(&sb,
              "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/publishDiagnostics\",\"params\":{\"uri\":") != 0 ||
      json_append_cstr(&sb, doc->uri) != 0) {
    lang_lint_findings_free(findings);
    sb_free(&sb);
    return -1;
  }
  if (doc->has_version) {
    if (sb_printf(&sb, ",\"version\":%lld", doc->version) != 0) {
      lang_lint_findings_free(findings);
      sb_free(&sb);
      return -1;
    }
  }
  if (sb_puts(&sb, ",\"diagnostics\":[") != 0) {
    lang_lint_findings_free(findings);
    sb_free(&sb);
    return -1;
  }
  size_t emitted = 0;
  if (diag.has_error) {
    if (append_diag_item(&sb, doc->text, doc->len, &diag.span, 1, diag.code,
                         diag.message) != 0) {
      lang_lint_findings_free(findings);
      sb_free(&sb);
      return -1;
    }
    emitted++;
  }
  for (size_t i = 0; i < n_findings; i++) {
    if (emitted > 0 && sb_putc(&sb, ',') != 0) {
      lang_lint_findings_free(findings);
      sb_free(&sb);
      return -1;
    }
    if (append_diag_item(&sb, doc->text, doc->len, &findings[i].span, 2,
                         findings[i].code, findings[i].message) != 0) {
      lang_lint_findings_free(findings);
      sb_free(&sb);
      return -1;
    }
    emitted++;
  }
  lang_lint_findings_free(findings);
  if (sb_puts(&sb, "]}}") != 0) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int publish_cleared(const char *uri, MsgList *out) {
  StrBuf sb;
  sb_init(&sb);
  if (sb_puts(&sb,
              "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/publishDiagnostics\",\"params\":{\"uri\":") != 0 ||
      json_append_cstr(&sb, uri) != 0 ||
      sb_puts(&sb, ",\"diagnostics\":[]}}") != 0) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- signature / hover helpers --------------------------------------- */

static void append_type_text(StrBuf *sb, const LangType *type) {
  char buf[256];
  lang_type_format(type, buf, sizeof(buf));
  (void)sb_puts(sb, buf);
}

static int append_params_text(StrBuf *sb, const LangParam *params,
                              size_t n_params) {
  if (sb_putc(sb, '(') != 0) {
    return -1;
  }
  for (size_t i = 0; i < n_params; i++) {
    if (i > 0 && sb_puts(sb, ", ") != 0) {
      return -1;
    }
    if (params[i].is_mut && sb_puts(sb, "mut ") != 0) {
      return -1;
    }
    if (params[i].is_move && sb_puts(sb, "move ") != 0) {
      return -1;
    }
    if (sb_puts(sb, params[i].name != NULL ? params[i].name : "_") != 0 ||
        sb_puts(sb, ": ") != 0) {
      return -1;
    }
    append_type_text(sb, params[i].type);
  }
  return sb_putc(sb, ')');
}

static int append_generics_text(StrBuf *sb, const LangGenericParam *generics,
                                size_t n_generics) {
  if (n_generics == 0) {
    return 0;
  }
  if (sb_putc(sb, '[') != 0) {
    return -1;
  }
  for (size_t i = 0; i < n_generics; i++) {
    if (i > 0 && sb_puts(sb, ", ") != 0) {
      return -1;
    }
    if (sb_puts(sb, generics[i].name != NULL ? generics[i].name : "?") != 0) {
      return -1;
    }
  }
  return sb_putc(sb, ']');
}

static int format_item_signature(StrBuf *sb, const LangItem *it) {
  switch (it->kind) {
    case LANG_ITEM_FN: {
      if (it->is_pub && sb_puts(sb, "pub ") != 0) {
        return -1;
      }
      if (sb_puts(sb, "fn ") != 0 ||
          sb_puts(sb, it->name != NULL ? it->name : "?") != 0 ||
          append_generics_text(sb, it->generics, it->n_generics) != 0 ||
          append_params_text(sb, it->as.fn.params, it->as.fn.n_params) != 0) {
        return -1;
      }
      if (it->as.fn.return_type != NULL) {
        if (sb_puts(sb, " -> ") != 0) {
          return -1;
        }
        append_type_text(sb, it->as.fn.return_type);
      }
      return 0;
    }
    case LANG_ITEM_STRUCT: {
      if (it->is_pub && sb_puts(sb, "pub ") != 0) {
        return -1;
      }
      if (sb_puts(sb, "struct ") != 0 ||
          sb_puts(sb, it->name != NULL ? it->name : "?") != 0) {
        return -1;
      }
      if (it->as.struct_decl.n_fields == 0) {
        return sb_puts(sb, " {}");
      }
      if (sb_puts(sb, " { ") != 0) {
        return -1;
      }
      for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
        const LangField *f = &it->as.struct_decl.fields[i];
        if (i > 0 && sb_puts(sb, ", ") != 0) {
          return -1;
        }
        if (sb_puts(sb, f->name != NULL ? f->name : "_") != 0 ||
            sb_puts(sb, ": ") != 0) {
          return -1;
        }
        append_type_text(sb, f->type);
      }
      return sb_puts(sb, " }");
    }
    case LANG_ITEM_ENUM: {
      if (it->is_pub && sb_puts(sb, "pub ") != 0) {
        return -1;
      }
      if (sb_puts(sb, "enum ") != 0 ||
          sb_puts(sb, it->name != NULL ? it->name : "?") != 0) {
        return -1;
      }
      if (it->as.enum_decl.n_variants == 0) {
        return sb_puts(sb, " {}");
      }
      if (sb_puts(sb, " { ") != 0) {
        return -1;
      }
      for (size_t i = 0; i < it->as.enum_decl.n_variants; i++) {
        const LangVariant *v = &it->as.enum_decl.variants[i];
        if (i > 0 && sb_puts(sb, ", ") != 0) {
          return -1;
        }
        if (sb_puts(sb, v->name != NULL ? v->name : "_") != 0) {
          return -1;
        }
        if (v->n_payload > 0) {
          if (sb_putc(sb, '(') != 0) {
            return -1;
          }
          for (size_t j = 0; j < v->n_payload; j++) {
            if (j > 0 && sb_puts(sb, ", ") != 0) {
              return -1;
            }
            append_type_text(sb, v->payload[j]);
          }
          if (sb_putc(sb, ')') != 0) {
            return -1;
          }
        }
      }
      return sb_puts(sb, " }");
    }
    case LANG_ITEM_TRAIT:
      if (sb_puts(sb, "trait ") != 0) {
        return -1;
      }
      return sb_puts(sb, it->name != NULL ? it->name : "?");
    case LANG_ITEM_TYPE:
      if (sb_puts(sb, "type ") != 0 ||
          sb_puts(sb, it->name != NULL ? it->name : "?") != 0 ||
          sb_puts(sb, " = ") != 0) {
        return -1;
      }
      append_type_text(sb, it->as.type_decl.type);
      return 0;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      if (sb_puts(sb, it->kind == LANG_ITEM_CONST ? "const " : "global ") != 0 ||
          sb_puts(sb, it->name != NULL ? it->name : "?") != 0 ||
          sb_puts(sb, ": ") != 0) {
        return -1;
      }
      append_type_text(sb, it->as.const_decl.type);
      return 0;
    case LANG_ITEM_EXTERN:
      if (sb_puts(sb, "extern \"") != 0 ||
          sb_puts(sb, it->as.extern_decl.extern_name != NULL
                         ? it->as.extern_decl.extern_name
                         : "C") != 0 ||
          sb_puts(sb, "\" fn ") != 0 ||
          sb_puts(sb, it->name != NULL ? it->name : "?") != 0 ||
          append_params_text(sb, it->as.extern_decl.params,
                             it->as.extern_decl.n_params) != 0) {
        return -1;
      }
      if (it->as.extern_decl.return_type != NULL) {
        if (sb_puts(sb, " -> ") != 0) {
          return -1;
        }
        append_type_text(sb, it->as.extern_decl.return_type);
      }
      return 0;
    case LANG_ITEM_TEST:
      if (sb_puts(sb, "test ") != 0) {
        return -1;
      }
      return sb_puts(sb, it->name != NULL ? it->name : "\"\"");
    default:
      return sb_puts(sb, "item");
  }
}

static LangItem *find_item_named(const LangModule *mod, const char *name,
                                 size_t name_len) {
  if (mod == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it == NULL || it->name == NULL) {
      continue;
    }
    if (strlen(it->name) == name_len &&
        memcmp(it->name, name, name_len) == 0) {
      return it;
    }
  }
  return NULL;
}

static int is_ident_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

static int is_ident_start(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

/* Locate the ASCII identifier covering an LSP position. Returns 1 and
 * byte offsets [start,end) when found. */
static int find_ident_at(const char *src, size_t len, long long line0,
                         long long character, size_t *out_start,
                         size_t *out_end) {
  size_t line_start = 0;
  size_t line_end = 0;
  if (!find_line0_bounds(src, len, line0, &line_start, &line_end)) {
    return 0;
  }
  if (character < 0) {
    return 0;
  }
  const unsigned char *s = (const unsigned char *)src;
  size_t p = line_start;
  uint64_t units = 0;
  uint64_t target = (uint64_t)character;
  while (p < line_end && units < target) {
    uint32_t cp = 0;
    size_t width = utf8_next(s, len, p, &cp);
    uint64_t w = (cp > 0xFFFFu) ? 2u : 1u;
    if (units + w > target) {
      break; /* cursor inside a scalar: snap to its start */
    }
    units += w;
    p += width;
  }
  if (p > line_end) {
    p = line_end;
  }
  size_t start = p;
  size_t end = p;
  if (p < line_end && is_ident_char(s[p])) {
    /* p is at or inside an identifier character. */
    while (start > line_start && is_ident_char(s[start - 1u])) {
      start--;
    }
    while (end < line_end && is_ident_char(s[end])) {
      end++;
    }
  } else if (p > line_start && is_ident_char(s[p - 1u])) {
    start = p - 1u;
    end = p;
    while (start > line_start && is_ident_char(s[start - 1u])) {
      start--;
    }
    while (end < line_end && is_ident_char(s[end])) {
      end++;
    }
  } else {
    return 0;
  }
  if (start >= end || !is_ident_start(s[start])) {
    return 0;
  }
  *out_start = start;
  *out_end = end;
  return 1;
}

/* Parse the stored document. Returns module or NULL; *out_ok is set to 1
 * only when parsing succeeded. */
static LangModule *parse_doc(LspDoc *doc, int *out_ok) {
  LangModule *mod = NULL;
  LangDiag diag;
  lang_diag_init(&diag);
  int rc = lang_parse_source(doc->uri, doc->text, doc->len, &mod, &diag);
  if (out_ok != NULL) {
    *out_ok = (rc == 0 && mod != NULL);
  }
  return mod;
}

/* ---- request handlers ------------------------------------------------ */

static int get_td_uri(const JsonValue *params, const char **out_uri) {
  JsonValue *td = json_get(params, "textDocument");
  JsonValue *uri = json_get(td, "uri");
  const char *s = json_as_cstr(uri, NULL);
  if (s == NULL) {
    return -1;
  }
  *out_uri = s;
  return 0;
}

static int get_td_version(const JsonValue *params, int *has_out,
                          long long *ver_out) {
  JsonValue *td = json_get(params, "textDocument");
  JsonValue *v = json_get(td, "version");
  long long n = 0;
  if (v != NULL && json_as_int(v, &n)) {
    *has_out = 1;
    *ver_out = n;
  } else {
    *has_out = 0;
    *ver_out = 0;
  }
  return 0;
}

/* ---- workspace / cross-file index ------------------------------------ */

typedef struct IndexSymbol {
  char *name;
  char *sig;
  char *uri;
  const char *text;
  size_t text_len;
  LangSpan name_span;
  LangSpan item_span;
  LangItemKind kind;
} IndexSymbol;

typedef struct IndexFile {
  char *uri;
  char *text;
  size_t len;
} IndexFile;

typedef struct WorkspaceIndex {
  IndexFile *files;
  size_t n_files;
  size_t cap_files;
  IndexSymbol *syms;
  size_t n_syms;
  size_t cap_syms;
  char **seen;
  size_t n_seen;
  size_t cap_seen;
} WorkspaceIndex;

static void workspace_index_init(WorkspaceIndex *idx) {
  memset(idx, 0, sizeof(*idx));
}

static void workspace_index_free(WorkspaceIndex *idx) {
  for (size_t i = 0; i < idx->n_syms; i++) {
    free(idx->syms[i].name);
    free(idx->syms[i].sig);
    free(idx->syms[i].uri);
  }
  free(idx->syms);
  for (size_t i = 0; i < idx->n_files; i++) {
    free(idx->files[i].uri);
    free(idx->files[i].text);
  }
  free(idx->files);
  for (size_t i = 0; i < idx->n_seen; i++) {
    free(idx->seen[i]);
  }
  free(idx->seen);
  workspace_index_init(idx);
}

static int hex_val(int c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

static char *uri_to_path(const char *uri) {
  if (uri == NULL || strncmp(uri, "file://", 7u) != 0) {
    return NULL;
  }
  const char *p = uri + 7;
  if (*p == '\0') {
    return NULL;
  }
  /* Accept file:///path and file://localhost/path; percent-decode bytes. */
  if (*p != '/') {
    const char *slash = strchr(p, '/');
    if (slash == NULL) {
      return NULL;
    }
    p = slash;
  }
  size_t n = strlen(p);
  char *out = (char *)malloc(n + 1u);
  if (out == NULL) {
    return NULL;
  }
  size_t w = 0;
  for (size_t i = 0; i < n; i++) {
    if (p[i] == '%' && i + 2u < n) {
      int hi = hex_val((unsigned char)p[i + 1u]);
      int lo = hex_val((unsigned char)p[i + 2u]);
      if (hi >= 0 && lo >= 0) {
        out[w++] = (char)((hi << 4) | lo);
        i += 2u;
        continue;
      }
    }
    out[w++] = p[i];
  }
  out[w] = '\0';
  return out;
}

static char *path_to_uri(const char *path) {
  if (path == NULL) {
    return NULL;
  }
  size_t n = strlen(path);
  if (n > SIZE_MAX - 8u) {
    return NULL;
  }
  char *out = (char *)malloc(7u + n + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, "file://", 7u);
  memcpy(out + 7u, path, n + 1u);
  return out;
}

static char *canonical_path_dup(const char *path) {
  if (path == NULL) {
    return NULL;
  }
  char *rp = realpath(path, NULL);
  if (rp != NULL) {
    return rp;
  }
  return dup_bytes(path, strlen(path));
}

static int path_is_regular_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return 0;
  }
  fclose(f);
  return 1;
}

#define LSP_INDEX_MAX_FILE (4u * 1024u * 1024u)

static int read_index_file(const char *path, char **out, size_t *out_len) {
  *out = NULL;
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
  if (sz < 0 || (unsigned long long)sz > (unsigned long long)LSP_INDEX_MAX_FILE) {
    fclose(f);
    return -1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = len > 0 ? fread(buf, 1u, len, f) : 0;
  if (got != len || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[len] = '\0';
  *out = buf;
  *out_len = len;
  return 0;
}

static char *join_import_candidate(const char *dir,
                                   const char *const *parts, size_t start,
                                   size_t n) {
  StrBuf sb;
  sb_init(&sb);
  if (dir != NULL && dir[0] != '\0') {
    if (sb_puts(&sb, dir) != 0) {
      sb_free(&sb);
      return NULL;
    }
    if (dir[strlen(dir) - 1u] != '/') {
      if (sb_putc(&sb, '/') != 0) {
        sb_free(&sb);
        return NULL;
      }
    }
  }
  for (size_t i = start; i < n; i++) {
    if (i > start && sb_putc(&sb, '/') != 0) {
      sb_free(&sb);
      return NULL;
    }
    if (sb_puts(&sb, parts[i]) != 0) {
      sb_free(&sb);
      return NULL;
    }
  }
  if (sb_puts(&sb, ".lore") != 0) {
    sb_free(&sb);
    return NULL;
  }
  return sb_take(&sb);
}

static char *try_import_candidate(const char *dir,
                                  const char *const *parts, size_t start,
                                  size_t n) {
  char *cand = join_import_candidate(dir, parts, start, n);
  if (cand == NULL) {
    return NULL;
  }
  char *found = NULL;
  if (path_is_regular_file(cand)) {
    found = canonical_path_dup(cand);
  }
  free(cand);
  return found;
}

static char *dirname_dup_simple(const char *path) {
  const char *slash = strrchr(path, '/');
  if (slash == NULL) {
    return dup_bytes(".", 1u);
  }
  if (slash == path) {
    return dup_bytes("/", 1u);
  }
  return dup_bytes(path, (size_t)(slash - path));
}

/* Resolve an import path from `from_path`, matching the loader's relative
 * and stdlib search order closely enough for indexing. */
static char *resolve_import_for_index(const char *from_path,
                                      const char *workspace_root,
                                      const LangImport *imp) {
  if (imp == NULL || imp->path.parts == NULL || imp->path.count == 0) {
    return NULL;
  }
  const char *const *all_parts = imp->path.parts;
  size_t all_n = imp->path.count;
  char *from_dir = from_path != NULL ? dirname_dup_simple(from_path) : NULL;
  size_t start = 0;
  int relative = 0;
  while (start < all_n) {
    if (strcmp(all_parts[start], "self") == 0) {
      relative = 1;
      start++;
      continue;
    }
    if (strcmp(all_parts[start], "super") == 0) {
      relative = 1;
      start++;
      if (from_dir != NULL) {
        char *parent = dirname_dup_simple(from_dir);
        free(from_dir);
        from_dir = parent;
      }
      continue;
    }
    break;
  }
  if (start >= all_n) {
    free(from_dir);
    return NULL;
  }
  const char *const *parts = all_parts + start;
  size_t n = all_n - start;
  char *found = NULL;
  if (from_dir != NULL) {
    found = try_import_candidate(from_dir, parts, 0, n);
    if (!relative && found == NULL && n > 1) {
      found = try_import_candidate(from_dir, parts, 0, 1);
    }
    if (!relative && found == NULL) {
      size_t dn = strlen(from_dir);
      char *srcdir = (char *)malloc(dn + 6u);
      if (srcdir != NULL) {
        memcpy(srcdir, from_dir, dn);
        memcpy(srcdir + dn, "/src", 5u);
        found = try_import_candidate(srcdir, parts, 0, n);
        if (found == NULL && n > 1) {
          found = try_import_candidate(srcdir, parts, 0, 1);
        }
        free(srcdir);
      }
    }
  }
  if (found == NULL && !relative && strcmp(parts[0], "std") == 0 && n >= 2) {
    const char *env = getenv("LANG_STDLIB");
    if (env != NULL && env[0] != '\0') {
      found = try_import_candidate(env, parts, 1, n);
    }
    if (found == NULL) {
      found = try_import_candidate("stdlib", parts, 1, n);
    }
  }
  if (found == NULL && !relative && workspace_root != NULL &&
      workspace_root[0] != '\0') {
    found = try_import_candidate(workspace_root, parts, 0, n);
  }
  if (found == NULL && !relative && from_dir == NULL) {
    found = try_import_candidate(".", parts, 0, n);
  }
  free(from_dir);
  return found;
}

static int index_mark_seen(WorkspaceIndex *idx, const char *key,
                           int *already_seen) {
  *already_seen = 0;
  for (size_t i = 0; i < idx->n_seen; i++) {
    if (strcmp(idx->seen[i], key) == 0) {
      *already_seen = 1;
      return 0;
    }
  }
  if (idx->n_seen == idx->cap_seen) {
    size_t ncap = idx->cap_seen == 0 ? 8u : idx->cap_seen * 2u;
    if (ncap > SIZE_MAX / sizeof(char *)) {
      return -1;
    }
    char **grown = (char **)realloc(idx->seen, ncap * sizeof(char *));
    if (grown == NULL) {
      return -1;
    }
    idx->seen = grown;
    idx->cap_seen = ncap;
  }
  char *copy = dup_bytes(key, strlen(key));
  if (copy == NULL) {
    return -1;
  }
  idx->seen[idx->n_seen++] = copy;
  return 0;
}

static int index_add_file(WorkspaceIndex *idx, const char *uri,
                          const char *text, size_t len,
                          const char **out_text) {
  if (idx->n_files == idx->cap_files) {
    size_t ncap = idx->cap_files == 0 ? 8u : idx->cap_files * 2u;
    if (ncap > SIZE_MAX / sizeof(IndexFile)) {
      return -1;
    }
    IndexFile *grown = (IndexFile *)realloc(idx->files, ncap * sizeof(IndexFile));
    if (grown == NULL) {
      return -1;
    }
    idx->files = grown;
    idx->cap_files = ncap;
  }
  char *u = dup_bytes(uri, strlen(uri));
  char *t = dup_bytes(text, len);
  if (u == NULL || t == NULL) {
    free(u);
    free(t);
    return -1;
  }
  idx->files[idx->n_files].uri = u;
  idx->files[idx->n_files].text = t;
  idx->files[idx->n_files].len = len;
  if (out_text != NULL) {
    *out_text = t;
  }
  idx->n_files++;
  return 0;
}

static int index_add_symbol(WorkspaceIndex *idx, const LangItem *it,
                            const char *uri, const char *text, size_t len) {
  if (it == NULL || it->name == NULL) {
    return 0;
  }
  if (idx->n_syms == idx->cap_syms) {
    size_t ncap = idx->cap_syms == 0 ? 16u : idx->cap_syms * 2u;
    if (ncap > SIZE_MAX / sizeof(IndexSymbol)) {
      return -1;
    }
    IndexSymbol *grown =
        (IndexSymbol *)realloc(idx->syms, ncap * sizeof(IndexSymbol));
    if (grown == NULL) {
      return -1;
    }
    idx->syms = grown;
    idx->cap_syms = ncap;
  }
  StrBuf sig;
  sb_init(&sig);
  if (format_item_signature(&sig, it) != 0) {
    sb_free(&sig);
    return -1;
  }
  char *name = dup_bytes(it->name, strlen(it->name));
  char *s = sb_take(&sig);
  char *u = dup_bytes(uri, strlen(uri));
  if (name == NULL || s == NULL || u == NULL) {
    free(name);
    free(s);
    free(u);
    return -1;
  }
  IndexSymbol *sym = &idx->syms[idx->n_syms++];
  memset(sym, 0, sizeof(*sym));
  sym->name = name;
  sym->sig = s;
  sym->uri = u;
  sym->text = text;
  sym->text_len = len;
  sym->name_span = it->name_span;
  sym->item_span = it->span;
  sym->kind = it->kind;
  return 0;
}

static LspDoc *session_find_doc_by_path(LspSession *s, const char *path) {
  for (size_t i = 0; i < s->n_docs; i++) {
    char *p = uri_to_path(s->docs[i].uri);
    if (p == NULL) {
      continue;
    }
    int match = (strcmp(p, path) == 0);
    if (!match) {
      char *cp = canonical_path_dup(p);
      if (cp != NULL) {
        match = (strcmp(cp, path) == 0);
        free(cp);
      }
    }
    free(p);
    if (match) {
      return &s->docs[i];
    }
  }
  return NULL;
}

static int index_add_buffer(LspSession *s, WorkspaceIndex *idx,
                            const char *uri, const char *text, size_t len,
                            const char *base_path, unsigned depth) {
  if (depth > 12u || idx->n_files >= 128u) {
    return 0;
  }
  char *path = NULL;
  if (base_path != NULL) {
    path = canonical_path_dup(base_path);
  } else {
    char *up = uri_to_path(uri);
    if (up != NULL) {
      path = canonical_path_dup(up);
      free(up);
    }
  }
  const char *key = path != NULL ? path : uri;
  int already = 0;
  if (index_mark_seen(idx, key, &already) != 0) {
    free(path);
    return -1;
  }
  if (already) {
    free(path);
    return 0;
  }
  LangModule *mod = NULL;
  LangDiag diag;
  lang_diag_init(&diag);
  if (lang_parse_source(uri, text, len, &mod, &diag) != 0 || mod == NULL) {
    free(path);
    lang_module_free(mod);
    return 0;
  }
  const char *stored_text = NULL;
  if (index_add_file(idx, uri, text, len, &stored_text) != 0) {
    free(path);
    lang_module_free(mod);
    return -1;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    if (index_add_symbol(idx, mod->items[i], uri, stored_text, len) != 0) {
      free(path);
      lang_module_free(mod);
      return -1;
    }
  }
  for (size_t i = 0; i < mod->n_imports; i++) {
    char *resolved =
        resolve_import_for_index(path, s->workspace_root, &mod->imports[i]);
    if (resolved == NULL) {
      continue;
    }
    LspDoc *open_doc = session_find_doc_by_path(s, resolved);
    int rc = 0;
    if (open_doc != NULL) {
      rc = index_add_buffer(s, idx, open_doc->uri, open_doc->text,
                            open_doc->len, resolved, depth + 1u);
    } else {
      char *buf = NULL;
      size_t blen = 0;
      if (read_index_file(resolved, &buf, &blen) == 0) {
        char *iuri = path_to_uri(resolved);
        if (iuri != NULL) {
          rc = index_add_buffer(s, idx, iuri, buf, blen, resolved, depth + 1u);
          free(iuri);
        }
        free(buf);
      }
    }
    free(resolved);
    if (rc != 0) {
      free(path);
      lang_module_free(mod);
      return rc;
    }
  }
  free(path);
  lang_module_free(mod);
  return 0;
}

static int workspace_index_build(LspSession *s, WorkspaceIndex *idx) {
  workspace_index_init(idx);
  for (size_t i = 0; i < s->n_docs; i++) {
    LspDoc *doc = &s->docs[i];
    char *path = uri_to_path(doc->uri);
    int rc = index_add_buffer(s, idx, doc->uri, doc->text, doc->len, path, 0u);
    free(path);
    if (rc != 0) {
      workspace_index_free(idx);
      return -1;
    }
  }
  return 0;
}

static const IndexSymbol *workspace_index_find(const WorkspaceIndex *idx,
                                                const char *name,
                                                size_t name_len,
                                                const char *exclude_uri) {
  for (size_t i = 0; i < idx->n_syms; i++) {
    const IndexSymbol *sym = &idx->syms[i];
    if (exclude_uri != NULL && strcmp(sym->uri, exclude_uri) == 0) {
      continue;
    }
    if (strlen(sym->name) == name_len &&
        memcmp(sym->name, name, name_len) == 0) {
      return sym;
    }
  }
  return NULL;
}

static int handle_initialize(LspSession *s, const JsonValue *params,
                             MsgList *out, const JsonValue *id) {
  char *root_path = NULL;
  const char *root_uri = json_as_cstr(json_get(params, "rootUri"), NULL);
  if (root_uri != NULL) {
    root_path = uri_to_path(root_uri);
  }
  if (root_path == NULL) {
    const char *rp = json_as_cstr(json_get(params, "rootPath"), NULL);
    if (rp != NULL) {
      root_path = dup_bytes(rp, strlen(rp));
    }
  }
  if (root_path != NULL) {
    char *canon = canonical_path_dup(root_path);
    free(root_path);
    if (canon != NULL) {
      free(s->workspace_root);
      s->workspace_root = canon;
    }
  }
  static const char kCaps[] =
      "{\"capabilities\":{\"textDocumentSync\":2,"
      "\"hoverProvider\":true,"
      "\"definitionProvider\":true,"
      "\"documentSymbolProvider\":true,"
      "\"workspaceSymbolProvider\":true,"
      "\"documentFormattingProvider\":true,"
      "\"completionProvider\":{\"resolveProvider\":false}},"
      "\"serverInfo\":{\"name\":\"lang-lsp\",\"version\":\"0.1.0\"}}";
  return push_result_raw(out, id, kCaps, sizeof(kCaps) - 1u);
}

static int handle_did_open(LspSession *s, const JsonValue *params,
                           MsgList *out, int has_id, const JsonValue *id) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return has_id ? push_error(out, id, -32602, "Invalid params") : 0;
  }
  JsonValue *td = json_get(params, "textDocument");
  JsonValue *tv = json_get(td, "text");
  size_t text_len = 0;
  const char *text = json_as_string(tv, &text_len);
  if (text == NULL) {
    return has_id ? push_error(out, id, -32602, "Invalid params") : 0;
  }
  int has_version = 0;
  long long version = 0;
  get_td_version(params, &has_version, &version);
  if (session_set_doc(s, uri, text, text_len, has_version, version) != 0) {
    return -1;
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return -1;
  }
  if (publish_diagnostics(s, doc, out) != 0) {
    return -1;
  }
  if (has_id) {
    if (push_result_null(out, id) != 0) {
      return -1;
    }
  }
  return 0;
}

static int handle_did_change(LspSession *s, const JsonValue *params,
                             MsgList *out, int has_id, const JsonValue *id) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return has_id ? push_error(out, id, -32602, "Invalid params") : 0;
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return has_id ? push_error(out, id, -32602, "Unknown document") : 0;
  }
  JsonValue *changes = json_get(params, "contentChanges");
  if (changes == NULL || changes->type != JSON_ARRAY ||
      changes->as.array.count == 0) {
    return has_id ? push_error(out, id, -32602, "Invalid params") : 0;
  }
  char *cur = dup_bytes(doc->text, doc->len);
  if (cur == NULL) {
    return -1;
  }
  size_t cur_len = doc->len;
  for (size_t i = 0; i < changes->as.array.count; i++) {
    int rc = apply_text_change(&cur, &cur_len,
                               changes->as.array.items[i]);
    if (rc != 0) {
      free(cur);
      if (rc < 0) {
        return -1;
      }
      return has_id ? push_error(out, id, -32602, "Invalid params") : 0;
    }
  }
  int has_version = 0;
  long long version = 0;
  get_td_version(params, &has_version, &version);
  int sr = session_set_doc(s, uri, cur, cur_len, has_version, version);
  free(cur);
  if (sr != 0) {
    return -1;
  }
  doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return -1;
  }
  if (publish_diagnostics(s, doc, out) != 0) {
    return -1;
  }
  if (has_id) {
    if (push_result_null(out, id) != 0) {
      return -1;
    }
  }
  return 0;
}

static int handle_did_close(LspSession *s, const JsonValue *params,
                            MsgList *out, int has_id, const JsonValue *id) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return has_id ? push_error(out, id, -32602, "Invalid params") : 0;
  }
  char *uri_copy = dup_bytes(uri, strlen(uri));
  if (uri_copy == NULL) {
    return -1;
  }
  session_remove_doc(s, uri);
  if (publish_cleared(uri_copy, out) != 0) {
    free(uri_copy);
    return -1;
  }
  free(uri_copy);
  if (has_id) {
    if (push_result_null(out, id) != 0) {
      return -1;
    }
  }
  return 0;
}

static int get_position(const JsonValue *params, long long *out_line,
                        long long *out_char) {
  JsonValue *pos = json_get(params, "position");
  long long line = 0;
  long long character = 0;
  if (!json_as_int(json_get(pos, "line"), &line) ||
      !json_as_int(json_get(pos, "character"), &character) || line < 0 ||
      character < 0) {
    return -1;
  }
  *out_line = line;
  *out_char = character;
  return 0;
}

static int handle_hover(LspSession *s, const JsonValue *params,
                        const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  long long line = 0;
  long long character = 0;
  if (get_position(params, &line, &character) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return push_result_null(out, id);
  }
  size_t start = 0;
  size_t end = 0;
  if (!find_ident_at(doc->text, doc->len, line, character, &start, &end)) {
    return push_result_null(out, id);
  }
  const char *name = doc->text + start;
  size_t name_len = end - start;

  int parse_ok = 0;
  LangModule *mod = parse_doc(doc, &parse_ok);
  LangItem *item = parse_ok ? find_item_named(mod, name, name_len) : NULL;
  WorkspaceIndex widx;
  int have_index = 0;
  const IndexSymbol *sym = NULL;
  if (item == NULL) {
    if (workspace_index_build(s, &widx) != 0) {
      lang_module_free(mod);
      return -1;
    }
    have_index = 1;
    sym = workspace_index_find(&widx, name, name_len, doc->uri);
  }

  StrBuf sig;
  sb_init(&sig);
  if (item != NULL) {
    if (format_item_signature(&sig, item) != 0) {
      sb_free(&sig);
      if (have_index) {
        workspace_index_free(&widx);
      }
      lang_module_free(mod);
      return -1;
    }
  } else if (sym != NULL) {
    if (sb_puts(&sig, sym->sig) != 0) {
      sb_free(&sig);
      if (have_index) {
        workspace_index_free(&widx);
      }
      lang_module_free(mod);
      return -1;
    }
  } else {
    if (sb_puts(&sig, "identifier `") != 0 ||
        sb_append(&sig, name, name_len) != 0 ||
        sb_puts(&sig, "`") != 0) {
      sb_free(&sig);
      if (have_index) {
        workspace_index_free(&widx);
      }
      lang_module_free(mod);
      return -1;
    }
  }

  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 ||
      sb_puts(&sb, "{\"contents\":{\"kind\":\"") != 0) {
    goto done;
  }
  if (item != NULL || sym != NULL) {
    if (sb_puts(&sb, "markdown\",\"value\":") != 0) {
      goto done;
    }
    StrBuf md;
    sb_init(&md);
    if (sb_puts(&md, "```lang\n") != 0 ||
        sb_append(&md, sig.data != NULL ? sig.data : "", sig.len) != 0 ||
        sb_puts(&md, "\n```") != 0) {
      sb_free(&md);
      goto done;
    }
    if (json_append_string(&sb, md.data != NULL ? md.data : "", md.len) != 0) {
      sb_free(&md);
      goto done;
    }
    sb_free(&md);
    if (sb_puts(&sb, "},\"range\":") != 0) {
      goto done;
    }
    if (item != NULL) {
      if (append_span_range(&sb, &item->name_span, doc->text, doc->len) != 0) {
        goto done;
      }
    } else {
      if (append_offset_range(&sb, doc->text, doc->len, start, end) != 0) {
        goto done;
      }
    }
  } else {
    if (sb_puts(&sb, "plaintext\",\"value\":") != 0 ||
        json_append_string(&sb, sig.data != NULL ? sig.data : "", sig.len) != 0 ||
        sb_puts(&sb, "},\"range\":") != 0 ||
        append_offset_range(&sb, doc->text, doc->len, start, end) != 0) {
      goto done;
    }
  }
  if (sb_putc(&sb, '}') != 0 || sb_putc(&sb, '}') != 0) {
    goto done;
  }
  ok = 1;
done:
  sb_free(&sig);
  if (have_index) {
    workspace_index_free(&widx);
  }
  lang_module_free(mod);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int handle_definition(LspSession *s, const JsonValue *params,
                             const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  long long line = 0;
  long long character = 0;
  if (get_position(params, &line, &character) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return push_result_null(out, id);
  }
  size_t start = 0;
  size_t end = 0;
  if (!find_ident_at(doc->text, doc->len, line, character, &start, &end)) {
    return push_result_null(out, id);
  }
  int parse_ok = 0;
  LangModule *mod = parse_doc(doc, &parse_ok);
  LangItem *item =
      parse_ok ? find_item_named(mod, doc->text + start, end - start) : NULL;
  if (item != NULL) {
    StrBuf sb;
    sb_init(&sb);
    int ok = 0;
    if (response_head(&sb, id) != 0 ||
        sb_puts(&sb, "{\"uri\":") != 0 ||
        json_append_cstr(&sb, doc->uri) != 0 ||
        sb_puts(&sb, ",\"range\":") != 0 ||
        append_span_range(&sb, &item->name_span, doc->text, doc->len) != 0 ||
        sb_puts(&sb, "}}") != 0) {
      goto same_done;
    }
    ok = 1;
  same_done:
    lang_module_free(mod);
    if (!ok) {
      sb_free(&sb);
      return -1;
    }
    return msglist_push(out, sb_take(&sb));
  }
  lang_module_free(mod);

  WorkspaceIndex widx;
  if (workspace_index_build(s, &widx) != 0) {
    return -1;
  }
  const IndexSymbol *sym =
      workspace_index_find(&widx, doc->text + start, end - start, doc->uri);
  if (sym == NULL) {
    workspace_index_free(&widx);
    return push_result_null(out, id);
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 ||
      sb_puts(&sb, "{\"uri\":") != 0 ||
      json_append_cstr(&sb, sym->uri) != 0 ||
      sb_puts(&sb, ",\"range\":") != 0 ||
      append_span_range(&sb, &sym->name_span, sym->text, sym->text_len) != 0 ||
      sb_puts(&sb, "}}") != 0) {
    goto done;
  }
  ok = 1;
done:
  workspace_index_free(&widx);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int symbol_kind_for_item(LangItemKind kind) {
  switch (kind) {
    case LANG_ITEM_FN:
    case LANG_ITEM_EXTERN:
    case LANG_ITEM_TEST:
      return 12; /* Function */
    case LANG_ITEM_STRUCT:
      return 23; /* Struct */
    case LANG_ITEM_ENUM:
      return 10; /* Enum */
    case LANG_ITEM_TRAIT:
      return 11; /* Interface */
    case LANG_ITEM_TYPE:
      return 26; /* TypeParameter */
    case LANG_ITEM_CONST:
      return 14; /* Constant */
    case LANG_ITEM_GLOBAL:
      return 13; /* Variable */
    default:
      return 0;
  }
}

static int index_ascii_lower(int c) {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A' + 'a';
  }
  return c;
}

static int index_name_matches(const char *name, const char *query,
                              size_t qlen) {
  if (query == NULL || qlen == 0) {
    return 1;
  }
  size_t nlen = strlen(name);
  if (qlen > nlen) {
    return 0;
  }
  for (size_t i = 0; i + qlen <= nlen; i++) {
    size_t j = 0;
    while (j < qlen &&
           index_ascii_lower((unsigned char)name[i + j]) ==
               index_ascii_lower((unsigned char)query[j])) {
      j++;
    }
    if (j == qlen) {
      return 1;
    }
  }
  return 0;
}

static int handle_workspace_symbol(LspSession *s, const JsonValue *params,
                                   const JsonValue *id, MsgList *out) {
  size_t qlen = 0;
  const char *query = NULL;
  JsonValue *qv = json_get(params, "query");
  if (qv != NULL && qv->type == JSON_STRING) {
    query = json_as_string(qv, &qlen);
  }
  WorkspaceIndex idx;
  if (workspace_index_build(s, &idx) != 0) {
    return -1;
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 || sb_putc(&sb, '[') != 0) {
    goto done;
  }
  size_t emitted = 0;
  for (size_t i = 0; i < idx.n_syms; i++) {
    const IndexSymbol *sym = &idx.syms[i];
    int kind = symbol_kind_for_item(sym->kind);
    if (kind == 0 || !index_name_matches(sym->name, query, qlen)) {
      continue;
    }
    if (emitted > 0 && sb_putc(&sb, ',') != 0) {
      goto done;
    }
    if (sb_puts(&sb, "{\"name\":") != 0 ||
        json_append_cstr(&sb, sym->name) != 0 ||
        sb_printf(&sb, ",\"kind\":%d,\"location\":{\"uri\":", kind) != 0 ||
        json_append_cstr(&sb, sym->uri) != 0 ||
        sb_puts(&sb, ",\"range\":") != 0 ||
        append_span_range(&sb, &sym->name_span, sym->text, sym->text_len) !=
            0 ||
        sb_puts(&sb, "}}") != 0) {
      goto done;
    }
    emitted++;
  }
  if (sb_puts(&sb, "]}") != 0) {
    goto done;
  }
  ok = 1;
done:
  workspace_index_free(&idx);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int handle_document_symbol(LspSession *s, const JsonValue *params,
                                  const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return push_result_null(out, id);
  }
  int parse_ok = 0;
  LangModule *mod = parse_doc(doc, &parse_ok);
  if (!parse_ok) {
    lang_module_free(mod);
    return push_result_null(out, id);
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 || sb_putc(&sb, '[') != 0) {
    goto done;
  }
  size_t emitted = 0;
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it == NULL || it->name == NULL) {
      continue;
    }
    int kind = symbol_kind_for_item(it->kind);
    if (kind == 0) {
      continue;
    }
    if (emitted > 0 && sb_putc(&sb, ',') != 0) {
      goto done;
    }
    if (sb_puts(&sb, "{\"name\":") != 0 ||
        json_append_cstr(&sb, it->name) != 0 ||
        sb_printf(&sb, ",\"kind\":%d,\"range\":", kind) != 0 ||
        append_span_range(&sb, &it->span, doc->text, doc->len) != 0 ||
        sb_puts(&sb, ",\"selectionRange\":") != 0 ||
        append_span_range(&sb, &it->name_span, doc->text, doc->len) != 0 ||
        sb_putc(&sb, '}') != 0) {
      goto done;
    }
    emitted++;
  }
  if (sb_putc(&sb, ']') != 0 || sb_putc(&sb, '}') != 0) {
    goto done;
  }
  ok = 1;
done:
  lang_module_free(mod);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- formatting ------------------------------------------------------ */

static int handle_formatting(LspSession *s, const JsonValue *params,
                             const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return push_result_null(out, id);
  }
  /* Formatting is fixed canonical style; textDocument/formatting options
   * (tabSize/insertSpaces) are intentionally ignored. */
  size_t fmt_len = 0;
  int changed = 0;
  char *formatted = lang_fmt_source(doc->text, doc->len, &fmt_len, &changed);
  if (formatted == NULL || !changed) {
    free(formatted);
    return push_result_raw(out, id, "[]", 2u);
  }
  long long end_line = 0;
  long long end_char = 0;
  lsp_pos_from_offset(doc->text, doc->len, doc->len, &end_line, &end_char);
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 || sb_puts(&sb, "[{\"range\":") != 0 ||
      append_range_from_pos(&sb, 0, 0, end_line, end_char) != 0 ||
      sb_puts(&sb, ",\"newText\":") != 0 ||
      json_append_string(&sb, formatted, fmt_len) != 0 ||
      sb_puts(&sb, "}]}") != 0) {
    goto done;
  }
  ok = 1;
done:
  free(formatted);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- completion ------------------------------------------------------ */

static const char *const kCompletionKeywords[] = {
    "fn", "struct", "enum", "trait", "impl", "type", "const", "global",
    "import", "pub", "return", "if", "else", "match", "while", "for",
    "loop", "break", "continue", "defer", "errdefer", "drop", "unchecked",
    "test", "true", "false", "view", "mut", "move", "linear", "copy",
    "as", "where", "in", "extern",
    /* prelude type identifiers */
    "void", "bool", "i8", "i16",
    "i32", "i64", "u8", "u16", "u32", "u64", "isize", "usize", "f32", "f64",
    "str"};

typedef struct CompEntry {
  char *label;
  char *detail;
  int kind;
  int priority;
} CompEntry;

typedef struct CompList {
  CompEntry *items;
  size_t count;
  size_t cap;
} CompList;

static void comp_init(CompList *l) {
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static void comp_free(CompList *l) {
  for (size_t i = 0; i < l->count; i++) {
    free(l->items[i].label);
    free(l->items[i].detail);
  }
  free(l->items);
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static char *dup_n(const char *s, size_t n) {
  char *p = (char *)malloc(n + 1u);
  if (p == NULL) {
    return NULL;
  }
  if (n > 0) {
    memcpy(p, s, n);
  }
  p[n] = '\0';
  return p;
}

static int comp_add(CompList *l, const char *label, size_t label_len,
                    int kind, const char *detail, int priority) {
  if (label == NULL || label_len == 0 || label_len > (size_t)INT_MAX) {
    return 0;
  }
  if (l->count == l->cap) {
    size_t ncap = l->cap == 0 ? 32u : l->cap * 2u;
    if (ncap > SIZE_MAX / sizeof(CompEntry)) {
      return -1;
    }
    CompEntry *grown =
        (CompEntry *)realloc(l->items, ncap * sizeof(CompEntry));
    if (grown == NULL) {
      return -1;
    }
    l->items = grown;
    l->cap = ncap;
  }
  char *lab = dup_n(label, label_len);
  char *det = detail != NULL ? dup_n(detail, strlen(detail)) : NULL;
  if (lab == NULL || (detail != NULL && det == NULL)) {
    free(lab);
    free(det);
    return -1;
  }
  CompEntry *e = &l->items[l->count];
  e->label = lab;
  e->detail = det;
  e->kind = kind;
  e->priority = priority;
  l->count++;
  return 0;
}

static int comp_cmp(const void *pa, const void *pb) {
  const CompEntry *a = (const CompEntry *)pa;
  const CompEntry *b = (const CompEntry *)pb;
  int c = strcmp(a->label, b->label);
  if (c != 0) {
    return c;
  }
  if (a->priority != b->priority) {
    return a->priority < b->priority ? -1 : 1;
  }
  if (a->kind != b->kind) {
    return a->kind < b->kind ? -1 : 1;
  }
  const char *ad = a->detail != NULL ? a->detail : "";
  const char *bd = b->detail != NULL ? b->detail : "";
  c = strcmp(ad, bd);
  return c;
}

static void comp_sort_dedup(CompList *l) {
  if (l->count > 1) {
    qsort(l->items, l->count, sizeof(CompEntry), comp_cmp);
  }
  size_t w = 0;
  for (size_t i = 0; i < l->count; i++) {
    if (w > 0 && strcmp(l->items[w - 1u].label, l->items[i].label) == 0) {
      free(l->items[i].label);
      free(l->items[i].detail);
      continue;
    }
    if (w != i) {
      l->items[w] = l->items[i];
    }
    w++;
  }
  l->count = w;
}

static int completion_kind_for_item(LangItemKind kind) {
  switch (kind) {
    case LANG_ITEM_FN:
    case LANG_ITEM_EXTERN:
    case LANG_ITEM_TEST:
      return 3; /* Function */
    case LANG_ITEM_STRUCT:
      return 22; /* Struct */
    case LANG_ITEM_ENUM:
      return 13; /* Enum */
    case LANG_ITEM_TRAIT:
      return 8; /* Interface */
    case LANG_ITEM_TYPE:
      return 25; /* TypeParameter */
    case LANG_ITEM_CONST:
      return 21; /* Constant */
    case LANG_ITEM_GLOBAL:
      return 6; /* Variable */
    default:
      return 0;
  }
}

static int handle_completion(LspSession *s, const JsonValue *params,
                             const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  CompList list;
  comp_init(&list);
  if (doc == NULL) {
    return push_result_raw(
        out, id, "{\"isIncomplete\":false,\"items\":[]}", 33u);
  }

  int parse_ok = 0;
  LangModule *mod = parse_doc(doc, &parse_ok);
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  LangDiag diag;
  lang_diag_init(&diag);
  int lex_ok =
      lang_lex_buffer(doc->text, doc->len, doc->uri, &tokens, &n_tokens,
                      &diag) == 0;

  int fail = 0;
  for (size_t i = 0; i < sizeof(kCompletionKeywords) /
                             sizeof(kCompletionKeywords[0]);
       i++) {
    const char *kw = kCompletionKeywords[i];
    if (comp_add(&list, kw, strlen(kw), 14, "keyword", 2) != 0) {
      fail = 1;
      break;
    }
  }
  if (!fail && parse_ok && mod != NULL) {
    for (size_t i = 0; i < mod->n_items; i++) {
      LangItem *it = mod->items[i];
      if (it == NULL || it->name == NULL) {
        continue;
      }
      int kind = completion_kind_for_item(it->kind);
      if (kind == 0) {
        continue;
      }
      StrBuf sig;
      sb_init(&sig);
      if (format_item_signature(&sig, it) != 0) {
        sb_free(&sig);
        fail = 1;
        break;
      }
      const char *detail = sig.data != NULL ? sig.data : "";
      if (comp_add(&list, it->name, strlen(it->name), kind, detail, 0) != 0) {
        sb_free(&sig);
        fail = 1;
        break;
      }
      sb_free(&sig);
    }
  }
  if (!fail) {
    WorkspaceIndex widx;
    if (workspace_index_build(s, &widx) != 0) {
      lang_tokens_free(tokens);
      lang_module_free(mod);
      comp_free(&list);
      return -1;
    }
    for (size_t i = 0; i < widx.n_syms && !fail; i++) {
      const IndexSymbol *sym = &widx.syms[i];
      if (strcmp(sym->uri, doc->uri) == 0) {
        continue;
      }
      int kind = completion_kind_for_item(sym->kind);
      if (kind == 0) {
        continue;
      }
      if (comp_add(&list, sym->name, strlen(sym->name), kind, sym->sig, 1) !=
          0) {
        fail = 1;
      }
    }
    workspace_index_free(&widx);
  }
  if (!fail && lex_ok) {
    for (size_t i = 0; i < n_tokens; i++) {
      const LangToken *t = &tokens[i];
      if (t->kind != LANG_TOK_IDENT) {
        continue;
      }
      if ((size_t)t->offset > doc->len ||
          (size_t)t->length > doc->len - (size_t)t->offset) {
        continue;
      }
      if (comp_add(&list, doc->text + t->offset, t->length, 6, "local",
                   1) != 0) {
        fail = 1;
        break;
      }
    }
  }
  lang_tokens_free(tokens);
  lang_module_free(mod);
  if (fail) {
    comp_free(&list);
    return -1;
  }
  comp_sort_dedup(&list);

  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 ||
      sb_puts(&sb, "{\"isIncomplete\":false,\"items\":[") != 0) {
    goto done;
  }
  for (size_t i = 0; i < list.count; i++) {
    const CompEntry *e = &list.items[i];
    if (i > 0 && sb_putc(&sb, ',') != 0) {
      goto done;
    }
    if (sb_puts(&sb, "{\"label\":") != 0 ||
        json_append_cstr(&sb, e->label) != 0 ||
        sb_printf(&sb, ",\"kind\":%d", e->kind) != 0) {
      goto done;
    }
    if (e->detail != NULL) {
      if (sb_puts(&sb, ",\"detail\":") != 0 ||
          json_append_cstr(&sb, e->detail) != 0) {
        goto done;
      }
    }
    if (sb_putc(&sb, '}') != 0) {
      goto done;
    }
  }
  if (sb_puts(&sb, "]}}") != 0) {
    goto done;
  }
  ok = 1;
done:
  comp_free(&list);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- JSON-RPC dispatch ----------------------------------------------- */

static int process_message(LspSession *s, const char *text, size_t len,
                           MsgList *out) {
  JsonValue *root = NULL;
  if (json_parse(text, len, &root) != 0) {
    return push_error(out, NULL, -32700, "Parse error");
  }
  if (root == NULL || root->type != JSON_OBJECT) {
    json_free(root);
    return push_error(out, NULL, -32600, "Invalid Request");
  }
  JsonValue *jr = json_get(root, "jsonrpc");
  if (jr != NULL && !json_is_str(jr, "2.0")) {
    json_free(root);
    return push_error(out, NULL, -32600, "Invalid Request");
  }
  JsonValue *mv = json_get(root, "method");
  if (mv == NULL || mv->type != JSON_STRING) {
    json_free(root);
    return push_error(out, NULL, -32600, "Invalid Request");
  }
  JsonValue *idv = json_get(root, "id");
  int has_id = (idv != NULL);
  if (has_id && idv->type != JSON_STRING && idv->type != JSON_NUMBER &&
      idv->type != JSON_NULL) {
    json_free(root);
    return push_error(out, NULL, -32600, "Invalid Request");
  }
  JsonValue *params = json_get(root, "params");
  int rc = 0;

  if (json_is_str(mv, "exit")) {
    s->exit_requested = 1;
    s->exit_code = s->shutdown_seen ? 0 : 1;
    if (has_id) {
      rc = push_result_null(out, idv);
    }
    json_free(root);
    return rc;
  }

  if (s->shutdown_seen) {
    if (has_id) {
      rc = push_error(out, idv, -32600, "Server is shutting down");
    }
    json_free(root);
    return rc;
  }

  if (json_is_str(mv, "initialize")) {
    if (has_id) {
      rc = handle_initialize(s, params, out, idv);
    }
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "initialized")) {
    if (has_id) {
      rc = push_result_null(out, idv);
    }
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "shutdown")) {
    s->shutdown_seen = 1;
    if (has_id) {
      rc = push_result_null(out, idv);
    }
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/didOpen")) {
    rc = handle_did_open(s, params, out, has_id, idv);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/didChange")) {
    rc = handle_did_change(s, params, out, has_id, idv);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/didClose")) {
    rc = handle_did_close(s, params, out, has_id, idv);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/hover")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_hover(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/definition")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_definition(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/documentSymbol")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_document_symbol(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "workspace/symbol")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_workspace_symbol(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/formatting")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_formatting(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/completion")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_completion(s, params, idv, out);
    json_free(root);
    return rc;
  }

  if (has_id) {
    rc = push_error(out, idv, -32601, "Method not found");
  }
  json_free(root);
  return rc;
}

/* ---- single-message API ---------------------------------------------- */

int lang_lsp_handle_message(const char *json_in, char **json_out) {
  if (json_out != NULL) {
    *json_out = NULL;
  }
  if (json_out == NULL) {
    return -1;
  }
  const char *input = json_in != NULL ? json_in : "";
  LspSession session;
  session_init(&session);
  MsgList out;
  msglist_init(&out);
  int rc = process_message(&session, input, strlen(input), &out);
  session_free(&session);
  if (rc != 0) {
    msglist_free(&out);
    return -1;
  }
  if (out.count > 0) {
    *json_out = out.items[0];
    out.items[0] = NULL;
    for (size_t i = 1; i < out.count; i++) {
      free(out.items[i]);
    }
  }
  msglist_free(&out);
  return 0;
}

/* ---- framed stdio loop ----------------------------------------------- */

typedef struct ByteReader {
  int fd;
  unsigned char buf[4096];
  size_t pos;
  size_t len;
} ByteReader;

static void br_init(ByteReader *r, int fd) {
  r->fd = fd;
  r->pos = 0;
  r->len = 0;
}

/* Returns byte 0..255, -1 on EOF, -2 on read error. */
static int br_getc(ByteReader *r) {
  while (r->pos >= r->len) {
    ssize_t n = read(r->fd, r->buf, sizeof(r->buf));
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -2;
    }
    if (n == 0) {
      return -1;
    }
    r->len = (size_t)n;
    r->pos = 0;
  }
  return (int)r->buf[r->pos++];
}

static int br_read_exact(ByteReader *r, char *dst, size_t n) {
  size_t off = 0;
  while (off < n) {
    if (r->pos < r->len) {
      size_t avail = r->len - r->pos;
      size_t take = n - off < avail ? n - off : avail;
      memcpy(dst + off, r->buf + r->pos, take);
      r->pos += take;
      off += take;
      continue;
    }
    ssize_t got = read(r->fd, r->buf, sizeof(r->buf));
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (got == 0) {
      return -1;
    }
    r->len = (size_t)got;
    r->pos = 0;
  }
  return 0;
}

/* Read one header line (without trailing LF / CRLF) into line.
 * Returns 1 on line, 0 on clean EOF before any byte, -1 on error/EOF mid-line
 * or oversized header line. */
static int read_header_line(ByteReader *r, StrBuf *line) {
  line->len = 0;
  if (line->data != NULL) {
    line->data[0] = '\0';
  }
  size_t got = 0;
  for (;;) {
    int c = br_getc(r);
    if (c == -1) {
      return got == 0 ? 0 : -1;
    }
    if (c == -2) {
      return -1;
    }
    if (c == '\n') {
      break;
    }
    if (got >= 8192u) {
      return -1;
    }
    if (sb_putc(line, (char)c) != 0) {
      return -1;
    }
    got++;
  }
  if (line->len > 0 && line->data[line->len - 1u] == '\r') {
    line->len--;
    line->data[line->len] = '\0';
  }
  return 1;
}

static int ascii_lower(int c) {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A' + 'a';
  }
  return c;
}

static int header_name_is(const char *name, size_t len, const char *want) {
  size_t wlen = strlen(want);
  if (len != wlen) {
    return 0;
  }
  for (size_t i = 0; i < len; i++) {
    if (ascii_lower((unsigned char)name[i]) !=
        ascii_lower((unsigned char)want[i])) {
      return 0;
    }
  }
  return 1;
}

static int parse_content_length(const char *v, size_t len,
                                unsigned long long *out) {
  while (len > 0 && (v[0] == ' ' || v[0] == '\t')) {
    v++;
    len--;
  }
  while (len > 0 && (v[len - 1u] == ' ' || v[len - 1u] == '\t')) {
    len--;
  }
  if (len == 0) {
    return -1;
  }
  unsigned long long val = 0;
  for (size_t i = 0; i < len; i++) {
    if (v[i] < '0' || v[i] > '9') {
      return -1;
    }
    unsigned digit = (unsigned)(v[i] - '0');
    if (val > (ULLONG_MAX - digit) / 10ULL) {
      return -1;
    }
    val = val * 10ULL + digit;
  }
  *out = val;
  return 0;
}

static int write_all(int fd, const char *data, size_t len) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, data + off, len - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (n == 0) {
      return -1;
    }
    off += (size_t)n;
  }
  return 0;
}

static int write_frame(int fd, const char *body, size_t len) {
  char hdr[64];
  int n = snprintf(hdr, sizeof(hdr), "Content-Length: %zu\r\n\r\n", len);
  if (n < 0 || (size_t)n >= sizeof(hdr)) {
    return -1;
  }
  if (write_all(fd, hdr, (size_t)n) != 0) {
    return -1;
  }
  return write_all(fd, body, len);
}

int lang_lsp_run(int in_fd, int out_fd) {
  LspSession session;
  session_init(&session);
  ByteReader br;
  br_init(&br, in_fd);
  StrBuf line;
  sb_init(&line);
  int result = 0;

  for (;;) {
    unsigned long long content_length = 0;
    int have_cl = 0;
    int bad_header = 0;
    int saw_any = 0;
    int header_done = 0;
    while (!header_done) {
      int lr = read_header_line(&br, &line);
      if (lr == 0) {
        if (saw_any) {
          result = 1;
        } else {
          result = session.shutdown_seen ? 0 : 1;
        }
        goto done;
      }
      if (lr < 0) {
        result = 1;
        goto done;
      }
      saw_any = 1;
      if (line.len == 0) {
        header_done = 1;
        break;
      }
      const char *colon = memchr(line.data, ':', line.len);
      if (colon == NULL) {
        bad_header = 1;
        continue;
      }
      size_t name_len = (size_t)(colon - line.data);
      const char *val = colon + 1;
      size_t val_len = line.len - name_len - 1u;
      if (header_name_is(line.data, name_len, "content-length")) {
        if (parse_content_length(val, val_len, &content_length) != 0) {
          bad_header = 1;
        } else if (content_length > (unsigned long long)LANG_LSP_MAX_MESSAGE) {
          /* Reject oversized messages without reading or allocating them. */
          result = 1;
          goto done;
        } else {
          have_cl = 1;
        }
      }
    }
    if (bad_header || !have_cl) {
      result = 1;
      goto done;
    }
    size_t body_len = (size_t)content_length;
    char *body = (char *)malloc(body_len + 1u);
    if (body == NULL) {
      result = 1;
      goto done;
    }
    if (br_read_exact(&br, body, body_len) != 0) {
      free(body);
      result = 1;
      goto done;
    }
    body[body_len] = '\0';
    MsgList out;
    msglist_init(&out);
    if (process_message(&session, body, body_len, &out) != 0) {
      msglist_free(&out);
      free(body);
      result = 1;
      goto done;
    }
    free(body);
    for (size_t i = 0; i < out.count; i++) {
      if (write_frame(out_fd, out.items[i], strlen(out.items[i])) != 0) {
        msglist_free(&out);
        result = 1;
        goto done;
      }
    }
    msglist_free(&out);
    if (session.exit_requested) {
      result = session.exit_code;
      goto done;
    }
  }

done:
  sb_free(&line);
  session_free(&session);
  return result;
}
