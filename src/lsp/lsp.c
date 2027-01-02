#include "lsp.h"

#include "json.h"
#include "../frontend/frontend.h"
#include "../tools/fix.h"
#include "../tools/fmt.h"
#include "../tools/lint.h"
#include "../query/qe.h"
#include "../query/source_graph.h"
#include "../store/sha256.h"
#include "../store/store.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char *uri_to_path(const char *uri);
static char *canonical_path_dup(const char *path);
typedef struct LspRuntime LspRuntime;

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
  /* Last semantic-token result served for this document, used only by
   * semanticTokens/full/delta. */
  long long *sem_data;
  size_t sem_count;
  char *sem_result_id;
  uint64_t generation; /* monotonic per-session edit revision */
} LspDoc;

typedef struct LspCancel {
  atomic_int flag;
} LspCancel;

typedef struct LspSummarySym {
  char *name;
  char *sig;
  LangSpan name_span;
  LangSpan item_span;
  LangItemKind kind;
} LspSummarySym;

typedef struct LspSummaryImport {
  char **parts;
  size_t count;
} LspSummaryImport;

typedef struct LspSummary {
  char *path_key;
  uint8_t hash[32];
  char hash_hex[65];
  int parse_ok;
  LspSummarySym *syms;
  size_t n_syms;
  LspSummaryImport *imports;
  size_t n_imports;
  int refs;
  uint64_t last_used;
  struct LspSummary *next;
} LspSummary;

typedef struct LspSummaryCache {
  LspSummary *head;
  size_t count;
  uint64_t clock;
  uint64_t hits;
  uint64_t misses;
  uint64_t evictions;
  uint64_t disk_hits;
  uint64_t disk_misses;
  uint64_t disk_writes;
  uint64_t disk_errors;
  uint64_t disk_corrupt;
  char *disk_dir;
  uint64_t disk_budget;
  int disk_error_logged;
} LspSummaryCache;

typedef struct LspModuleEntry {
  char *path_key;
  uint8_t hash[32];
  char hash_hex[65];
  LangModule *mod;
  int parse_ok;
  int refs;
  uint64_t last_used;
  struct LspModuleEntry *next;
} LspModuleEntry;

typedef struct LspModuleCache {
  LspModuleEntry *head;
  size_t count;
  uint64_t clock;
  uint64_t hits;
  uint64_t misses;
  uint64_t evictions;
} LspModuleCache;

typedef struct LspSession {
  LspDoc *docs;
  size_t n_docs;
  size_t cap_docs;
  char *workspace_root;
  int shutdown_seen;
  int exit_requested;
  int exit_code;
  int trace_level; /* 0 off, 1 messages, 2 verbose */
  /* Asynchronous session state: `cancel` points at the running request's
   * cancellation flag (NULL for the synchronous single-message API);
   * `runtime` schedules background diagnostics in the framed stdio loop. */
  LspCancel *cancel;
  int async_mode;
  LspRuntime *runtime;
  LspModuleCache mod_cache;
  LspSummaryCache sum_cache;
  Qe *qe;
  Store *qe_store;
  int qe_store_attempted;
  LangSourceGraph *source_graph;
  int owns_source_graph;
  uint64_t generation_seq;
} LspSession;

static int lsp_cancelled(const LspSession *s) {
  if (s == NULL || s->cancel == NULL) {
    return 0;
  }
  return atomic_load_explicit(&s->cancel->flag, memory_order_acquire) != 0;
}

static int lsp_fmt_cancelled(void *ud) {
  return lsp_cancelled((const LspSession *)ud);
}

static int runtime_schedule_diag(LspSession *s, const LspDoc *doc);
static void runtime_cancel_doc_diags(LspRuntime *rt, const char *uri);
static LangModule *lsp_parse_cached(LspSession *s, const char *uri,
                                       const char *text, size_t len,
                                       const char *path_hint, int *out_ok);
static void lsp_module_release(LspSession *s, LangModule *mod);
static void lsp_cache_configure(LspSession *s);
static void lsp_disk_budget_configure(LspSession *s);
static void lsp_cache_free(LspSession *s);
static void lsp_cache_invalidate_uri(LspSession *s, const char *uri);
static int lsp_mkdir_p(const char *path);
static void lsp_qe_free(LspSession *s);
static Qe *lsp_qe_ensure(LspSession *s);
static void lsp_source_graph_ensure(LspSession *s);

typedef struct MsgList {
  char **items;
  size_t count;
  size_t cap;
} MsgList;

typedef struct LspJob {
  struct LspJob *next;
  char *body;
  size_t len;
  int has_id;
  char *id_key;
  LspCancel cancel;
} LspJob;

typedef struct DiagJob {
  struct DiagJob *next;
  char *uri;
  char *text;
  size_t len;
  int has_version;
  long long version;
  uint64_t generation;
  LangSourceGraph *sgraph;
  int owns_sgraph;
  LspCancel cancel;
  char *result_json;
  /* Snapshot of all open documents scheduled with this diagnostic job so
   * imported overlays and content hashes match the request generation. */
  char **snap_uris;
  char **snap_texts;
  size_t *snap_lens;
  size_t n_snap;
} DiagJob;

typedef struct RtGen {
  char *uri;
  uint64_t generation;
  struct RtGen *next;
} RtGen;

struct LspRuntime {
  pthread_mutex_t mu;
  pthread_cond_t cv_worker;
  pthread_cond_t cv_bg;
  LspJob *fg_head;
  LspJob *fg_tail;
  LspJob *active;
  DiagJob *bg_head;
  DiagJob *bg_tail;
  DiagJob *bg_active;
  DiagJob *res_head;
  DiagJob *res_tail;
  int bg_stop;
  int stop_after_exit;
  int reader_eof;
  int reader_error;
  int exit_requested;
  int finished;
  int result;
  int bg_thread_started;
  pthread_t bg_thread;
  LspSession *session;
  RtGen *gens;
};

static void doc_sem_cache_clear(LspDoc *doc) {
  free(doc->sem_data);
  free(doc->sem_result_id);
  doc->sem_data = NULL;
  doc->sem_count = 0;
  doc->sem_result_id = NULL;
}

static void session_init(LspSession *s) {
  memset(s, 0, sizeof(*s));
}

static void session_free(LspSession *s) {
  for (size_t i = 0; i < s->n_docs; i++) {
    free(s->docs[i].uri);
    free(s->docs[i].text);
    doc_sem_cache_clear(&s->docs[i]);
  }
  free(s->docs);
  free(s->workspace_root);
  lsp_cache_free(s);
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
    doc->generation = ++s->generation_seq;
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
  doc->generation = ++s->generation_seq;
  return 0;
}

static void session_remove_doc(LspSession *s, const char *uri) {
  for (size_t i = 0; i < s->n_docs; i++) {
    if (strcmp(s->docs[i].uri, uri) == 0) {
      free(s->docs[i].uri);
      free(s->docs[i].text);
      doc_sem_cache_clear(&s->docs[i]);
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

typedef struct LspOverlaySet {
  LangOverlay *items;
  char **paths;
  size_t count;
} LspOverlaySet;

static void overlay_set_free(LspOverlaySet *set) {
  if (set == NULL) {
    return;
  }
  for (size_t i = 0; i < set->count; i++) {
    free(set->paths[i]);
  }
  free(set->paths);
  free(set->items);
  memset(set, 0, sizeof(*set));
}

/* Build in-memory overlays for every open document in the session. */
static int overlay_set_build(const LspSession *s, LspOverlaySet *set) {
  memset(set, 0, sizeof(*set));
  if (s == NULL || s->n_docs == 0) {
    return 0;
  }
  set->items = (LangOverlay *)calloc(s->n_docs, sizeof(LangOverlay));
  set->paths = (char **)calloc(s->n_docs, sizeof(char *));
  if (set->items == NULL || set->paths == NULL) {
    overlay_set_free(set);
    return -1;
  }
  for (size_t i = 0; i < s->n_docs; i++) {
    char *path = uri_to_path(s->docs[i].uri);
    if (path == NULL) {
      continue;
    }
    set->paths[set->count] = path;
    set->items[set->count].path = path;
    set->items[set->count].src = s->docs[i].text;
    set->items[set->count].len = s->docs[i].len;
    set->count++;
  }
  return 0;
}

static int publish_diagnostics(LspSession *s, LspDoc *doc, MsgList *out) {
  if (lsp_cancelled(s)) {
    return -1;
  }
  LspOverlaySet ovs;
  if (overlay_set_build(s, &ovs) != 0) {
    return -1;
  }
  lsp_source_graph_ensure(s);
  int sgraph_bound = 0;
  if (s->source_graph != NULL) {
    lang_sgraph_thread_bind(s->source_graph);
    sgraph_bound = 1;
  }
  char *lint_path = uri_to_path(doc->uri);
  const char *lint_file = lint_path != NULL ? lint_path : doc->uri;
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  LangDiag loader_diag;
  lang_diag_init(&loader_diag);
  int lrc = lang_program_load_source_overlays(
      lint_file, doc->text, doc->len, ovs.items, ovs.count, 1u, &prog,
      &loader_diag);
  if (lrc != 0) {
    if (loader_diag.has_error) {
      diag = loader_diag;
    } else {
      (void)lang_check_source(doc->uri, doc->text, doc->len, &diag);
    }
  } else if (prog != NULL) {
    LangDiag sema_diag;
    lang_diag_init(&sema_diag);
    if (lang_check_module(lang_program_module(prog), &sema_diag) != 0 &&
        sema_diag.has_error) {
      diag = sema_diag;
    }
    lang_program_free(prog);
  }
  if (diag.has_error && diag.file[0] != '\0' &&
      strcmp(diag.file, lint_file) != 0 && strcmp(diag.file, doc->uri) != 0) {
    char *df = canonical_path_dup(diag.file);
    char *rf = canonical_path_dup(lint_file);
    int same = df != NULL && rf != NULL && strcmp(df, rf) == 0;
    free(df);
    free(rf);
    if (!same) {
      /* A diagnostic owned by another imported file must not be reported
       * under the root document's URI with that file's source span. */
      lang_diag_init(&diag);
    }
  }
  if (lsp_cancelled(s)) {
    if (sgraph_bound) {
      lang_sgraph_thread_unbind();
    }
    overlay_set_free(&ovs);
    free(lint_path);
    return -1;
  }

  LangLintFinding *findings = NULL;
  size_t n_findings = 0;
  LangDiag lint_diag;
  lang_diag_init(&lint_diag);
  int lrc_lint = lang_lint_findings_overlay_cancellable(
      doc->text, doc->len, lint_file, ovs.items, ovs.count, &findings,
      &n_findings, &lint_diag, lsp_fmt_cancelled, s);
  if (sgraph_bound) {
    lang_sgraph_thread_unbind();
  }
  if (lrc_lint != 0) {
    n_findings = 0;
  }
  overlay_set_free(&ovs);
  free(lint_path);
  if (lrc_lint == 2 || lsp_cancelled(s)) {
    lang_lint_findings_free(findings, n_findings);
    return -1;
  }

  StrBuf sb;
  sb_init(&sb);
  if (sb_puts(&sb,
              "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/publishDiagnostics\",\"params\":{\"uri\":") != 0 ||
      json_append_cstr(&sb, doc->uri) != 0) {
    lang_lint_findings_free(findings, n_findings);
    sb_free(&sb);
    return -1;
  }
  if (doc->has_version) {
    if (sb_printf(&sb, ",\"version\":%lld", doc->version) != 0) {
      lang_lint_findings_free(findings, n_findings);
      sb_free(&sb);
      return -1;
    }
  }
  if (sb_puts(&sb, ",\"diagnostics\":[") != 0) {
    lang_lint_findings_free(findings, n_findings);
    sb_free(&sb);
    return -1;
  }
  size_t emitted = 0;
  if (diag.has_error) {
    if (append_diag_item(&sb, doc->text, doc->len, &diag.span, 1, diag.code,
                         diag.message) != 0) {
      lang_lint_findings_free(findings, n_findings);
      sb_free(&sb);
      return -1;
    }
    emitted++;
  }
  for (size_t i = 0; i < n_findings; i++) {
    if (emitted > 0 && sb_putc(&sb, ',') != 0) {
      lang_lint_findings_free(findings, n_findings);
      sb_free(&sb);
      return -1;
    }
    if (append_diag_item(&sb, doc->text, doc->len, &findings[i].span, 2,
                         findings[i].code, findings[i].message) != 0) {
      lang_lint_findings_free(findings, n_findings);
      sb_free(&sb);
      return -1;
    }
    emitted++;
  }
  lang_lint_findings_free(findings, n_findings);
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

/* ---- async runtime: queue, cancellation, background diagnostics ------ */

static void diag_job_free(DiagJob *job) {
  if (job == NULL) {
    return;
  }
  free(job->uri);
  free(job->text);
  free(job->result_json);
  if (job->snap_uris != NULL) {
    for (size_t i = 0; i < job->n_snap; i++) {
      free(job->snap_uris[i]);
    }
  }
  if (job->snap_texts != NULL) {
    for (size_t i = 0; i < job->n_snap; i++) {
      free(job->snap_texts[i]);
    }
  }
  free(job->snap_uris);
  free(job->snap_texts);
  free(job->snap_lens);
  free(job);
}

static void lsp_job_free(LspJob *job) {
  if (job == NULL) {
    return;
  }
  free(job->body);
  free(job->id_key);
  free(job);
}

static int runtime_init(LspRuntime *rt) {
  memset(rt, 0, sizeof(*rt));
  if (pthread_mutex_init(&rt->mu, NULL) != 0) {
    return -1;
  }
  if (pthread_cond_init(&rt->cv_worker, NULL) != 0) {
    pthread_mutex_destroy(&rt->mu);
    return -1;
  }
  if (pthread_cond_init(&rt->cv_bg, NULL) != 0) {
    pthread_cond_destroy(&rt->cv_worker);
    pthread_mutex_destroy(&rt->mu);
    return -1;
  }
  return 0;
}

static void runtime_cancel_all_diags_locked(LspRuntime *rt) {
  for (DiagJob *j = rt->bg_head; j != NULL; j = j->next) {
    atomic_store_explicit(&j->cancel.flag, 1, memory_order_release);
  }
  if (rt->bg_active != NULL) {
    atomic_store_explicit(&rt->bg_active->cancel.flag, 1,
                          memory_order_release);
  }
  for (DiagJob *j = rt->res_head; j != NULL; j = j->next) {
    atomic_store_explicit(&j->cancel.flag, 1, memory_order_release);
  }
}

static void runtime_cancel_doc_diags_locked(LspRuntime *rt,
                                            const char *uri) {
  for (DiagJob *j = rt->bg_head; j != NULL; j = j->next) {
    if (strcmp(j->uri, uri) == 0) {
      atomic_store_explicit(&j->cancel.flag, 1, memory_order_release);
    }
  }
  if (rt->bg_active != NULL &&
      strcmp(rt->bg_active->uri, uri) == 0) {
    atomic_store_explicit(&rt->bg_active->cancel.flag, 1,
                          memory_order_release);
  }
  for (DiagJob *j = rt->res_head; j != NULL; j = j->next) {
    if (strcmp(j->uri, uri) == 0) {
      atomic_store_explicit(&j->cancel.flag, 1, memory_order_release);
    }
  }
}

static void runtime_cancel_all_diags(LspRuntime *rt) {
  if (rt == NULL) {
    return;
  }
  pthread_mutex_lock(&rt->mu);
  runtime_cancel_all_diags_locked(rt);
  pthread_mutex_unlock(&rt->mu);
}

static void runtime_cancel_doc_diags(LspRuntime *rt, const char *uri) {
  if (rt == NULL) {
    return;
  }
  pthread_mutex_lock(&rt->mu);
  runtime_cancel_doc_diags_locked(rt, uri);
  pthread_mutex_unlock(&rt->mu);
}

static int runtime_schedule_diag(LspSession *s, const LspDoc *doc) {
  if (s == NULL || s->runtime == NULL || doc == NULL) {
    return -1;
  }
  lsp_source_graph_ensure(s);
  DiagJob *job = (DiagJob *)calloc(1u, sizeof(DiagJob));
  if (job == NULL) {
    return -1;
  }
  job->uri = dup_bytes(doc->uri, strlen(doc->uri));
  job->text = dup_bytes(doc->text, doc->len);
  job->len = doc->len;
  job->has_version = doc->has_version;
  job->version = doc->version;
  job->generation = doc->generation;
  job->sgraph = s->source_graph;
  job->owns_sgraph = 0;
  atomic_init(&job->cancel.flag, 0);
  if (job->uri == NULL || job->text == NULL) {
    diag_job_free(job);
    return -1;
  }
  if (s->n_docs > 0) {
    job->snap_uris = (char **)calloc(s->n_docs, sizeof(char *));
    job->snap_texts = (char **)calloc(s->n_docs, sizeof(char *));
    job->snap_lens = (size_t *)calloc(s->n_docs, sizeof(size_t));
    if (job->snap_uris == NULL || job->snap_texts == NULL ||
        job->snap_lens == NULL) {
      diag_job_free(job);
      return -1;
    }
    for (size_t i = 0; i < s->n_docs; i++) {
      job->snap_uris[i] = dup_bytes(s->docs[i].uri, strlen(s->docs[i].uri));
      job->snap_texts[i] = dup_bytes(s->docs[i].text, s->docs[i].len);
      job->snap_lens[i] = s->docs[i].len;
      job->n_snap = i + 1u;
      if (job->snap_uris[i] == NULL || job->snap_texts[i] == NULL) {
        diag_job_free(job);
        return -1;
      }
    }
  }
  LspRuntime *rt = s->runtime;
  pthread_mutex_lock(&rt->mu);
  if (rt->bg_stop) {
    pthread_mutex_unlock(&rt->mu);
    diag_job_free(job);
    return 0;
  }
  {
    RtGen *g = rt->gens;
    while (g != NULL && g->uri != NULL && strcmp(g->uri, doc->uri) != 0) {
      g = g->next;
    }
    if (g == NULL) {
      g = (RtGen *)calloc(1, sizeof(RtGen));
      if (g != NULL) {
        g->uri = dup_bytes(doc->uri, strlen(doc->uri));
        if (g->uri == NULL) {
          free(g);
          g = NULL;
        } else {
          g->next = rt->gens;
          rt->gens = g;
        }
      }
    }
    if (g != NULL) {
      g->generation = doc->generation;
    }
  }
  if (rt->bg_tail == NULL) {
    rt->bg_head = job;
  } else {
    rt->bg_tail->next = job;
  }
  rt->bg_tail = job;
  pthread_cond_signal(&rt->cv_bg);
  pthread_mutex_unlock(&rt->mu);
  return 0;
}

static void runtime_cancel_request_locked(LspRuntime *rt, const char *id_key) {
  if (id_key == NULL) {
    return;
  }
  for (LspJob *j = rt->fg_head; j != NULL; j = j->next) {
    if (j->has_id && j->id_key != NULL && strcmp(j->id_key, id_key) == 0) {
      atomic_store_explicit(&j->cancel.flag, 1, memory_order_release);
    }
  }
  if (rt->active != NULL && rt->active->has_id &&
      rt->active->id_key != NULL &&
      strcmp(rt->active->id_key, id_key) == 0) {
    atomic_store_explicit(&rt->active->cancel.flag, 1, memory_order_release);
  }
}

static void *runtime_bg_main(void *arg) {
  LspRuntime *rt = (LspRuntime *)arg;
  for (;;) {
    pthread_mutex_lock(&rt->mu);
    while (!rt->bg_stop && rt->bg_head == NULL) {
      pthread_cond_wait(&rt->cv_bg, &rt->mu);
    }
    if (rt->bg_stop) {
      DiagJob *queued = rt->bg_head;
      rt->bg_head = NULL;
      rt->bg_tail = NULL;
      pthread_mutex_unlock(&rt->mu);
      while (queued != NULL) {
        DiagJob *next = queued->next;
        diag_job_free(queued);
        queued = next;
      }
      return NULL;
    }
    DiagJob *job = rt->bg_head;
    rt->bg_head = job->next;
    if (rt->bg_head == NULL) {
      rt->bg_tail = NULL;
    }
    job->next = NULL;
    rt->bg_active = job;
    pthread_mutex_unlock(&rt->mu);

    char *json = NULL;
    if (!atomic_load_explicit(&job->cancel.flag, memory_order_acquire)) {
      LspDoc snap;
      memset(&snap, 0, sizeof(snap));
      snap.uri = job->uri;
      snap.text = job->text;
      snap.len = job->len;
      snap.has_version = job->has_version;
      snap.version = job->version;
      LspSession tmp;
      session_init(&tmp);
      tmp.cancel = &job->cancel;
      tmp.source_graph = job->sgraph;
      tmp.owns_source_graph = 0;
      for (size_t i = 0; i < job->n_snap; i++) {
        if (session_set_doc(&tmp, job->snap_uris[i], job->snap_texts[i],
                            job->snap_lens[i], 0, 0) != 0) {
          break;
        }
      }
      MsgList out;
      msglist_init(&out);
      if (publish_diagnostics(&tmp, &snap, &out) == 0 && out.count > 0) {
        json = out.items[0];
        out.items[0] = NULL;
      }
      msglist_free(&out);
      session_free(&tmp);
    }

    pthread_mutex_lock(&rt->mu);
    rt->bg_active = NULL;
    int canceled = atomic_load_explicit(&job->cancel.flag, memory_order_acquire) ||
                   rt->bg_stop;
    if (!canceled && !job->owns_sgraph) {
      RtGen *g = rt->gens;
      while (g != NULL && g->uri != NULL &&
             strcmp(g->uri, job->uri) != 0) {
        g = g->next;
      }
      if (g != NULL && g->generation != job->generation) {
        canceled = 1;
      }
    }
    int delivered = 0;
    if (!canceled && json != NULL) {
      job->result_json = json;
      json = NULL;
      if (rt->res_tail == NULL) {
        rt->res_head = job;
      } else {
        rt->res_tail->next = job;
      }
      rt->res_tail = job;
      delivered = 1;
      pthread_cond_signal(&rt->cv_worker);
    }
    pthread_mutex_unlock(&rt->mu);
    free(json);
    if (!delivered) {
      diag_job_free(job);
    }
  }
}

static int runtime_start_bg(LspRuntime *rt) {
  if (pthread_create(&rt->bg_thread, NULL, runtime_bg_main, rt) != 0) {
    return -1;
  }
  rt->bg_thread_started = 1;
  return 0;
}

static void runtime_stop_bg(LspRuntime *rt) {
  if (rt == NULL) {
    return;
  }
  pthread_mutex_lock(&rt->mu);
  runtime_cancel_all_diags_locked(rt);
  rt->bg_stop = 1;
  pthread_cond_broadcast(&rt->cv_bg);
  pthread_mutex_unlock(&rt->mu);
  if (rt->bg_thread_started) {
    (void)pthread_join(rt->bg_thread, NULL);
    rt->bg_thread_started = 0;
  }
}

static void runtime_destroy(LspRuntime *rt) {
  if (rt == NULL) {
    return;
  }
  runtime_stop_bg(rt);
  for (LspJob *j = rt->fg_head; j != NULL; j = j->next) {
    lsp_job_free(j);
  }
  rt->fg_head = NULL;
  rt->fg_tail = NULL;
  lsp_job_free(rt->active);
  rt->active = NULL;
  for (DiagJob *j = rt->res_head; j != NULL; j = j->next) {
    diag_job_free(j);
  }
  rt->res_head = NULL;
  rt->res_tail = NULL;
  for (DiagJob *j = rt->bg_head; j != NULL; j = j->next) {
    diag_job_free(j);
  }
  rt->bg_head = NULL;
  rt->bg_tail = NULL;
  diag_job_free(rt->bg_active);
  rt->bg_active = NULL;
  for (RtGen *g = rt->gens; g != NULL; ) {
    RtGen *next = g->next;
    free(g->uri);
    free(g);
    g = next;
  }
  rt->gens = NULL;
  pthread_cond_destroy(&rt->cv_bg);
  pthread_cond_destroy(&rt->cv_worker);
  pthread_mutex_destroy(&rt->mu);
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

/* Parse source text through the session module cache. Returns module or
 * NULL; *out_ok is set to 1 only when parsing succeeded. The returned module
 * is referenced by the cache and must be released with lsp_module_release. */
static LangModule *parse_source_text(LspSession *s, const char *uri,
                                     const char *text, size_t len,
                                     const char *path_hint, int *out_ok) {
  return lsp_parse_cached(s, uri, text, len, path_hint, out_ok);
}

/* Parse the stored document through the session module cache. */
static LangModule *parse_doc(LspSession *s, LspDoc *doc, int *out_ok) {
  return parse_source_text(s, doc->uri, doc->text, doc->len, NULL, out_ok);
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

/* ---- cross-request parse/summary cache ------------------------------- */

#define LSP_MODULE_CACHE_MAX 128u
#define LSP_SUMMARY_CACHE_MAX 512u
#define LSP_CACHE_FILE_MAX (64u * 1024u * 1024u)

static char *lsp_path_key_for_uri(const char *uri) {
  if (uri == NULL) {
    return NULL;
  }
  char *p = uri_to_path(uri);
  if (p == NULL) {
    return dup_bytes(uri, strlen(uri));
  }
  char *key = canonical_path_dup(p);
  free(p);
  return key;
}

static void lsp_hash_hex(const uint8_t hash[32], char out[65]) {
  static const char hex[] = "0123456789abcdef";
  for (size_t i = 0; i < 32; i++) {
    out[i * 2u] = hex[hash[i] >> 4];
    out[i * 2u + 1u] = hex[hash[i] & 0x0Fu];
  }
  out[64] = '\0';
}

static int lsp_hex_nibble(int c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return -1;
}

static int lsp_parse_hex(const char *hex, size_t len, uint8_t *out,
                         size_t out_len) {
  if (len != out_len * 2u) {
    return -1;
  }
  for (size_t i = 0; i < out_len; i++) {
    int hi = lsp_hex_nibble((unsigned char)hex[i * 2u]);
    int lo = lsp_hex_nibble((unsigned char)hex[i * 2u + 1u]);
    if (hi < 0 || lo < 0) {
      return -1;
    }
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return 0;
}

static void lsp_summary_free(LspSummary *sum) {
  if (sum == NULL) {
    return;
  }
  free(sum->path_key);
  for (size_t i = 0; i < sum->n_syms; i++) {
    free(sum->syms[i].name);
    free(sum->syms[i].sig);
  }
  free(sum->syms);
  for (size_t i = 0; i < sum->n_imports; i++) {
    for (size_t j = 0; j < sum->imports[i].count; j++) {
      free(sum->imports[i].parts[j]);
    }
    free(sum->imports[i].parts);
  }
  free(sum->imports);
  free(sum);
}

static void lsp_module_entry_free(LspModuleEntry *e) {
  if (e == NULL) {
    return;
  }
  free(e->path_key);
  lang_module_free(e->mod);
  free(e);
}

static void lsp_qe_free(LspSession *s) {
  if (s == NULL) {
    return;
  }
  if (s->source_graph != NULL && s->owns_source_graph) {
    lang_sgraph_free(s->source_graph);
  }
  s->source_graph = NULL;
  s->owns_source_graph = 0;
  if (s->qe != NULL) {
    if (s->qe_store != NULL) {
      qe_persist_detach(s->qe);
    }
    qe_free(s->qe);
    s->qe = NULL;
  }
  if (s->qe_store != NULL) {
    store_close(s->qe_store);
    s->qe_store = NULL;
  }
  s->qe_store_attempted = 0;
}

static void lsp_cache_free(LspSession *s) {
  lsp_qe_free(s);
  LspModuleEntry *me = s->mod_cache.head;
  while (me != NULL) {
    LspModuleEntry *next = me->next;
    lsp_module_entry_free(me);
    me = next;
  }
  s->mod_cache.head = NULL;
  s->mod_cache.count = 0;
  LspSummary *sm = s->sum_cache.head;
  while (sm != NULL) {
    LspSummary *next = sm->next;
    lsp_summary_free(sm);
    sm = next;
  }
  s->sum_cache.head = NULL;
  s->sum_cache.count = 0;
  free(s->sum_cache.disk_dir);
  s->sum_cache.disk_dir = NULL;
}

static void lsp_disk_budget_configure(LspSession *s) {
  s->sum_cache.disk_budget = 0;
  if (s->sum_cache.disk_dir == NULL) {
    return;
  }
  uint64_t budget = 0;
  int specified = 0;
  char err[128];
  if (store_env_budget(&budget, &specified, err, sizeof(err)) != 0) {
    s->sum_cache.disk_errors++;
    if (!s->sum_cache.disk_error_logged) {
      fprintf(stderr, "lang-lsp: cache: %s\n", err);
      s->sum_cache.disk_error_logged = 1;
    }
  } else if (specified != 0) {
    s->sum_cache.disk_budget = budget;
  }
}

static void lsp_cache_configure(LspSession *s) {
  lsp_qe_free(s);
  free(s->sum_cache.disk_dir);
  s->sum_cache.disk_dir = NULL;
  s->sum_cache.disk_error_logged = 0;
  s->sum_cache.disk_budget = 0;
  const char *env = getenv("LANG_LSP_CACHE");
  if (env != NULL && env[0] != '\0') {
    if (strcmp(env, "off") == 0 || strcmp(env, "0") == 0) {
      return;
    }
    s->sum_cache.disk_dir = dup_bytes(env, strlen(env));
    lsp_disk_budget_configure(s);
    return;
  }
  if (s->workspace_root == NULL || s->workspace_root[0] == '\0') {
    return;
  }
  size_t rlen = strlen(s->workspace_root);
  static const char suffix[] = "/.lang/lsp-cache";
  size_t slen = sizeof(suffix) - 1u;
  char *dir = (char *)malloc(rlen + slen + 1u);
  if (dir == NULL) {
    return;
  }
  memcpy(dir, s->workspace_root, rlen);
  memcpy(dir + rlen, suffix, slen + 1u);
  s->sum_cache.disk_dir = dir;
  lsp_disk_budget_configure(s);
}

static void lsp_cache_drop_path(LspSession *s, const char *path_key) {
  if (path_key == NULL) {
    return;
  }
  LspModuleEntry **mp = &s->mod_cache.head;
  while (*mp != NULL) {
    LspModuleEntry *e = *mp;
    if (strcmp(e->path_key, path_key) == 0 && e->refs == 0) {
      *mp = e->next;
      s->mod_cache.count--;
      lsp_module_entry_free(e);
    } else {
      mp = &e->next;
    }
  }
  LspSummary **sp = &s->sum_cache.head;
  while (*sp != NULL) {
    LspSummary *e = *sp;
    if (strcmp(e->path_key, path_key) == 0 && e->refs == 0) {
      *sp = e->next;
      s->sum_cache.count--;
      lsp_summary_free(e);
    } else {
      sp = &e->next;
    }
  }
}

static void lsp_cache_invalidate_uri(LspSession *s, const char *uri) {
  char *key = lsp_path_key_for_uri(uri);
  if (key != NULL) {
    lsp_cache_drop_path(s, key);
    free(key);
  }
}

static LspModuleEntry *lsp_module_cache_lookup(LspSession *s,
                                               const char *path_key,
                                               const uint8_t hash[32]) {
  for (LspModuleEntry *e = s->mod_cache.head; e != NULL; e = e->next) {
    if (memcmp(e->hash, hash, 32) == 0 &&
        strcmp(e->path_key, path_key) == 0) {
      return e;
    }
  }
  return NULL;
}

static void lsp_module_cache_evict_if_needed(LspSession *s) {
  while (s->mod_cache.count >= LSP_MODULE_CACHE_MAX) {
    LspModuleEntry *victim = NULL;
    for (LspModuleEntry *e = s->mod_cache.head; e != NULL; e = e->next) {
      if (e->refs != 0) {
        continue;
      }
      if (victim == NULL || e->last_used < victim->last_used) {
        victim = e;
      }
    }
    if (victim == NULL) {
      return;
    }
    LspModuleEntry **pp = &s->mod_cache.head;
    while (*pp != victim) {
      pp = &(*pp)->next;
    }
    *pp = victim->next;
    s->mod_cache.count--;
    s->mod_cache.evictions++;
    lsp_module_entry_free(victim);
  }
}

static LangModule *lsp_parse_cached(LspSession *s, const char *uri,
                                    const char *text, size_t len,
                                    const char *path_hint, int *out_ok) {
  if (out_ok != NULL) {
    *out_ok = 0;
  }
  if (s == NULL) {
    LangDiag diag;
    lang_diag_init(&diag);
    LangModule *mod = NULL;
    int rc = lang_parse_source(uri, text, len, &mod, &diag);
    if (out_ok != NULL) {
      *out_ok = (rc == 0 && mod != NULL);
    }
    return mod;
  }
  char *key = NULL;
  if (path_hint != NULL) {
    key = canonical_path_dup(path_hint);
  } else {
    key = lsp_path_key_for_uri(uri);
  }
  if (key == NULL) {
    return NULL;
  }
  uint8_t hash[32];
  sha256_buf(text != NULL ? text : "", len, hash);
  char hex[65];
  lsp_hash_hex(hash, hex);
  LspModuleEntry *e = lsp_module_cache_lookup(s, key, hash);
  if (e != NULL) {
    e->refs++;
    e->last_used = ++s->mod_cache.clock;
    s->mod_cache.hits++;
    free(key);
    if (out_ok != NULL) {
      *out_ok = e->parse_ok;
    }
    return e->parse_ok ? e->mod : NULL;
  }
  s->mod_cache.misses++;
  LangModule *mod = NULL;
  LangDiag diag;
  lang_diag_init(&diag);
  int cancelled = 0;
  int rc = lang_parse_source_cancellable(uri, text, len, &mod, &diag,
                                         lsp_fmt_cancelled, s, &cancelled);
  if (cancelled) {
    free(key);
    return NULL;
  }
  int ok = (rc == 0 && mod != NULL);
  LspModuleEntry *ne = (LspModuleEntry *)calloc(1u, sizeof(LspModuleEntry));
  if (ne == NULL) {
    free(key);
    lang_module_free(mod);
    return NULL;
  }
  ne->path_key = key;
  memcpy(ne->hash, hash, 32);
  memcpy(ne->hash_hex, hex, sizeof(hex));
  ne->mod = ok ? mod : NULL;
  ne->parse_ok = ok;
  ne->refs = ok ? 1 : 0;
  ne->last_used = ++s->mod_cache.clock;
  if (!ok) {
    lang_module_free(mod);
  }
  lsp_module_cache_evict_if_needed(s);
  ne->next = s->mod_cache.head;
  s->mod_cache.head = ne;
  s->mod_cache.count++;
  if (out_ok != NULL) {
    *out_ok = ok;
  }
  return ok ? mod : NULL;
}

static void lsp_module_release(LspSession *s, LangModule *mod) {
  if (mod == NULL) {
    return;
  }
  if (s != NULL) {
    for (LspModuleEntry *e = s->mod_cache.head; e != NULL; e = e->next) {
      if (e->mod == mod) {
        if (e->refs > 0) {
          e->refs--;
        }
        e->last_used = ++s->mod_cache.clock;
        return;
      }
    }
  }
  lang_module_free(mod);
}

static char *lsp_summary_file_path(LspSession *s, const char *path_key) {
  if (s->sum_cache.disk_dir == NULL) {
    return NULL;
  }
  uint8_t digest[32];
  sha256_buf(path_key, strlen(path_key), digest);
  char hex[65];
  lsp_hash_hex(digest, hex);
  size_t dlen = strlen(s->sum_cache.disk_dir);
  size_t total = dlen + 1u + 64u + 8u + 1u;
  char *out = (char *)malloc(total);
  if (out == NULL) {
    return NULL;
  }
  int n = snprintf(out, total, "%s/%s.summary", s->sum_cache.disk_dir, hex);
  if (n < 0 || (size_t)n >= total) {
    free(out);
    return NULL;
  }
  return out;
}

static int lsp_mkdir_p(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return -1;
  }
  size_t len = strlen(path);
  char *tmp = dup_bytes(path, len);
  if (tmp == NULL) {
    return -1;
  }
  for (size_t i = 1; i <= len; i++) {
    if (tmp[i] == '/' || tmp[i] == '\0') {
      char saved = tmp[i];
      tmp[i] = '\0';
      int rc = mkdir(tmp, 0700);
      if (rc != 0 && errno != EEXIST) {
        int err = errno;
        tmp[i] = saved;
        free(tmp);
        errno = err;
        return -1;
      }
      tmp[i] = saved;
    }
  }
  free(tmp);
  return 0;
}

#define LSP_QE_KIND_SUMMARY 1u
#define LSP_QE_VERSION 1u

static uint64_t lsp_load_le64(const unsigned char b[8]) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 8u; i++) {
    v |= ((uint64_t)b[i]) << (i * 8u);
  }
  return v;
}

static uint32_t lsp_load_le32(const unsigned char b[4]) {
  uint32_t v = 0;
  for (unsigned i = 0; i < 4u; i++) {
    v |= ((uint32_t)b[i]) << (i * 8u);
  }
  return v;
}

static uint64_t lsp_summary_node_key(const char *path_key) {
  Sha256 sha;
  unsigned char digest[32];
  static const char tag[] = "LSP-QKEY-SUMMARY-v1\n";
  sha256_init(&sha);
  sha256_update(&sha, tag, sizeof(tag) - 1u);
  sha256_update(&sha, path_key, strlen(path_key));
  sha256_final(&sha, digest);
  uint64_t v = qe_mix(lsp_load_le64(digest));
  return v != 0 ? v : 1u;
}

static uint32_t lsp_summary_input_tag(const char *path_key) {
  Sha256 sha;
  unsigned char digest[32];
  static const char tag[] = "LSP-QTAG-SUMMARY-v1\n";
  sha256_init(&sha);
  sha256_update(&sha, tag, sizeof(tag) - 1u);
  sha256_update(&sha, path_key, strlen(path_key));
  sha256_final(&sha, digest);
  uint32_t v = lsp_load_le32(digest) | 1u;
  return v;
}

static uint64_t lsp_summary_input_version(const char *path_key,
                                          const uint8_t source_hash[32]) {
  Sha256 sha;
  unsigned char digest[32];
  static const char tag[] = "LSP-QIN-SUMMARY-v1\n";
  sha256_init(&sha);
  sha256_update(&sha, tag, sizeof(tag) - 1u);
  unsigned char ver[4] = {(unsigned char)(LSP_QE_VERSION & 0xffu),
                          (unsigned char)((LSP_QE_VERSION >> 8) & 0xffu),
                          (unsigned char)((LSP_QE_VERSION >> 16) & 0xffu),
                          (unsigned char)((LSP_QE_VERSION >> 24) & 0xffu)};
  sha256_update(&sha, ver, sizeof(ver));
  sha256_update(&sha, path_key, strlen(path_key));
  sha256_update(&sha, (const unsigned char *)"\n", 1u);
  sha256_update(&sha, source_hash, 32u);
  sha256_final(&sha, digest);
  uint64_t v = qe_mix(lsp_load_le64(digest));
  return v != 0 ? v : 1u;
}

static uint64_t lsp_summary_output_hash(const LspSummary *sum) {
  Sha256 sha;
  unsigned char digest[32];
  static const char tag[] = "LSP-QOUT-SUMMARY-v1\n";
  sha256_init(&sha);
  sha256_update(&sha, tag, sizeof(tag) - 1u);
  sha256_update(&sha, (const unsigned char *)sum->path_key,
                strlen(sum->path_key));
  unsigned char ok = sum->parse_ok ? 1u : 0u;
  sha256_update(&sha, &ok, 1u);
  sha256_update(&sha, sum->hash, 32u);
  unsigned char bc[4];
  for (unsigned i = 0; i < 4u; i++) {
    bc[i] = (unsigned char)(((uint32_t)sum->n_syms >> (i * 8u)) & 0xffu);
  }
  sha256_update(&sha, bc, 4u);
  for (size_t i = 0; i < sum->n_syms; i++) {
    const LspSummarySym *sp = &sum->syms[i];
    unsigned char kind[4];
    uint32_t kv = (uint32_t)sp->kind;
    for (unsigned k = 0; k < 4u; k++) {
      kind[k] = (unsigned char)((kv >> (k * 8u)) & 0xffu);
    }
    sha256_update(&sha, kind, 4u);
    uint32_t nl = (uint32_t)strlen(sp->name);
    uint32_t sl = (uint32_t)strlen(sp->sig);
    unsigned char lb[4];
    for (unsigned k = 0; k < 4u; k++) {
      lb[k] = (unsigned char)((nl >> (k * 8u)) & 0xffu);
    }
    sha256_update(&sha, lb, 4u);
    sha256_update(&sha, (const unsigned char *)sp->name, nl);
    for (unsigned k = 0; k < 4u; k++) {
      lb[k] = (unsigned char)((sl >> (k * 8u)) & 0xffu);
    }
    sha256_update(&sha, lb, 4u);
    sha256_update(&sha, (const unsigned char *)sp->sig, sl);
    const LangSpan *sps[2] = {&sp->name_span, &sp->item_span};
    for (size_t j = 0; j < 2u; j++) {
      uint32_t vals[6] = {sps[j]->line,         sps[j]->column,
                          sps[j]->end_line,     sps[j]->end_column,
                          sps[j]->offset,       sps[j]->length};
      for (size_t x = 0; x < 6u; x++) {
        unsigned char v[4];
        for (unsigned k = 0; k < 4u; k++) {
          v[k] = (unsigned char)((vals[x] >> (k * 8u)) & 0xffu);
        }
        sha256_update(&sha, v, 4u);
      }
    }
  }
  uint32_t ni = (uint32_t)sum->n_imports;
  for (unsigned k = 0; k < 4u; k++) {
    bc[k] = (unsigned char)((ni >> (k * 8u)) & 0xffu);
  }
  sha256_update(&sha, bc, 4u);
  for (size_t i = 0; i < sum->n_imports; i++) {
    uint32_t cnt = (uint32_t)sum->imports[i].count;
    for (unsigned k = 0; k < 4u; k++) {
      bc[k] = (unsigned char)((cnt >> (k * 8u)) & 0xffu);
    }
    sha256_update(&sha, bc, 4u);
    for (size_t j = 0; j < sum->imports[i].count; j++) {
      const char *part = sum->imports[i].parts[j];
      uint32_t pl = (uint32_t)strlen(part);
      for (unsigned k = 0; k < 4u; k++) {
        bc[k] = (unsigned char)((pl >> (k * 8u)) & 0xffu);
      }
      sha256_update(&sha, bc, 4u);
      sha256_update(&sha, (const unsigned char *)part, pl);
    }
  }
  sha256_final(&sha, digest);
  uint64_t v = qe_mix(lsp_load_le64(digest));
  return v != 0 ? v : 1u;
}

static Qe *lsp_qe_ensure(LspSession *s) {
  if (s == NULL) {
    return NULL;
  }
  if (s->qe != NULL) {
    return s->qe;
  }
  s->qe = qe_new();
  if (s->qe == NULL) {
    return NULL;
  }
  if (s->sum_cache.disk_dir == NULL || s->qe_store_attempted) {
    return s->qe;
  }
  s->qe_store_attempted = 1;
  if (lsp_mkdir_p(s->sum_cache.disk_dir) != 0) {
    s->sum_cache.disk_errors++;
    if (!s->sum_cache.disk_error_logged) {
      fprintf(stderr, "lang-lsp: cache: cannot create directory '%s': %s\n",
              s->sum_cache.disk_dir, strerror(errno));
      s->sum_cache.disk_error_logged = 1;
    }
    return s->qe;
  }
  Store *st = NULL;
  if (store_open(&st, s->sum_cache.disk_dir, 1) != STORE_OK ||
      st == NULL) {
    s->sum_cache.disk_errors++;
    if (!s->sum_cache.disk_error_logged) {
      fprintf(stderr, "lang-lsp: cache: cannot open query store in '%s': %s\n",
              s->sum_cache.disk_dir, strerror(errno));
      s->sum_cache.disk_error_logged = 1;
    }
    return s->qe;
  }
  {
    uint64_t budget = 0;
    int specified = 0;
    char berr[128];
    if (store_env_budget(&budget, &specified, berr, sizeof(berr)) != 0) {
      s->sum_cache.disk_errors++;
      if (!s->sum_cache.disk_error_logged) {
        fprintf(stderr, "lang-lsp: cache: %s\n", berr);
        s->sum_cache.disk_error_logged = 1;
      }
    } else if (specified != 0 && store_set_budget(st, budget) != STORE_OK) {
      s->sum_cache.disk_errors++;
      if (!s->sum_cache.disk_error_logged) {
        fprintf(stderr, "lang-lsp: cache: cannot apply configured store "
                        "cache budget\n");
        s->sum_cache.disk_error_logged = 1;
      }
    }
  }
  if (qe_persist_attach(s->qe, st, "lsp-summary-v1") != 0) {
    store_close(st);
    s->sum_cache.disk_errors++;
    if (!s->sum_cache.disk_error_logged) {
      fprintf(stderr, "lang-lsp: cache: cannot attach query graph store\n");
      s->sum_cache.disk_error_logged = 1;
    }
    return s->qe;
  }
  s->qe_store = st;
  s->source_graph = lang_sgraph_new_borrowed(st, "source-v1");
  s->owns_source_graph = s->source_graph != NULL ? 1 : 0;
  if (s->source_graph != NULL) {
    LangSourceGraphStats ss;
    lang_sgraph_stats(s->source_graph, &ss);
    if (ss.persist_corrupt_index != 0 ||
        ss.persist_corrupt_records != 0) {
      fprintf(stderr,
              "lang-lsp: cache: corrupt query graph (source; "
              "index=%llu records=%llu); removing and recomputing "
              "affected entries\n",
              (unsigned long long)ss.persist_corrupt_index,
              (unsigned long long)ss.persist_corrupt_records);
      s->sum_cache.disk_errors++;
      s->sum_cache.disk_corrupt++;
    } else if (ss.persist_records_stale != 0) {
      fprintf(stderr,
              "lang-lsp: cache: stale query graph entries (source, %llu); "
              "recomputing affected entries\n",
              (unsigned long long)ss.persist_records_stale);
      s->sum_cache.disk_errors++;
    }
  }
  QePersistStats ps;
  memset(&ps, 0, sizeof(ps));
  if (qe_persist_load(s->qe, &ps) < 0) {
    s->sum_cache.disk_errors++;
  }
  if (ps.corrupt_index != 0 || ps.corrupt_records != 0) {
    fprintf(stderr,
            "lang-lsp: cache: corrupt query graph (index=%llu records=%llu); "
            "removing and recomputing affected entries\n",
            (unsigned long long)ps.corrupt_index,
            (unsigned long long)ps.corrupt_records);
    s->sum_cache.disk_errors++;
    s->sum_cache.disk_corrupt++;
  } else if (ps.records_stale != 0) {
    fprintf(stderr,
            "lang-lsp: cache: stale query graph entries (%llu); "
            "recomputing affected entries\n",
            (unsigned long long)ps.records_stale);
    s->sum_cache.disk_errors++;
  }
  return s->qe;
}

static void lsp_source_graph_ensure(LspSession *s) {
  if (s == NULL || s->source_graph != NULL) {
    return;
  }
  if (s->sum_cache.disk_dir == NULL) {
    return;
  }
  (void)lsp_qe_ensure(s);
}

static void lsp_qe_save(LspSession *s) {
  if (s == NULL || s->qe == NULL || s->qe_store == NULL) {
    return;
  }
  QePersistStats ps;
  memset(&ps, 0, sizeof(ps));
  if (qe_persist_save(s->qe, &ps) != 0 || ps.write_errors != 0) {
    s->sum_cache.disk_errors++;
    if (!s->sum_cache.disk_error_logged) {
      fprintf(stderr, "lang-lsp: cache: cannot persist query graph: %s\n",
              strerror(errno));
      s->sum_cache.disk_error_logged = 1;
    }
  }
}

typedef struct DiskSummaryEntry {
  char *path;
  uint64_t size;
  long long mtime_ns;
} DiskSummaryEntry;

static int cmp_disk_summary_entry(const void *a, const void *b) {
  const DiskSummaryEntry *ea = (const DiskSummaryEntry *)a;
  const DiskSummaryEntry *eb = (const DiskSummaryEntry *)b;
  if (ea->mtime_ns < eb->mtime_ns) {
    return -1;
  }
  if (ea->mtime_ns > eb->mtime_ns) {
    return 1;
  }
  return strcmp(ea->path, eb->path);
}

static void lsp_summary_disk_enforce_budget(LspSession *s,
                                            const char *keep_path) {
  uint64_t budget = s->sum_cache.disk_budget;
  if (budget == 0 || s->sum_cache.disk_dir == NULL) {
    return;
  }
  DIR *d = opendir(s->sum_cache.disk_dir);
  if (d == NULL) {
    return;
  }
  DiskSummaryEntry *list = NULL;
  size_t n = 0;
  size_t cap = 0;
  uint64_t total = 0;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    size_t nl = strlen(ent->d_name);
    if (nl <= 8u || strcmp(ent->d_name + nl - 8u, ".summary") != 0) {
      continue;
    }
    size_t plen = strlen(s->sum_cache.disk_dir) + 1u + nl + 1u;
    char *path = (char *)malloc(plen);
    if (path == NULL) {
      break;
    }
    (void)snprintf(path, plen, "%s/%s", s->sum_cache.disk_dir, ent->d_name);
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
      free(path);
      continue;
    }
    if (n == cap) {
      size_t nc = cap == 0 ? 16u : cap * 2u;
      DiskSummaryEntry *grown = (DiskSummaryEntry *)realloc(
          list, nc * sizeof(DiskSummaryEntry));
      if (grown == NULL) {
        free(path);
        break;
      }
      list = grown;
      cap = nc;
    }
    list[n].path = path;
    list[n].size = (uint64_t)st.st_size;
    list[n].mtime_ns = (long long)st.st_mtim.tv_sec * 1000000000LL +
                       (long long)st.st_mtim.tv_nsec;
    total += list[n].size;
    n++;
  }
  closedir(d);
  if (n > 1) {
    qsort(list, n, sizeof(DiskSummaryEntry), cmp_disk_summary_entry);
  }
  for (size_t i = 0; i < n && total > budget; i++) {
    if (keep_path != NULL && strcmp(list[i].path, keep_path) == 0) {
      continue;
    }
    if (unlink(list[i].path) == 0 && total >= list[i].size) {
      total -= list[i].size;
    }
  }
  for (size_t i = 0; i < n; i++) {
    free(list[i].path);
  }
  free(list);
}

static void lsp_summary_write_disk(LspSession *s, const LspSummary *sum) {
  if (s->sum_cache.disk_dir == NULL) {
    return;
  }
  char *file = lsp_summary_file_path(s, sum->path_key);
  if (file == NULL) {
    return;
  }
  StrBuf sb;
  sb_init(&sb);
  static const char magic[8] = {'L', 'S', 'P', 'I', 'D', 'X', '0', '1'};
  if (sb_append(&sb, magic, sizeof(magic)) != 0) {
    goto fail;
  }
  uint32_t path_len = (uint32_t)strlen(sum->path_key);
  uint32_t parse_ok = sum->parse_ok ? 1u : 0u;
  uint32_t n_syms = (uint32_t)sum->n_syms;
  uint32_t n_imports = (uint32_t)sum->n_imports;
  if (sb_append(&sb, (const char *)&path_len, sizeof(path_len)) != 0 ||
      sb_append(&sb, (const char *)&parse_ok, sizeof(parse_ok)) != 0 ||
      sb_append(&sb, sum->path_key, path_len) != 0) {
    goto fail;
  }
  if (sb_append(&sb, (const char *)&n_syms, sizeof(n_syms)) != 0) {
    goto fail;
  }
  for (size_t i = 0; i < sum->n_syms; i++) {
    const LspSummarySym *sp = &sum->syms[i];
    uint32_t kind = (uint32_t)sp->kind;
    uint32_t nlen = (uint32_t)strlen(sp->name);
    uint32_t slen = (uint32_t)strlen(sp->sig);
    uint32_t span[12] = {
        sp->name_span.line,      sp->name_span.column,
        sp->name_span.end_line,  sp->name_span.end_column,
        sp->name_span.offset,    sp->name_span.length,
        sp->item_span.line,      sp->item_span.column,
        sp->item_span.end_line,  sp->item_span.end_column,
        sp->item_span.offset,    sp->item_span.length};
    if (sb_append(&sb, (const char *)&kind, sizeof(kind)) != 0 ||
        sb_append(&sb, (const char *)&nlen, sizeof(nlen)) != 0 ||
        sb_append(&sb, sp->name, nlen) != 0 ||
        sb_append(&sb, (const char *)&slen, sizeof(slen)) != 0 ||
        sb_append(&sb, sp->sig, slen) != 0 ||
        sb_append(&sb, (const char *)span, sizeof(span)) != 0) {
      goto fail;
    }
  }
  if (sb_append(&sb, (const char *)&n_imports, sizeof(n_imports)) != 0) {
    goto fail;
  }
  for (size_t i = 0; i < sum->n_imports; i++) {
    uint32_t count = (uint32_t)sum->imports[i].count;
    if (sb_append(&sb, (const char *)&count, sizeof(count)) != 0) {
      goto fail;
    }
    for (size_t j = 0; j < sum->imports[i].count; j++) {
      const char *part = sum->imports[i].parts[j];
      uint32_t plen = (uint32_t)strlen(part);
      if (sb_append(&sb, (const char *)&plen, sizeof(plen)) != 0 ||
          sb_append(&sb, part, plen) != 0) {
        goto fail;
      }
    }
  }
  if (sb_append(&sb, sum->hash_hex, 64u) != 0) {
    goto fail;
  }
  {
    uint8_t digest[32];
    sha256_buf(sb.data, sb.len, digest);
    if (sb_append(&sb, (const char *)digest, sizeof(digest)) != 0) {
      goto fail;
    }
  }
  if (lsp_mkdir_p(s->sum_cache.disk_dir) != 0) {
    s->sum_cache.disk_errors++;
    if (!s->sum_cache.disk_error_logged) {
      fprintf(stderr, "lang-lsp: cache: cannot create directory '%s': %s\n",
              s->sum_cache.disk_dir, strerror(errno));
      s->sum_cache.disk_error_logged = 1;
    }
    goto fail;
  }
  size_t tlen = strlen(file) + 32u;
  char *tmp = (char *)malloc(tlen);
  if (tmp == NULL) {
    goto fail;
  }
  snprintf(tmp, tlen, "%s.tmp.%ld", file, (long)getpid());
  FILE *f = fopen(tmp, "wb");
  if (f == NULL) {
    goto fail_tmp;
  }
  int ok = 1;
  if (sb.len > 0 && fwrite(sb.data, 1u, sb.len, f) != sb.len) {
    ok = 0;
  }
  if (ok && fflush(f) != 0) {
    ok = 0;
  }
  if (ok && fsync(fileno(f)) != 0) {
    ok = 0;
  }
  if (fclose(f) != 0) {
    ok = 0;
  }
  if (!ok || rename(tmp, file) != 0) {
    unlink(tmp);
    free(tmp);
    goto fail;
  }
  free(tmp);
  s->sum_cache.disk_writes++;
  lsp_summary_disk_enforce_budget(s, file);
  free(file);
  sb_free(&sb);
  return;
fail_tmp:
  unlink(tmp);
  free(tmp);
fail:
  s->sum_cache.disk_errors++;
  if (!s->sum_cache.disk_error_logged) {
    fprintf(stderr, "lang-lsp: cache: cannot write summary: %s\n",
            strerror(errno));
    s->sum_cache.disk_error_logged = 1;
  }
  sb_free(&sb);
  free(file);
}

typedef struct LspCacheReader {
  const unsigned char *data;
  size_t len;
  size_t pos;
} LspCacheReader;

static int lsp_rd_u32(LspCacheReader *r, uint32_t *out) {
  if (r->pos > r->len || r->len - r->pos < 4u) {
    return -1;
  }
  memcpy(out, r->data + r->pos, 4u);
  r->pos += 4u;
  return 0;
}

static int lsp_rd_bytes(LspCacheReader *r, size_t n,
                        const unsigned char **out) {
  if (r->pos > r->len || r->len - r->pos < n) {
    return -1;
  }
  *out = r->data + r->pos;
  r->pos += n;
  return 0;
}

static char *lsp_rd_str(LspCacheReader *r) {
  uint32_t n = 0;
  const unsigned char *p = NULL;
  if (lsp_rd_u32(r, &n) != 0 || lsp_rd_bytes(r, n, &p) != 0) {
    return NULL;
  }
  if (memchr(p, '\0', n) != NULL) {
    return NULL;
  }
  char *out = (char *)malloc((size_t)n + 1u);
  if (out == NULL) {
    return NULL;
  }
  if (n > 0) {
    memcpy(out, p, n);
  }
  out[n] = '\0';
  return out;
}

static int lsp_rd_span(LspCacheReader *r, LangSpan *sp) {
  uint32_t v[6];
  for (size_t i = 0; i < 6u; i++) {
    if (lsp_rd_u32(r, &v[i]) != 0) {
      return -1;
    }
  }
  sp->line = v[0];
  sp->column = v[1];
  sp->end_line = v[2];
  sp->end_column = v[3];
  sp->offset = v[4];
  sp->length = v[5];
  return 0;
}

/* Returns 1 when a valid summary was read, 0 on missing/stale/I/O, and -1 on
 * corruption (logged loudly and the corrupt file removed for recovery). */
static int lsp_summary_read_disk(LspSession *s, const char *path_key,
                                 const uint8_t hash[32], LspSummary **out) {
  *out = NULL;
  if (s->sum_cache.disk_dir == NULL) {
    return 0;
  }
  char *file = lsp_summary_file_path(s, path_key);
  if (file == NULL) {
    return 0;
  }
  FILE *f = fopen(file, "rb");
  if (f == NULL) {
    if (errno != ENOENT) {
      s->sum_cache.disk_errors++;
      if (!s->sum_cache.disk_error_logged) {
        fprintf(stderr, "lang-lsp: cache: cannot read '%s': %s\n", file,
                strerror(errno));
        s->sum_cache.disk_error_logged = 1;
      }
    }
    free(file);
    return 0;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    free(file);
    return 0;
  }
  long sz = ftell(f);
  if (sz < 0 || (unsigned long long)sz > LSP_CACHE_FILE_MAX) {
    fclose(f);
    free(file);
    return 0;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    free(file);
    return 0;
  }
  size_t len = (size_t)sz;
  unsigned char *buf = (unsigned char *)malloc(len > 0 ? len : 1u);
  if (buf == NULL) {
    fclose(f);
    free(file);
    return 0;
  }
  if (len > 0 && fread(buf, 1u, len, f) != len) {
    free(buf);
    fclose(f);
    free(file);
    return 0;
  }
  fclose(f);
  int corrupt = 0;
  LspSummary *sum = NULL;
  if (len < 8u + 8u + 32u) {
    corrupt = 1;
  } else {
    uint8_t digest[32];
    sha256_buf(buf, len - 32u, digest);
    if (memcmp(digest, buf + len - 32u, 32u) != 0) {
      corrupt = 1;
    }
  }
  if (!corrupt) {
    LspCacheReader r = {buf, len - 32u, 0};
    const unsigned char *magic = NULL;
    if (lsp_rd_bytes(&r, 8u, &magic) != 0 ||
        memcmp(magic, "LSPIDX01", 8u) != 0) {
      corrupt = 1;
    } else {
      uint32_t parse_ok = 0;
      uint32_t path_len = 0;
      const unsigned char *path_bytes = NULL;
      if (lsp_rd_u32(&r, &path_len) != 0 ||
          lsp_rd_u32(&r, &parse_ok) != 0 || parse_ok > 1u ||
          lsp_rd_bytes(&r, path_len, &path_bytes) != 0 ||
          memchr(path_bytes, '\0', path_len) != NULL) {
        corrupt = 1;
      } else {
        char *path = (char *)malloc((size_t)path_len + 1u);
        if (path == NULL) {
          free(buf);
          free(file);
          return 0;
        }
        if (path_len > 0) {
          memcpy(path, path_bytes, path_len);
        }
        path[path_len] = '\0';
        if (strcmp(path, path_key) != 0) {
          free(path);
          corrupt = 1;
        } else {
          sum = (LspSummary *)calloc(1u, sizeof(LspSummary));
          if (sum == NULL) {
            free(path);
            free(buf);
            free(file);
            return 0;
          }
          sum->path_key = path;
          sum->parse_ok = (int)parse_ok;
          uint32_t n_syms = 0;
          if (lsp_rd_u32(&r, &n_syms) != 0) {
            corrupt = 1;
          } else if ((size_t)n_syms > (r.len - r.pos) / 4u) {
            corrupt = 1;
          } else {
            sum->syms = n_syms > 0
                            ? (LspSummarySym *)calloc(n_syms,
                                                      sizeof(LspSummarySym))
                            : NULL;
            if (n_syms > 0 && sum->syms == NULL) {
              lsp_summary_free(sum);
              sum = NULL;
            }
            for (size_t i = 0; i < n_syms && !corrupt && sum != NULL; i++) {
              LspSummarySym *sp = &sum->syms[i];
              uint32_t kind = 0;
              if (lsp_rd_u32(&r, &kind) != 0 ||
                  kind > (uint32_t)LANG_ITEM_TEST) {
                corrupt = 1;
                break;
              }
              sp->kind = (LangItemKind)kind;
              sp->name = lsp_rd_str(&r);
              sp->sig = lsp_rd_str(&r);
              if (sp->name == NULL || sp->sig == NULL ||
                  lsp_rd_span(&r, &sp->name_span) != 0 ||
                  lsp_rd_span(&r, &sp->item_span) != 0) {
                corrupt = 1;
                break;
              }
              sum->n_syms = i + 1u;
            }
            if (!corrupt && sum != NULL) {
              uint32_t n_imports = 0;
              if (lsp_rd_u32(&r, &n_imports) != 0 ||
                  (size_t)n_imports > (r.len - r.pos)) {
                corrupt = 1;
              } else if (n_imports > 0) {
                sum->imports = (LspSummaryImport *)calloc(
                    n_imports, sizeof(LspSummaryImport));
                if (sum->imports == NULL) {
                  lsp_summary_free(sum);
                  sum = NULL;
                }
                for (size_t i = 0; i < n_imports && !corrupt && sum != NULL;
                     i++) {
                  uint32_t count = 0;
                  if (lsp_rd_u32(&r, &count) != 0 ||
                      (size_t)count > (r.len - r.pos)) {
                    corrupt = 1;
                    break;
                  }
                  if (count > 0) {
                    sum->imports[i].parts =
                        (char **)calloc(count, sizeof(char *));
                    if (sum->imports[i].parts == NULL) {
                      lsp_summary_free(sum);
                      sum = NULL;
                      break;
                    }
                  }
                  sum->imports[i].count = count;
                  sum->n_imports = i + 1u;
                  for (size_t j = 0; j < count; j++) {
                    char *part = lsp_rd_str(&r);
                    if (part == NULL) {
                      corrupt = 1;
                      break;
                    }
                    sum->imports[i].parts[j] = part;
                  }
                }
              }
            }
            if (!corrupt && sum != NULL) {
              const unsigned char *hex = NULL;
              if (lsp_rd_bytes(&r, 64u, &hex) != 0 ||
                  lsp_parse_hex((const char *)hex, 64u, sum->hash, 32u) != 0 ||
                  memchr(hex, '\0', 64u) != NULL || r.pos != r.len) {
                corrupt = 1;
              } else {
                memcpy(sum->hash_hex, hex, 64u);
                sum->hash_hex[64] = '\0';
              }
            }
          }
        }
      }
    }
  }
  free(buf);
  if (corrupt) {
    if (sum != NULL) {
      lsp_summary_free(sum);
    }
    s->sum_cache.disk_corrupt++;
    fprintf(stderr,
            "lang-lsp: cache: corrupt summary '%s' (checksum/format/schema); "
            "removing and recomputing\n",
            file);
    unlink(file);
    s->sum_cache.disk_errors++;
    free(file);
    return -1;
  }
  free(file);
  if (sum == NULL) {
    return 0;
  }
  if (memcmp(sum->hash, hash, 32) != 0) {
    lsp_summary_free(sum);
    return 0;
  }
  *out = sum;
  return 1;
}

static void lsp_summary_cache_evict_if_needed(LspSession *s) {
  while (s->sum_cache.count >= LSP_SUMMARY_CACHE_MAX) {
    LspSummary *victim = NULL;
    LspSummary **vlink = NULL;
    LspSummary **pp = &s->sum_cache.head;
    while (*pp != NULL) {
      LspSummary *e = *pp;
      if (e->refs == 0 &&
          (victim == NULL || e->last_used < victim->last_used)) {
        victim = e;
        vlink = pp;
      }
      pp = &e->next;
    }
    if (victim == NULL || vlink == NULL) {
      return;
    }
    *vlink = victim->next;
    s->sum_cache.count--;
    s->sum_cache.evictions++;
    lsp_summary_free(victim);
  }
}

static int lsp_summary_append_symbol(LspSummary *sum, const LangItem *it) {
  if (it == NULL || it->name == NULL) {
    return 0;
  }
  StrBuf sig;
  sb_init(&sig);
  if (format_item_signature(&sig, it) != 0) {
    sb_free(&sig);
    return -1;
  }
  LspSummarySym *grown = (LspSummarySym *)realloc(
      sum->syms, (sum->n_syms + 1u) * sizeof(LspSummarySym));
  if (grown == NULL) {
    sb_free(&sig);
    return -1;
  }
  sum->syms = grown;
  LspSummarySym *sp = &sum->syms[sum->n_syms];
  memset(sp, 0, sizeof(*sp));
  sp->name = dup_bytes(it->name, strlen(it->name));
  sp->sig = sb_take(&sig);
  sp->name_span = it->name_span;
  sp->item_span = it->span;
  sp->kind = it->kind;
  if (sp->name == NULL || sp->sig == NULL) {
    free(sp->name);
    free(sp->sig);
    return -1;
  }
  sum->n_syms++;
  return 0;
}

static LspSummary *lsp_summary_build(LspSession *s, const char *uri,
                                     const char *text, size_t len,
                                     const char *path_key,
                                     const uint8_t hash[32],
                                     const char hash_hex[65]) {
  LspSummary *sum = (LspSummary *)calloc(1u, sizeof(LspSummary));
  if (sum == NULL) {
    return NULL;
  }
  sum->path_key = dup_bytes(path_key, strlen(path_key));
  if (sum->path_key == NULL) {
    lsp_summary_free(sum);
    return NULL;
  }
  memcpy(sum->hash, hash, 32);
  memcpy(sum->hash_hex, hash_hex, 65);
  int parse_ok = 0;
  LangModule *mod = lsp_parse_cached(s, uri, text, len, path_key, &parse_ok);
  sum->parse_ok = parse_ok && mod != NULL;
  if (sum->parse_ok) {
    for (size_t i = 0; i < mod->n_items; i++) {
      if (lsp_cancelled(s) ||
          lsp_summary_append_symbol(sum, mod->items[i]) != 0) {
        lsp_module_release(s, mod);
        lsp_summary_free(sum);
        return NULL;
      }
    }
    for (size_t i = 0; i < mod->n_imports; i++) {
      if (lsp_cancelled(s)) {
        lsp_module_release(s, mod);
        lsp_summary_free(sum);
        return NULL;
      }
      const LangNamePath *np = &mod->imports[i].path;
      LspSummaryImport *grown = (LspSummaryImport *)realloc(
          sum->imports, (sum->n_imports + 1u) * sizeof(LspSummaryImport));
      if (grown == NULL) {
        lsp_module_release(s, mod);
        lsp_summary_free(sum);
        return NULL;
      }
      sum->imports = grown;
      LspSummaryImport *imp = &sum->imports[sum->n_imports];
      memset(imp, 0, sizeof(*imp));
      if (np->count > 0) {
        imp->parts = (char **)calloc(np->count, sizeof(char *));
        if (imp->parts == NULL) {
          lsp_module_release(s, mod);
          lsp_summary_free(sum);
          return NULL;
        }
        for (size_t j = 0; j < np->count; j++) {
          imp->parts[j] = dup_bytes(np->parts[j], strlen(np->parts[j]));
          if (imp->parts[j] == NULL) {
            imp->count = j;
            lsp_module_release(s, mod);
            lsp_summary_free(sum);
            return NULL;
          }
        }
        imp->count = np->count;
      }
      sum->n_imports++;
    }
  }
  lsp_module_release(s, mod);
  return sum;
}

typedef struct LspSummaryQueryArgs {
  LspSession *s;
  const char *uri;
  const char *text;
  size_t len;
  const char *path_key;
  const uint8_t *hash;
  const char *hash_hex;
  LspSummary *built;
} LspSummaryQueryArgs;

static uint64_t lsp_summary_query_fn(Qe *q, void *ud) {
  LspSummaryQueryArgs *a = (LspSummaryQueryArgs *)ud;
  LspSummary *sum = lsp_summary_build(a->s, a->uri, a->text, a->len,
                                      a->path_key, a->hash, a->hash_hex);
  if (sum == NULL) {
    qe_fail_current(q);
    return 0;
  }
  a->built = sum;
  return lsp_summary_output_hash(sum);
}

static LspSummary *lsp_summary_cache_add(LspSession *s, LspSummary *sum,
                                         int disk_hit) {
  sum->refs = 1;
  sum->last_used = ++s->sum_cache.clock;
  lsp_summary_cache_evict_if_needed(s);
  sum->next = s->sum_cache.head;
  s->sum_cache.head = sum;
  s->sum_cache.count++;
  if (disk_hit) {
    s->sum_cache.disk_hits++;
  }
  return sum;
}

static LspSummary *lsp_summary_acquire(LspSession *s, const char *uri,
                                       const char *text, size_t len,
                                       const char *path_key) {
  if (s == NULL || path_key == NULL) {
    return NULL;
  }
  uint8_t hash[32];
  sha256_buf(text != NULL ? text : "", len, hash);
  char hex[65];
  lsp_hash_hex(hash, hex);
  for (LspSummary *e = s->sum_cache.head; e != NULL; e = e->next) {
    if (memcmp(e->hash, hash, 32) == 0 &&
        strcmp(e->path_key, path_key) == 0) {
      e->refs++;
      e->last_used = ++s->sum_cache.clock;
      s->sum_cache.hits++;
      return e;
    }
  }
  s->sum_cache.misses++;
  LspSummary *disk = NULL;
  int dr = lsp_summary_read_disk(s, path_key, hash, &disk);
  if (dr == 0) {
    s->sum_cache.disk_misses++;
  }
  Qe *qe = lsp_qe_ensure(s);
  if (qe != NULL) {
    uint64_t key = lsp_summary_node_key(path_key);
    uint32_t tag = lsp_summary_input_tag(path_key);
    uint64_t ver = lsp_summary_input_version(path_key, hash);
    qe_set_input(qe, tag, ver);
    LspSummaryQueryArgs args;
    memset(&args, 0, sizeof(args));
    args.s = s;
    args.uri = uri;
    args.text = text;
    args.len = len;
    args.path_key = path_key;
    args.hash = hash;
    args.hash_hex = hex;
    if (dr != 1) {
      qe_invalidate(qe, key);
    }
    uint64_t qh = qe_get_meta(qe, key, LSP_QE_KIND_SUMMARY, LSP_QE_VERSION,
                              lsp_summary_query_fn, &args);
    if (args.built == NULL) {
      if (qh == 0) {
        lsp_summary_free(disk);
        return NULL;
      }
      if (dr == 1 && disk != NULL && lsp_summary_output_hash(disk) == qh) {
        LspSummary *sum = disk;
        disk = NULL;
        return lsp_summary_cache_add(s, sum, 1);
      }
      if (disk != NULL) {
        char *file = lsp_summary_file_path(s, path_key);
        if (file != NULL) {
          (void)unlink(file);
          free(file);
        }
        lsp_summary_free(disk);
        disk = NULL;
        s->sum_cache.disk_corrupt++;
        fprintf(stderr,
                "lang-lsp: cache: stale summary for '%s' (payload disagrees "
                "with query graph); removing and recomputing\n",
                path_key);
      }
      qe_invalidate(qe, key);
      memset(&args, 0, sizeof(args));
      args.s = s;
      args.uri = uri;
      args.text = text;
      args.len = len;
      args.path_key = path_key;
      args.hash = hash;
      args.hash_hex = hex;
      qh = qe_get_meta(qe, key, LSP_QE_KIND_SUMMARY, LSP_QE_VERSION,
                       lsp_summary_query_fn, &args);
      if (args.built == NULL) {
        lsp_summary_free(disk);
        return NULL;
      }
    }
    LspSummary *sum = args.built;
    args.built = NULL;
    lsp_summary_free(disk);
    if (sum == NULL) {
      return NULL;
    }
    if (dr == 1) {
      s->sum_cache.disk_misses++;
    }
    lsp_summary_write_disk(s, sum);
    lsp_qe_save(s);
    return lsp_summary_cache_add(s, sum, 0);
  }
  if (dr == 1 && disk != NULL) {
    return lsp_summary_cache_add(s, disk, 1);
  }
  lsp_summary_free(disk);
  LspSummary *sum = lsp_summary_build(s, uri, text, len, path_key, hash, hex);
  if (sum == NULL) {
    return NULL;
  }
  lsp_summary_write_disk(s, sum);
  return lsp_summary_cache_add(s, sum, 0);
}

static void lsp_summary_release(LspSession *s, LspSummary *sum) {
  if (sum == NULL) {
    return;
  }
  if (sum->refs > 0) {
    sum->refs--;
  }
  if (s != NULL) {
    sum->last_used = ++s->sum_cache.clock;
  }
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

static int read_index_file(LspSession *s, const char *path, char **out,
                           size_t *out_len) {
  *out = NULL;
  *out_len = 0;
  if (s != NULL && s->source_graph != NULL) {
    int rr = lang_sgraph_read(s->source_graph, path, out, out_len);
    if (rr == 0) {
      if (*out_len > LSP_INDEX_MAX_FILE) {
        free(*out);
        *out = NULL;
        *out_len = 0;
        return -1;
      }
      return 0;
    }
    if (rr == -2) {
      return -1;
    }
    return -1;
  }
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
                                      const char *const *all_parts,
                                      size_t all_n) {
  if (all_parts == NULL || all_n == 0) {
    return NULL;
  }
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

static int index_add_summary_symbol(WorkspaceIndex *idx,
                                    const LspSummarySym *in,
                                    const char *uri, const char *text,
                                    size_t len) {
  if (in == NULL || in->name == NULL) {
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
  char *name = dup_bytes(in->name, strlen(in->name));
  char *sig = dup_bytes(in->sig, strlen(in->sig));
  char *u = dup_bytes(uri, strlen(uri));
  if (name == NULL || sig == NULL || u == NULL) {
    free(name);
    free(sig);
    free(u);
    return -1;
  }
  IndexSymbol *sym = &idx->syms[idx->n_syms++];
  memset(sym, 0, sizeof(*sym));
  sym->name = name;
  sym->sig = sig;
  sym->uri = u;
  sym->text = text;
  sym->text_len = len;
  sym->name_span = in->name_span;
  sym->item_span = in->item_span;
  sym->kind = in->kind;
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
  if (lsp_cancelled(s)) {
    return -1;
  }
  lsp_source_graph_ensure(s);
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
  LspSummary *sum = lsp_summary_acquire(s, uri, text, len, key);
  if (sum == NULL) {
    free(path);
    return -1;
  }
  int rc = 0;
  if (sum->parse_ok) {
    const char *stored_text = NULL;
    if (index_add_file(idx, uri, text, len, &stored_text) != 0) {
      lsp_summary_release(s, sum);
      free(path);
      return -1;
    }
    for (size_t i = 0; i < sum->n_syms; i++) {
      if (lsp_cancelled(s) ||
          index_add_summary_symbol(idx, &sum->syms[i], uri, stored_text,
                                   len) != 0) {
        rc = -1;
        break;
      }
    }
    for (size_t i = 0; rc == 0 && i < sum->n_imports; i++) {
      if (lsp_cancelled(s)) {
        rc = -1;
        break;
      }
      char *resolved = resolve_import_for_index(
          path, s->workspace_root, (const char *const *)sum->imports[i].parts,
          sum->imports[i].count);
      if (resolved == NULL) {
        continue;
      }
      LspDoc *open_doc = session_find_doc_by_path(s, resolved);
      if (open_doc != NULL) {
        rc = index_add_buffer(s, idx, open_doc->uri, open_doc->text,
                              open_doc->len, resolved, depth + 1u);
      } else {
        char *buf = NULL;
        size_t blen = 0;
        if (read_index_file(s, resolved, &buf, &blen) == 0) {
          char *iuri = path_to_uri(resolved);
          if (iuri != NULL) {
            rc = index_add_buffer(s, idx, iuri, buf, blen, resolved,
                                  depth + 1u);
            free(iuri);
          }
          free(buf);
        }
      }
      free(resolved);
    }
  }
  lsp_summary_release(s, sum);
  free(path);
  return rc;
}

static int workspace_index_build(LspSession *s, WorkspaceIndex *idx) {
  workspace_index_init(idx);
  for (size_t i = 0; i < s->n_docs; i++) {
    if (lsp_cancelled(s)) {
      workspace_index_free(idx);
      return -1;
    }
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

/* ---- semantic token legend ------------------------------------------- */

/* Index values used in the semantic token data; the order must match
 * LANG_LSP_TOKEN_TYPES_JSON below. */
typedef enum LangLspTokenType {
  LSP_TOKEN_TYPE = 0,
  LSP_TOKEN_ENUM,
  LSP_TOKEN_INTERFACE,
  LSP_TOKEN_STRUCT,
  LSP_TOKEN_TYPE_PARAMETER,
  LSP_TOKEN_PARAMETER,
  LSP_TOKEN_VARIABLE,
  LSP_TOKEN_PROPERTY,
  LSP_TOKEN_ENUM_MEMBER,
  LSP_TOKEN_FUNCTION,
  LSP_TOKEN_KEYWORD,
  LSP_TOKEN_COMMENT,
  LSP_TOKEN_STRING,
  LSP_TOKEN_NUMBER,
  LSP_TOKEN_OPERATOR,
  LSP_TOKEN_NAMESPACE
} LangLspTokenType;

#define LANG_LSP_TOKEN_TYPES_JSON                                             \
  "\"type\",\"enum\",\"interface\",\"struct\",\"typeParameter\","             \
  "\"parameter\",\"variable\",\"property\",\"enumMember\",\"function\","      \
  "\"keyword\",\"comment\",\"string\",\"number\",\"operator\",\"namespace\""

#define LANG_LSP_TOKEN_MODIFIERS_JSON "\"declaration\",\"readonly\""

#define LSP_TOKEN_MOD_DECLARATION 1
#define LSP_TOKEN_MOD_READONLY 2

static int trace_level_from_cstr(const char *v) {
  if (v == NULL) {
    return -1;
  }
  if (strcmp(v, "off") == 0) {
    return 0;
  }
  if (strcmp(v, "messages") == 0) {
    return 1;
  }
  if (strcmp(v, "verbose") == 0) {
    return 2;
  }
  return -1;
}

static int handle_initialize(LspSession *s, const JsonValue *params,
                             MsgList *out, const JsonValue *id) {
  const char *trace = json_as_cstr(json_get(params, "trace"), NULL);
  int trace_level = trace_level_from_cstr(trace);
  if (trace_level >= 0) {
    s->trace_level = trace_level;
  }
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
  lsp_cache_configure(s);
  static const char kCaps[] =
      "{\"capabilities\":{\"textDocumentSync\":2,"
      "\"hoverProvider\":true,"
      "\"definitionProvider\":true,"
      "\"referencesProvider\":true,"
      "\"renameProvider\":{\"prepareProvider\":true},"
      "\"documentSymbolProvider\":true,"
      "\"workspaceSymbolProvider\":true,"
      "\"documentFormattingProvider\":true,"
      "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
      "\"codeActionProvider\":{\"codeActionKinds\":[\"quickfix\","
      "\"source.formatDocument\"]},"
      "\"semanticTokensProvider\":{\"legend\":{\"tokenTypes\":["
      LANG_LSP_TOKEN_TYPES_JSON
      "],\"tokenModifiers\":[" LANG_LSP_TOKEN_MODIFIERS_JSON
      "]},\"full\":{\"delta\":true},\"range\":true},"
      "\"completionProvider\":{\"resolveProvider\":true}},"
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
  lsp_cache_invalidate_uri(s, uri);
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return -1;
  }
  doc_sem_cache_clear(doc);
  if (s->async_mode && s->runtime != NULL) {
    runtime_cancel_doc_diags(s->runtime, uri);
    if (runtime_schedule_diag(s, doc) != 0) {
      return -1;
    }
  } else if (publish_diagnostics(s, doc, out) != 0) {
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
  lsp_cache_invalidate_uri(s, uri);
  doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return -1;
  }
  if (s->async_mode && s->runtime != NULL) {
    runtime_cancel_doc_diags(s->runtime, uri);
    if (runtime_schedule_diag(s, doc) != 0) {
      return -1;
    }
  } else if (publish_diagnostics(s, doc, out) != 0) {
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
  if (s->async_mode && s->runtime != NULL) {
    runtime_cancel_doc_diags(s->runtime, uri);
  }
  session_remove_doc(s, uri);
  lsp_cache_invalidate_uri(s, uri);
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

/* Parse a required `range` object from params. Positions must be non-negative
 * integers and the range must not be reversed. */
static int get_range_params(const JsonValue *params, long long *sl,
                            long long *sc, long long *el, long long *ec) {
  JsonValue *range = json_get(params, "range");
  if (range == NULL || range->type != JSON_OBJECT) {
    return -1;
  }
  JsonValue *start = json_get(range, "start");
  JsonValue *end = json_get(range, "end");
  long long slv = 0, scv = 0, elv = 0, ecv = 0;
  if (start == NULL || start->type != JSON_OBJECT || end == NULL ||
      end->type != JSON_OBJECT ||
      !json_as_int(json_get(start, "line"), &slv) ||
      !json_as_int(json_get(start, "character"), &scv) ||
      !json_as_int(json_get(end, "line"), &elv) ||
      !json_as_int(json_get(end, "character"), &ecv) || slv < 0 || scv < 0 ||
      elv < 0 || ecv < 0 || elv < slv || (elv == slv && ecv < scv)) {
    return -1;
  }
  *sl = slv;
  *sc = scv;
  *el = elv;
  *ec = ecv;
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
  if (lsp_cancelled(s)) {
    return -1;
  }
  size_t start = 0;
  size_t end = 0;
  if (!find_ident_at(doc->text, doc->len, line, character, &start, &end)) {
    return push_result_null(out, id);
  }
  const char *name = doc->text + start;
  size_t name_len = end - start;

  int parse_ok = 0;
  LangModule *mod = parse_doc(s, doc, &parse_ok);
  LangItem *item = parse_ok ? find_item_named(mod, name, name_len) : NULL;
  WorkspaceIndex widx;
  int have_index = 0;
  const IndexSymbol *sym = NULL;
  if (item == NULL) {
    if (workspace_index_build(s, &widx) != 0) {
      lsp_module_release(s, mod);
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
      lsp_module_release(s, mod);
      return -1;
    }
  } else if (sym != NULL) {
    if (sb_puts(&sig, sym->sig) != 0) {
      sb_free(&sig);
      if (have_index) {
        workspace_index_free(&widx);
      }
      lsp_module_release(s, mod);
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
      lsp_module_release(s, mod);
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
  lsp_module_release(s, mod);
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
  if (lsp_cancelled(s)) {
    return -1;
  }
  size_t start = 0;
  size_t end = 0;
  if (!find_ident_at(doc->text, doc->len, line, character, &start, &end)) {
    return push_result_null(out, id);
  }
  int parse_ok = 0;
  LangModule *mod = parse_doc(s, doc, &parse_ok);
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
    lsp_module_release(s, mod);
    if (!ok) {
      sb_free(&sb);
      return -1;
    }
    return msglist_push(out, sb_take(&sb));
  }
  lsp_module_release(s, mod);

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

/* ---- signature help --------------------------------------------------- */

typedef struct SigCallFinder {
  const char *src;
  size_t len;
  size_t cursor;
  const LangExpr *best;
} SigCallFinder;

static void sig_visit_expr(SigCallFinder *f, const LangExpr *e);
static void sig_visit_block(SigCallFinder *f, const LangBlock *blk);
static void sig_visit_stmt(SigCallFinder *f, const LangStmt *st);
static void sig_visit_item(SigCallFinder *f, const LangItem *it);

static void sig_consider_call(SigCallFinder *f, const LangExpr *e) {
  if (e == NULL || e->kind != LANG_EXPR_CALL || e->as.call.callee == NULL) {
    return;
  }
  size_t start = (size_t)e->span.offset;
  size_t end = start + (size_t)e->span.length;
  if (start > f->len || end > f->len || start >= end) {
    return;
  }
  if (f->cursor < start || f->cursor >= end) {
    return;
  }
  const LangExpr *callee = e->as.call.callee;
  size_t callee_end = (size_t)callee->span.offset + (size_t)callee->span.length;
  if (callee_end > end) {
    return;
  }
  size_t paren = callee_end;
  while (paren < end && f->src[paren] != '(') {
    paren++;
  }
  if (paren >= end || f->cursor <= paren) {
    return;
  }
  if (f->best != NULL) {
    size_t best_start = (size_t)f->best->span.offset;
    size_t best_len = (size_t)f->best->span.length;
    size_t len = end - start;
    if (len > best_len || (len == best_len && start <= best_start)) {
      return;
    }
  }
  f->best = e;
}

static void sig_visit_expr(SigCallFinder *f, const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  if (e->kind == LANG_EXPR_CALL) {
    sig_consider_call(f, e);
    sig_visit_expr(f, e->as.call.callee);
    for (size_t i = 0; i < e->as.call.n_args; i++) {
      sig_visit_expr(f, e->as.call.args[i]);
    }
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
    case LANG_EXPR_PATH:
      return;
    case LANG_EXPR_UNARY:
      sig_visit_expr(f, e->as.unary.operand);
      return;
    case LANG_EXPR_BINARY:
      sig_visit_expr(f, e->as.binary.lhs);
      sig_visit_expr(f, e->as.binary.rhs);
      return;
    case LANG_EXPR_ASSIGN:
      sig_visit_expr(f, e->as.assign.target);
      sig_visit_expr(f, e->as.assign.value);
      return;
    case LANG_EXPR_CALL:
      return;
    case LANG_EXPR_INDEX:
      sig_visit_expr(f, e->as.index.base);
      sig_visit_expr(f, e->as.index.index);
      return;
    case LANG_EXPR_FIELD:
      sig_visit_expr(f, e->as.field.base);
      return;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        sig_visit_expr(f, e->as.array.elems[i]);
      }
      return;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        sig_visit_expr(f, e->as.tuple.elems[i]);
      }
      return;
    case LANG_EXPR_BLOCK:
      sig_visit_block(f, e->as.block.block);
      return;
    case LANG_EXPR_CAST:
      sig_visit_expr(f, e->as.cast.operand);
      return;
    case LANG_EXPR_TRY:
      sig_visit_expr(f, e->as.try_expr.operand);
      return;
    case LANG_EXPR_COALESCE:
      sig_visit_expr(f, e->as.coalesce.lhs);
      sig_visit_expr(f, e->as.coalesce.rhs);
      return;
    case LANG_EXPR_SPAWN:
      sig_visit_expr(f, e->as.spawn.delay);
      sig_visit_expr(f, e->as.spawn.call);
      return;
    case LANG_EXPR_TIMER:
      sig_visit_expr(f, e->as.timer.call);
      return;
  }
}

static void sig_visit_block(SigCallFinder *f, const LangBlock *blk) {
  if (blk == NULL) {
    return;
  }
  for (size_t i = 0; i < blk->count; i++) {
    sig_visit_stmt(f, blk->stmts[i]);
  }
}

static void sig_visit_arm(SigCallFinder *f, const LangMatchArm *arm) {
  if (arm == NULL) {
    return;
  }
  sig_visit_expr(f, arm->guard);
  if (arm->block != NULL) {
    sig_visit_block(f, arm->block);
  }
  sig_visit_expr(f, arm->expr);
}

static void sig_visit_stmt(SigCallFinder *f, const LangStmt *st) {
  if (st == NULL) {
    return;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      sig_visit_expr(f, st->as.local.init);
      return;
    case LANG_STMT_EXPR:
      sig_visit_expr(f, st->as.expr_stmt.expr);
      return;
    case LANG_STMT_IF:
      sig_visit_expr(f, st->as.if_stmt.cond);
      sig_visit_block(f, st->as.if_stmt.then_block);
      sig_visit_stmt(f, st->as.if_stmt.else_if);
      sig_visit_block(f, st->as.if_stmt.else_block);
      return;
    case LANG_STMT_WHILE:
      sig_visit_expr(f, st->as.while_stmt.cond);
      sig_visit_block(f, st->as.while_stmt.body);
      return;
    case LANG_STMT_FOR:
      sig_visit_expr(f, st->as.for_stmt.iter);
      sig_visit_block(f, st->as.for_stmt.body);
      return;
    case LANG_STMT_LOOP:
      sig_visit_block(f, st->as.loop_stmt.body);
      return;
    case LANG_STMT_RETURN:
      sig_visit_expr(f, st->as.return_stmt.value);
      return;
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      return;
    case LANG_STMT_DEFER:
      sig_visit_block(f, st->as.defer_stmt.body);
      return;
    case LANG_STMT_MATCH:
      sig_visit_expr(f, st->as.match_stmt.scrutinee);
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        sig_visit_arm(f, &st->as.match_stmt.arms[i]);
      }
      return;
    case LANG_STMT_UNCHECKED:
      sig_visit_expr(f, st->as.unchecked_stmt.requires);
      sig_visit_block(f, st->as.unchecked_stmt.body);
      return;
    case LANG_STMT_SCOPE:
      sig_visit_block(f, st->as.scope_stmt.body);
      return;
  }
}

static void sig_visit_item(SigCallFinder *f, const LangItem *it) {
  if (it == NULL) {
    return;
  }
  switch (it->kind) {
    case LANG_ITEM_FN:
      for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
        sig_visit_expr(f, it->as.fn.contracts[i].expr);
      }
      sig_visit_block(f, it->as.fn.body);
      return;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      sig_visit_expr(f, it->as.const_decl.init);
      return;
    case LANG_ITEM_DROP:
      sig_visit_block(f, it->as.drop_decl.body);
      return;
    case LANG_ITEM_TEST:
      sig_visit_block(f, it->as.test_decl.body);
      return;
    case LANG_ITEM_SERVICE:
      for (size_t i = 0; i < it->as.service_decl.n_methods; i++) {
        sig_visit_item(f, it->as.service_decl.methods[i]);
      }
      return;
    case LANG_ITEM_PROVIDER:
      for (size_t i = 0; i < it->as.provider_decl.n_methods; i++) {
        sig_visit_item(f, it->as.provider_decl.methods[i]);
      }
      return;
    case LANG_ITEM_IMPL:
    case LANG_ITEM_TRAIT:
      for (size_t i = 0; i < it->as.methods.n_methods; i++) {
        sig_visit_item(f, it->as.methods.methods[i]);
      }
      return;
    case LANG_ITEM_STRUCT:
    case LANG_ITEM_ENUM:
    case LANG_ITEM_TYPE:
    case LANG_ITEM_EXTERN:
      return;
  }
}

static int call_callee_name(const LangExpr *callee, const char **out_name,
                            size_t *out_len) {
  if (callee == NULL) {
    return 0;
  }
  if (callee->kind == LANG_EXPR_IDENT && callee->as.ident.name != NULL) {
    *out_name = callee->as.ident.name;
    *out_len = strlen(callee->as.ident.name);
    return *out_len > 0;
  }
  if (callee->kind == LANG_EXPR_PATH && callee->as.path.path.count > 0) {
    const char *part = callee->as.path.path.parts[callee->as.path.path.count - 1u];
    if (part != NULL) {
      *out_name = part;
      *out_len = strlen(part);
      return *out_len > 0;
    }
  }
  return 0;
}

typedef struct SigParamLabel {
  size_t start;
  size_t len;
} SigParamLabel;

/* Extract parameter label slices (exact substrings of `sig`) between the
 * function name/generics and its return arrow. */
static int extract_signature_params(const char *sig, size_t len,
                                    SigParamLabel **out, size_t *out_count) {
  *out = NULL;
  *out_count = 0;
  size_t open = SIZE_MAX;
  int bracket_depth = 0;
  int in_string = 0;
  for (size_t i = 0; i < len; i++) {
    char c = sig[i];
    if (in_string) {
      if (c == '\\' && i + 1u < len) {
        i++;
      } else if (c == '"') {
        in_string = 0;
      }
      continue;
    }
    if (c == '"') {
      in_string = 1;
    } else if (c == '[') {
      bracket_depth++;
    } else if (c == ']' && bracket_depth > 0) {
      bracket_depth--;
    } else if (c == '(' && bracket_depth == 0) {
      open = i;
      break;
    }
  }
  if (open == SIZE_MAX) {
    return 0;
  }
  size_t close = SIZE_MAX;
  int paren_depth = 0;
  bracket_depth = 0;
  in_string = 0;
  for (size_t i = open; i < len; i++) {
    char c = sig[i];
    if (in_string) {
      if (c == '\\' && i + 1u < len) {
        i++;
      } else if (c == '"') {
        in_string = 0;
      }
      continue;
    }
    if (c == '"') {
      in_string = 1;
    } else if (c == '[') {
      bracket_depth++;
    } else if (c == ']' && bracket_depth > 0) {
      bracket_depth--;
    } else if (c == '(' && bracket_depth == 0) {
      paren_depth++;
    } else if (c == ')' && bracket_depth == 0) {
      paren_depth--;
      if (paren_depth == 0) {
        close = i;
        break;
      }
    }
  }
  if (close == SIZE_MAX) {
    return 0;
  }
  SigParamLabel *labels = NULL;
  size_t count = 0;
  size_t cap = 0;
  size_t seg_start = open + 1u;
  int d_paren = 0;
  int d_bracket = 0;
  int d_brace = 0;
  in_string = 0;
  size_t i = open + 1u;
  for (;;) {
    int at_end = (i >= close);
    char c = at_end ? ',' : sig[i];
    if (!at_end) {
      if (in_string) {
        if (c == '\\' && i + 1u < close) {
          i++;
        } else if (c == '"') {
          in_string = 0;
        }
        i++;
        continue;
      }
      if (c == '"') {
        in_string = 1;
        i++;
        continue;
      }
      if (c == '(') {
        d_paren++;
        i++;
        continue;
      }
      if (c == ')' && d_paren > 0) {
        d_paren--;
        i++;
        continue;
      }
      if (c == '[') {
        d_bracket++;
        i++;
        continue;
      }
      if (c == ']' && d_bracket > 0) {
        d_bracket--;
        i++;
        continue;
      }
      if (c == '{') {
        d_brace++;
        i++;
        continue;
      }
      if (c == '}' && d_brace > 0) {
        d_brace--;
        i++;
        continue;
      }
    }
    if (at_end || (c == ',' && d_paren == 0 && d_bracket == 0 &&
                   d_brace == 0)) {
      size_t s = seg_start;
      size_t e = i;
      while (s < e && (sig[s] == ' ' || sig[s] == '\t' || sig[s] == '\n' ||
                       sig[s] == '\r')) {
        s++;
      }
      while (e > s && (sig[e - 1u] == ' ' || sig[e - 1u] == '\t' ||
                       sig[e - 1u] == '\n' || sig[e - 1u] == '\r')) {
        e--;
      }
      if (e > s) {
        if (count == cap) {
          size_t ncap = cap == 0 ? 4u : cap * 2u;
          if (ncap > SIZE_MAX / sizeof(SigParamLabel)) {
            free(labels);
            return -1;
          }
          SigParamLabel *grown =
              (SigParamLabel *)realloc(labels, ncap * sizeof(SigParamLabel));
          if (grown == NULL) {
            free(labels);
            return -1;
          }
          labels = grown;
          cap = ncap;
        }
        labels[count].start = s;
        labels[count].len = e - s;
        count++;
      }
      if (at_end) {
        break;
      }
      seg_start = i + 1u;
    }
    i++;
  }
  *out = labels;
  *out_count = count;
  return 0;
}

static int handle_signature_help(LspSession *s, const JsonValue *params,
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
  int parse_ok = 0;
  LangModule *mod = parse_doc(s, doc, &parse_ok);
  if (!parse_ok || mod == NULL) {
    lsp_module_release(s, mod);
    return push_result_null(out, id);
  }
  size_t cursor = lsp_offset_from_pos(doc->text, doc->len, line, character);
  SigCallFinder finder;
  finder.src = doc->text;
  finder.len = doc->len;
  finder.cursor = cursor;
  finder.best = NULL;
  for (size_t i = 0; i < mod->n_items; i++) {
    if (lsp_cancelled(s)) {
      lsp_module_release(s, mod);
      return -1;
    }
    sig_visit_item(&finder, mod->items[i]);
  }
  const LangExpr *call = finder.best;
  const char *callee_name = NULL;
  size_t callee_len = 0;
  if (call == NULL ||
      !call_callee_name(call->as.call.callee, &callee_name, &callee_len)) {
    lsp_module_release(s, mod);
    return push_result_null(out, id);
  }
  size_t active = 0;
  for (size_t i = 0; i < call->as.call.n_args; i++) {
    const LangExpr *arg = call->as.call.args[i];
    if (arg == NULL) {
      continue;
    }
    size_t end = (size_t)arg->span.offset + (size_t)arg->span.length;
    if (end < cursor) {
      active++;
    }
  }
  StrBuf sig;
  sb_init(&sig);
  int have_sig = 0;
  LangItem *item = find_item_named(mod, callee_name, callee_len);
  if (item != NULL) {
    if (item->kind == LANG_ITEM_FN || item->kind == LANG_ITEM_EXTERN) {
      if (format_item_signature(&sig, item) != 0) {
        sb_free(&sig);
        lsp_module_release(s, mod);
        return -1;
      }
      have_sig = 1;
    }
  } else {
    WorkspaceIndex widx;
    if (workspace_index_build(s, &widx) != 0) {
      sb_free(&sig);
      lsp_module_release(s, mod);
      return -1;
    }
    const IndexSymbol *sym =
        workspace_index_find(&widx, callee_name, callee_len, doc->uri);
    if (sym != NULL &&
        (sym->kind == LANG_ITEM_FN || sym->kind == LANG_ITEM_EXTERN)) {
      if (sb_append(&sig, sym->sig, strlen(sym->sig)) != 0) {
        workspace_index_free(&widx);
        sb_free(&sig);
        lsp_module_release(s, mod);
        return -1;
      }
      have_sig = 1;
    }
    workspace_index_free(&widx);
  }
  lsp_module_release(s, mod);
  if (!have_sig) {
    sb_free(&sig);
    return push_result_null(out, id);
  }
  SigParamLabel *labels = NULL;
  size_t n_labels = 0;
  if (extract_signature_params(sig.data != NULL ? sig.data : "",
                               sig.len, &labels, &n_labels) != 0) {
    sb_free(&sig);
    return -1;
  }
  if (n_labels > 0 && active >= n_labels) {
    active = n_labels - 1u;
  } else if (n_labels == 0) {
    active = 0;
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 ||
      sb_puts(&sb, "{\"signatures\":[{\"label\":") != 0 ||
      json_append_string(&sb, sig.data != NULL ? sig.data : "", sig.len) != 0 ||
      sb_puts(&sb, ",\"parameters\":[") != 0) {
    goto done;
  }
  for (size_t i = 0; i < n_labels; i++) {
    if (i > 0 && sb_putc(&sb, ',') != 0) {
      goto done;
    }
    if (sb_puts(&sb, "{\"label\":") != 0 ||
        json_append_string(&sb, sig.data + labels[i].start,
                           labels[i].len) != 0 ||
        sb_putc(&sb, '}') != 0) {
      goto done;
    }
  }
  if (sb_printf(&sb,
                "]}],\"activeSignature\":0,\"activeParameter\":%llu}}",
                (unsigned long long)active) != 0) {
    goto done;
  }
  ok = 1;
done:
  free(labels);
  sb_free(&sig);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- code actions ----------------------------------------------------- */

typedef struct CodeActionFilter {
  int present;
  const JsonValue *only;
} CodeActionFilter;

static int parse_code_action_filter(const JsonValue *params,
                                    CodeActionFilter *out) {
  out->present = 0;
  out->only = NULL;
  JsonValue *ctx = json_get(params, "context");
  if (ctx == NULL) {
    return 0;
  }
  if (ctx->type != JSON_OBJECT) {
    return -1;
  }
  JsonValue *only = json_get(ctx, "only");
  if (only == NULL) {
    return 0;
  }
  if (only->type != JSON_ARRAY) {
    return -1;
  }
  for (size_t i = 0; i < only->as.array.count; i++) {
    JsonValue *item = only->as.array.items[i];
    if (item == NULL || item->type != JSON_STRING) {
      return -1;
    }
  }
  out->present = 1;
  out->only = only;
  return 0;
}

static int code_action_kind_allowed(const CodeActionFilter *filter,
                                    const char *kind) {
  if (!filter->present) {
    return 1;
  }
  size_t kind_len = strlen(kind);
  for (size_t i = 0; i < filter->only->as.array.count; i++) {
    JsonValue *v = filter->only->as.array.items[i];
    if (v == NULL || v->type != JSON_STRING) {
      continue;
    }
    const char *want = v->as.string.ptr;
    size_t want_len = v->as.string.len;
    if (want_len == 0) {
      continue;
    }
    if (memchr(want, '\0', want_len) != NULL) {
      continue;
    }
    if (strlen(want) == kind_len && memcmp(want, kind, kind_len) == 0) {
      return 1;
    }
    if (strncmp(kind, want, want_len) == 0 && kind_len > want_len &&
        kind[want_len] == '.') {
      return 1;
    }
  }
  return 0;
}

static int code_ranges_intersect(size_t a_start, size_t a_end, size_t b_start,
                                 size_t b_end) {
  if (b_start == b_end) {
    return a_start <= b_start && b_start <= a_end;
  }
  if (a_start == a_end) {
    return b_start <= a_start && a_start <= b_end;
  }
  return a_start < b_end && b_start < a_end;
}

static int handle_code_action(LspSession *s, const JsonValue *params,
                              const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  long long sl = 0, sc = 0, el = 0, ec = 0;
  if (get_range_params(params, &sl, &sc, &el, &ec) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  CodeActionFilter filter;
  if (parse_code_action_filter(params, &filter) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return push_result_raw(out, id, "[]", 2u);
  }
  if (lsp_cancelled(s)) {
    return -1;
  }
  size_t req_start = lsp_offset_from_pos(doc->text, doc->len, sl, sc);
  size_t req_end = lsp_offset_from_pos(doc->text, doc->len, el, ec);
  LangLintFinding *findings = NULL;
  size_t n_findings = 0;
  LangDiag lint_diag;
  lang_diag_init(&lint_diag);
  char *lint_path = uri_to_path(doc->uri);
  const char *lint_file = lint_path != NULL ? lint_path : doc->uri;
  LspOverlaySet ovs;
  if (overlay_set_build(s, &ovs) != 0) {
    free(lint_path);
    return push_error(out, id, -32603, "Internal error");
  }
  int lrc_lint = lang_lint_findings_overlay_cancellable(
      doc->text, doc->len, lint_file, ovs.items, ovs.count, &findings,
      &n_findings, &lint_diag, lsp_fmt_cancelled, s);
  if (lrc_lint != 0) {
    n_findings = 0;
  }
  overlay_set_free(&ovs);
  free(lint_path);
  if (lrc_lint == 2 || lsp_cancelled(s)) {
    lang_lint_findings_free(findings, n_findings);
    return -1;
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  size_t emitted = 0;
  if (response_head(&sb, id) != 0 || sb_putc(&sb, '[') != 0) {
    goto done;
  }
  if (code_action_kind_allowed(&filter, "quickfix")) {
    for (size_t i = 0; i < n_findings; i++) {
      const LangLintFinding *f = &findings[i];
      size_t f_start = (size_t)f->span.offset;
      size_t f_end = f_start + (size_t)f->span.length;
      if (f_start > doc->len || f_end > doc->len) {
        continue;
      }
      if (!code_ranges_intersect(f_start, f_end, req_start, req_end)) {
        continue;
      }
      if (!f->has_fix || f->fix_start > f->fix_end ||
          f->fix_end > doc->len) {
        continue;
      }
      if (emitted > 0 && sb_putc(&sb, ',') != 0) {
        goto done;
      }
      if (sb_puts(&sb, "{\"title\":") != 0 ||
          json_append_string(&sb, f->fix_label != NULL ? f->fix_label : "Fix",
                             strlen(f->fix_label != NULL ? f->fix_label : "Fix")) != 0 ||
          sb_puts(&sb, ",\"kind\":\"quickfix\",\"isPreferred\":true,"
                       "\"diagnostics\":[") != 0 ||
          append_diag_item(&sb, doc->text, doc->len, &f->span, 2, f->code,
                           f->message) != 0 ||
          sb_puts(&sb, "],\"edit\":{\"changes\":{") != 0 ||
          json_append_cstr(&sb, doc->uri) != 0 ||
          sb_puts(&sb, ":[{\"range\":") != 0 ||
          append_offset_range(&sb, doc->text, doc->len, f->fix_start,
                              f->fix_end) != 0 ||
          sb_puts(&sb, ",\"newText\":") != 0) {
        goto done;
      }
      const char *repl = f->fix_replacement != NULL ? f->fix_replacement : "";
      size_t repl_len =
          f->fix_replacement != NULL ? f->fix_replacement_len : 0;
      if (json_append_string(&sb, repl, repl_len) != 0 ||
          sb_puts(&sb, "}]}}}") != 0) {
        goto done;
      }
      emitted++;
    }
  }
  if (code_action_kind_allowed(&filter, "source.formatDocument")) {
    size_t fmt_len = 0;
    int changed = 0;
    int fmt_cancelled = 0;
    char *formatted = lang_fmt_source_cancellable(
        doc->text, doc->len, &fmt_len, &changed, &fmt_cancelled,
        lsp_fmt_cancelled, s);
    if (fmt_cancelled || lsp_cancelled(s)) {
      free(formatted);
      goto done;
    }
    if (formatted != NULL && changed) {
      if (emitted > 0 && sb_putc(&sb, ',') != 0) {
        free(formatted);
        goto done;
      }
      if (sb_puts(&sb, "{\"title\":\"Format document\","
                       "\"kind\":\"source.formatDocument\","
                       "\"edit\":{\"changes\":{") != 0 ||
          json_append_cstr(&sb, doc->uri) != 0 ||
          sb_puts(&sb, ":[{\"range\":") != 0 ||
          append_offset_range(&sb, doc->text, doc->len, 0u, doc->len) != 0 ||
          sb_puts(&sb, ",\"newText\":") != 0 ||
          json_append_string(&sb, formatted, fmt_len) != 0 ||
          sb_puts(&sb, "}]}}}") != 0) {
        free(formatted);
        goto done;
      }
      free(formatted);
      emitted++;
    } else {
      free(formatted);
    }
  }
  if (sb_puts(&sb, "]}") != 0) {
    goto done;
  }
  ok = 1;
done:
  lang_lint_findings_free(findings, n_findings);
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
    if (lsp_cancelled(s)) {
      goto done;
    }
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
  LangModule *mod = parse_doc(s, doc, &parse_ok);
  if (!parse_ok) {
    lsp_module_release(s, mod);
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
  lsp_module_release(s, mod);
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
  if (lsp_cancelled(s)) {
    return -1;
  }
  size_t fmt_len = 0;
  int changed = 0;
  int fmt_cancelled = 0;
  char *formatted = lang_fmt_source_cancellable(
      doc->text, doc->len, &fmt_len, &changed, &fmt_cancelled,
      lsp_fmt_cancelled, s);
  if (fmt_cancelled || lsp_cancelled(s)) {
    free(formatted);
    return -1;
  }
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
  char *data_uri;
  char *data_kind;
  char *data_owner;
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

static void comp_entry_free(CompEntry *e) {
  free(e->label);
  free(e->detail);
  free(e->data_uri);
  free(e->data_kind);
  free(e->data_owner);
}

static void comp_free(CompList *l) {
  for (size_t i = 0; i < l->count; i++) {
    comp_entry_free(&l->items[i]);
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
                    int kind, const char *detail, int priority,
                    const char *data_uri, const char *data_kind,
                    const char *data_owner) {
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
  char *u = data_uri != NULL ? dup_n(data_uri, strlen(data_uri)) : NULL;
  char *dk = data_kind != NULL ? dup_n(data_kind, strlen(data_kind)) : NULL;
  char *do_ = data_owner != NULL ? dup_n(data_owner, strlen(data_owner)) : NULL;
  if (lab == NULL || (detail != NULL && det == NULL) ||
      (data_uri != NULL && u == NULL) ||
      (data_kind != NULL && dk == NULL) ||
      (data_owner != NULL && do_ == NULL)) {
    free(lab);
    free(det);
    free(u);
    free(dk);
    free(do_);
    return -1;
  }
  CompEntry *e = &l->items[l->count];
  memset(e, 0, sizeof(*e));
  e->label = lab;
  e->detail = det;
  e->data_uri = u;
  e->data_kind = dk;
  e->data_owner = do_;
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
  if (c != 0) {
    return c;
  }
  const char *au = a->data_uri != NULL ? a->data_uri : "";
  const char *bu = b->data_uri != NULL ? b->data_uri : "";
  c = strcmp(au, bu);
  if (c != 0) {
    return c;
  }
  const char *ak = a->data_kind != NULL ? a->data_kind : "";
  const char *bk = b->data_kind != NULL ? b->data_kind : "";
  c = strcmp(ak, bk);
  if (c != 0) {
    return c;
  }
  const char *ao = a->data_owner != NULL ? a->data_owner : "";
  const char *bo = b->data_owner != NULL ? b->data_owner : "";
  return strcmp(ao, bo);
}

static void comp_sort_dedup(CompList *l) {
  if (l->count > 1) {
    qsort(l->items, l->count, sizeof(CompEntry), comp_cmp);
  }
  size_t w = 0;
  for (size_t i = 0; i < l->count; i++) {
    if (w > 0 && strcmp(l->items[w - 1u].label, l->items[i].label) == 0) {
      comp_entry_free(&l->items[i]);
      continue;
    }
    if (w != i) {
      l->items[w] = l->items[i];
    }
    w++;
  }
  l->count = w;
}

static void comp_filter_prefix(CompList *l, const char *prefix,
                               size_t prefix_len) {
  if (prefix_len == 0) {
    return;
  }
  size_t w = 0;
  for (size_t i = 0; i < l->count; i++) {
    const char *label = l->items[i].label;
    if (strlen(label) >= prefix_len &&
        memcmp(label, prefix, prefix_len) == 0) {
      if (w != i) {
        l->items[w] = l->items[i];
      }
      w++;
    } else {
      comp_entry_free(&l->items[i]);
    }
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

typedef enum CompContext {
  COMP_CTX_GENERAL = 0,
  COMP_CTX_TYPE,
  COMP_CTX_MEMBER,
  COMP_CTX_PATH,
  COMP_CTX_IMPORT
} CompContext;

static int is_type_completion_keyword(const char *kw) {
  static const char *const kTypeKeywords[] = {
      "fn",   "mut",  "view", "linear", "copy", "dyn",
      "void", "bool", "i8",   "i16",    "i32",  "i64",
      "u8",   "u16",  "u32",  "u64",    "isize", "usize",
      "f32",  "f64",  "str"};
  for (size_t i = 0; i < sizeof(kTypeKeywords) / sizeof(kTypeKeywords[0]);
       i++) {
    if (strcmp(kw, kTypeKeywords[i]) == 0) {
      return 1;
    }
  }
  return 0;
}

static long prev_token_before(const LangToken *tokens, size_t n_tokens,
                              size_t offset) {
  long best = -1;
  for (size_t i = 0; i < n_tokens; i++) {
    const LangToken *t = &tokens[i];
    if (t->kind == LANG_TOK_EOF) {
      break;
    }
    if ((size_t)t->offset + (size_t)t->length <= offset) {
      best = (long)i;
    } else {
      break;
    }
  }
  return best;
}

static int token_text_is(const char *src, size_t src_len,
                         const LangToken *t, const char *name,
                         size_t name_len) {
  if (t->kind != LANG_TOK_IDENT) {
    return 0;
  }
  if ((size_t)t->offset + (size_t)t->length > src_len) {
    return 0;
  }
  return (size_t)t->length == name_len &&
         memcmp(src + t->offset, name, name_len) == 0;
}

static int completion_import_context(const char *src, size_t src_len,
                                     const LangToken *tokens,
                                     long before_idx) {
  if (before_idx < 0) {
    return 0;
  }
  for (long i = before_idx; i >= 0; i--) {
    const LangToken *t = &tokens[i];
    if (t->kind == LANG_TOK_SEMI || t->kind == LANG_TOK_LBRACE ||
        t->kind == LANG_TOK_RBRACE) {
      break;
    }
    if (t->kind == LANG_TOK_KW_IMPORT) {
      return 1;
    }
    if (t->kind == LANG_TOK_IDENT && (size_t)t->offset + 3u <= src_len &&
        t->length == 3 && memcmp(src + t->offset, "use", 3) == 0) {
      return 1;
    }
  }
  return 0;
}

static int completion_type_alias_rhs(const LangToken *tokens,
                                     size_t eq_idx) {
  for (size_t j = eq_idx; j > 0; j--) {
    const LangToken *t = &tokens[j - 1u];
    if (t->kind == LANG_TOK_KW_TYPE) {
      return 1;
    }
    if (t->kind == LANG_TOK_SEMI || t->kind == LANG_TOK_LBRACE ||
        t->kind == LANG_TOK_RBRACE || t->kind == LANG_TOK_KW_FN ||
        t->kind == LANG_TOK_KW_CONST || t->kind == LANG_TOK_KW_GLOBAL ||
        t->kind == LANG_TOK_EOF) {
      return 0;
    }
  }
  return 0;
}

static int find_enclosing_item_span(const LangModule *mod, size_t cursor,
                                    size_t *out_start, size_t *out_end) {
  if (mod == NULL) {
    return 0;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL) {
      continue;
    }
    size_t start = it->span.offset;
    size_t end = start + it->span.length;
    if (cursor >= start && cursor <= end) {
      *out_start = start;
      *out_end = end;
      return 1;
    }
  }
  return 0;
}

static int ident_type_token(const char *src, size_t src_len,
                            const LangToken *tokens, size_t n_tokens,
                            const char *name, size_t name_len,
                            size_t before_offset, const LangToken **out_tok) {
  const LangToken *best = NULL;
  for (size_t i = 0; i < n_tokens; i++) {
    const LangToken *t = &tokens[i];
    if (t->kind == LANG_TOK_EOF || (size_t)t->offset >= before_offset) {
      break;
    }
    if (!token_text_is(src, src_len, t, name, name_len)) {
      continue;
    }
    size_t ti = SIZE_MAX;
    if (i + 2u < n_tokens && tokens[i + 1u].kind == LANG_TOK_COLON &&
        tokens[i + 2u].kind == LANG_TOK_IDENT) {
      ti = i + 2u;
    } else if (i > 0 && tokens[i - 1u].kind == LANG_TOK_IDENT &&
               i + 1u < n_tokens &&
               (tokens[i + 1u].kind == LANG_TOK_EQ ||
                tokens[i + 1u].kind == LANG_TOK_SEMI ||
                tokens[i + 1u].kind == LANG_TOK_COMMA)) {
      ti = i - 1u;
    }
    if (ti == SIZE_MAX) {
      continue;
    }
    while (ti + 2u < n_tokens &&
           tokens[ti + 1u].kind == LANG_TOK_COLONCOLON &&
           tokens[ti + 2u].kind == LANG_TOK_IDENT) {
      ti += 2u;
    }
    const LangToken *tt = &tokens[ti];
    if ((size_t)tt->offset + (size_t)tt->length > src_len) {
      continue;
    }
    best = tt;
  }
  if (best == NULL) {
    return 0;
  }
  *out_tok = best;
  return 1;
}

static int comp_add_struct_fields(CompList *list, const char *uri,
                                  const LangItem *item) {
  if (item == NULL || item->kind != LANG_ITEM_STRUCT || item->name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < item->as.struct_decl.n_fields; i++) {
    const LangField *f = &item->as.struct_decl.fields[i];
    if (f->name == NULL) {
      continue;
    }
    StrBuf det;
    sb_init(&det);
    if (sb_puts(&det, f->name) != 0 || sb_puts(&det, ": ") != 0) {
      sb_free(&det);
      return -1;
    }
    append_type_text(&det, f->type);
    int rc = comp_add(list, f->name, strlen(f->name), 5,
                      det.data != NULL ? det.data : "", 0, uri, "field",
                      item->name);
    sb_free(&det);
    if (rc != 0) {
      return -1;
    }
  }
  return 0;
}

static int comp_add_methods(CompList *list, const char *uri,
                            const LangModule *mod, const LangItem *owner) {
  if (owner == NULL || owner->name == NULL) {
    return 0;
  }
  size_t owner_len = strlen(owner->name);
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL) {
      continue;
    }
    const LangType *ft = it->as.methods.for_type;
    if (ft == NULL || ft->kind != LANG_TYPE_NAMED || ft->path.count == 0 ||
        ft->path.parts == NULL) {
      continue;
    }
    const char *last = ft->path.parts[ft->path.count - 1u];
    if (last == NULL || strlen(last) != owner_len ||
        memcmp(last, owner->name, owner_len) != 0) {
      continue;
    }
    for (size_t j = 0; j < it->as.methods.n_methods; j++) {
      const LangItem *m = it->as.methods.methods[j];
      if (m == NULL || m->name == NULL) {
        continue;
      }
      StrBuf sig;
      sb_init(&sig);
      if (format_item_signature(&sig, m) != 0) {
        sb_free(&sig);
        return -1;
      }
      int rc = comp_add(list, m->name, strlen(m->name), 2,
                        sig.data != NULL ? sig.data : "", 1, uri,
                        "method", owner->name);
      sb_free(&sig);
      if (rc != 0) {
        return -1;
      }
    }
  }
  return 0;
}

static int comp_add_enum_variants(CompList *list, const char *uri,
                                  const LangItem *item) {
  if (item == NULL || item->kind != LANG_ITEM_ENUM || item->name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < item->as.enum_decl.n_variants; i++) {
    const LangVariant *v = &item->as.enum_decl.variants[i];
    if (v->name == NULL) {
      continue;
    }
    StrBuf det;
    sb_init(&det);
    if (sb_puts(&det, item->name) != 0 || sb_puts(&det, "::") != 0 ||
        sb_puts(&det, v->name) != 0) {
      sb_free(&det);
      return -1;
    }
    if (v->n_payload > 0) {
      if (sb_putc(&det, '(') != 0) {
        sb_free(&det);
        return -1;
      }
      for (size_t j = 0; j < v->n_payload; j++) {
        if (j > 0 && sb_puts(&det, ", ") != 0) {
          sb_free(&det);
          return -1;
        }
        append_type_text(&det, v->payload[j]);
      }
      if (sb_putc(&det, ')') != 0) {
        sb_free(&det);
        return -1;
      }
    }
    int rc = comp_add(list, v->name, strlen(v->name), 20,
                      det.data != NULL ? det.data : "", 0, uri, "variant",
                      item->name);
    sb_free(&det);
    if (rc != 0) {
      return -1;
    }
  }
  return 0;
}

static int comp_add_workspace_type_members(CompList *list, LspSession *s,
                                             const LspDoc *doc,
                                             const char *owner,
                                             size_t owner_len, int is_path) {
  WorkspaceIndex widx;
  if (workspace_index_build(s, &widx) != 0) {
    return -1;
  }
  int rc = 0;
  int found = 0;
  for (size_t i = 0; i < widx.n_files && !found && rc == 0; i++) {
    const IndexFile *file = &widx.files[i];
    if (strcmp(file->uri, doc->uri) == 0) {
      continue;
    }
    int parse_ok = 0;
    LangModule *mod = parse_source_text(s, file->uri, file->text, file->len,
                                        NULL, &parse_ok);
    if (!parse_ok || mod == NULL) {
      continue;
    }
    const LangItem *owner_item = find_item_named(mod, owner, owner_len);
    if (owner_item != NULL) {
      if (is_path) {
        if (owner_item->kind == LANG_ITEM_ENUM ||
            owner_item->kind == LANG_ITEM_STRUCT) {
          if (comp_add_enum_variants(list, file->uri, owner_item) != 0 ||
              comp_add_methods(list, file->uri, mod, owner_item) != 0) {
            rc = -1;
          }
          found = 1;
        }
      } else if (owner_item->kind == LANG_ITEM_STRUCT) {
        if (comp_add_struct_fields(list, file->uri, owner_item) != 0 ||
            comp_add_methods(list, file->uri, mod, owner_item) != 0) {
          rc = -1;
        }
        found = 1;
      }
    }
    lsp_module_release(s, mod);
  }
  workspace_index_free(&widx);
  return rc;
}

static int comp_add_import_modules(CompList *list, const LspDoc *doc,
                                   const WorkspaceIndex *idx) {
  for (size_t i = 0; i < idx->n_files; i++) {
    const char *uri = idx->files[i].uri;
    if (uri == NULL || strcmp(uri, doc->uri) == 0) {
      continue;
    }
    const char *slash = strrchr(uri, '/');
    const char *base = slash != NULL ? slash + 1 : uri;
    size_t len = strlen(base);
    if (len > 5u && memcmp(base + len - 5u, ".lore", 5u) == 0) {
      len -= 5u;
    }
    if (len == 0) {
      continue;
    }
    if (comp_add(list, base, len, 9, "module", 1, NULL, NULL, NULL) != 0) {
      return -1;
    }
  }
  return 0;
}

static int handle_completion(LspSession *s, const JsonValue *params,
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
    return push_result_raw(
        out, id, "{\"isIncomplete\":false,\"items\":[]}", 33u);
  }
  size_t cursor = lsp_offset_from_pos(doc->text, doc->len, line, character);
  size_t prefix_start = cursor;
  while (prefix_start > 0 &&
         is_ident_char((unsigned char)doc->text[prefix_start - 1u])) {
    prefix_start--;
  }
  size_t prefix_len = cursor - prefix_start;

  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  LangDiag diag;
  lang_diag_init(&diag);
  int lex_ok = lang_lex_buffer(doc->text, doc->len, doc->uri, &tokens,
                               &n_tokens, &diag) == 0;
  int parse_ok = 0;
  LangModule *mod = parse_doc(s, doc, &parse_ok);

  CompContext ctx = COMP_CTX_GENERAL;
  long dot_receiver_idx = -1;
  long path_qual_idx = -1;
  if (lex_ok && tokens != NULL) {
    size_t p = prefix_start;
    while (p > 0 && (doc->text[p - 1u] == ' ' || doc->text[p - 1u] == '\t' ||
                     doc->text[p - 1u] == '\r' ||
                     doc->text[p - 1u] == '\n')) {
      p--;
    }
    int dcolon = p >= 2u && doc->text[p - 1u] == ':' &&
                 doc->text[p - 2u] == ':';
    int dot = p > 0 && doc->text[p - 1u] == '.' &&
              !(p >= 2u && doc->text[p - 2u] == '.');
    long prev_idx = prev_token_before(tokens, n_tokens, prefix_start);
    int import_ctx =
        prev_idx >= 0 &&
        completion_import_context(doc->text, doc->len, tokens, prev_idx);
    if (dcolon) {
      ctx = import_ctx ? COMP_CTX_IMPORT : COMP_CTX_PATH;
      path_qual_idx = prev_token_before(tokens, n_tokens, p - 2u);
    } else if (dot) {
      ctx = COMP_CTX_MEMBER;
      dot_receiver_idx = prev_token_before(tokens, n_tokens, p - 1u);
    } else if (import_ctx) {
      ctx = COMP_CTX_IMPORT;
    } else if (prev_idx >= 0) {
      LangTokenKind pk = tokens[prev_idx].kind;
      if (pk == LANG_TOK_COLON || pk == LANG_TOK_ARROW) {
        ctx = COMP_CTX_TYPE;
      } else if (pk == LANG_TOK_EQ &&
                 completion_type_alias_rhs(tokens, (size_t)prev_idx)) {
        ctx = COMP_CTX_TYPE;
      }
    }
  }

  CompList list;
  comp_init(&list);
  WorkspaceIndex widx;
  workspace_index_init(&widx);
  int have_widx = 0;
  int fail = 0;

  if (ctx == COMP_CTX_GENERAL || ctx == COMP_CTX_TYPE) {
    for (size_t i = 0;
         i < sizeof(kCompletionKeywords) / sizeof(kCompletionKeywords[0]) &&
         !fail;
         i++) {
      const char *kw = kCompletionKeywords[i];
      if (ctx == COMP_CTX_TYPE && !is_type_completion_keyword(kw)) {
        continue;
      }
      if (comp_add(&list, kw, strlen(kw), 14, "keyword", 2, NULL, NULL,
                   NULL) != 0) {
        fail = 1;
      }
    }
    if (!fail && parse_ok && mod != NULL) {
      for (size_t i = 0; i < mod->n_items && !fail; i++) {
        LangItem *it = mod->items[i];
        if (it == NULL || it->name == NULL) {
          continue;
        }
        int kind = completion_kind_for_item(it->kind);
        if (kind == 0) {
          continue;
        }
        if (ctx == COMP_CTX_TYPE && kind != 22 && kind != 13 && kind != 8 &&
            kind != 25) {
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
        if (comp_add(&list, it->name, strlen(it->name), kind, detail, 0,
                     doc->uri, NULL, NULL) != 0) {
          sb_free(&sig);
          fail = 1;
          break;
        }
        sb_free(&sig);
      }
    }
    if (!fail) {
      if (workspace_index_build(s, &widx) != 0) {
        lang_tokens_free(tokens);
        lsp_module_release(s, mod);
        comp_free(&list);
        return -1;
      }
      have_widx = 1;
      for (size_t i = 0; i < widx.n_syms && !fail; i++) {
        if (lsp_cancelled(s)) {
          lang_tokens_free(tokens);
          lsp_module_release(s, mod);
          comp_free(&list);
          workspace_index_free(&widx);
          return -1;
        }
        const IndexSymbol *sym = &widx.syms[i];
        if (strcmp(sym->uri, doc->uri) == 0) {
          continue;
        }
        int kind = completion_kind_for_item(sym->kind);
        if (kind == 0) {
          continue;
        }
        if (ctx == COMP_CTX_TYPE && kind != 22 && kind != 13 && kind != 8 &&
            kind != 25) {
          continue;
        }
        if (comp_add(&list, sym->name, strlen(sym->name), kind, sym->sig, 1,
                     sym->uri, NULL, NULL) != 0) {
          fail = 1;
        }
      }
    }
    if (!fail && ctx == COMP_CTX_GENERAL && lex_ok && tokens != NULL) {
      size_t item_start = 0;
      size_t item_end = 0;
      int in_item = parse_ok && mod != NULL &&
                    find_enclosing_item_span(mod, cursor, &item_start,
                                             &item_end);
      for (size_t i = 0; i < n_tokens; i++) {
        if (lsp_cancelled(s)) {
          fail = 1;
          break;
        }
        const LangToken *t = &tokens[i];
        if (t->kind != LANG_TOK_IDENT) {
          continue;
        }
        if ((size_t)t->offset > doc->len ||
            (size_t)t->length > doc->len - (size_t)t->offset) {
          continue;
        }
        if (prefix_len > 0 && (size_t)t->offset == prefix_start) {
          continue;
        }
        if (in_item &&
            ((size_t)t->offset < item_start ||
             (size_t)t->offset + (size_t)t->length > item_end)) {
          continue;
        }
        if (comp_add(&list, doc->text + t->offset, t->length, 6, "local", 1,
                     NULL, NULL, NULL) != 0) {
          fail = 1;
          break;
        }
      }
    }
  } else if (ctx == COMP_CTX_IMPORT) {
    if (workspace_index_build(s, &widx) != 0) {
      lang_tokens_free(tokens);
      lsp_module_release(s, mod);
      comp_free(&list);
      return -1;
    }
    have_widx = 1;
    if (comp_add_import_modules(&list, doc, &widx) != 0) {
      fail = 1;
    }
  } else if (lex_ok && tokens != NULL && parse_ok && mod != NULL) {
    if (ctx == COMP_CTX_MEMBER && dot_receiver_idx >= 0) {
      const LangToken *recv = &tokens[dot_receiver_idx];
      if (recv->kind == LANG_TOK_IDENT &&
          (size_t)recv->offset + (size_t)recv->length <= doc->len) {
        const LangToken *type_tok = NULL;
        if (ident_type_token(doc->text, doc->len, tokens, n_tokens,
                             doc->text + recv->offset, recv->length,
                             (size_t)recv->offset, &type_tok)) {
          const LangItem *owner =
              find_item_named(mod, doc->text + type_tok->offset,
                              type_tok->length);
          if (owner != NULL) {
            if (comp_add_struct_fields(&list, doc->uri, owner) != 0 ||
                comp_add_methods(&list, doc->uri, mod, owner) != 0) {
              fail = 1;
            }
          } else if (comp_add_workspace_type_members(
                         &list, s, doc, doc->text + type_tok->offset,
                         type_tok->length, 0) != 0) {
            fail = 1;
          }
        }
      }
    } else if (ctx == COMP_CTX_PATH && path_qual_idx >= 0) {
      const LangToken *qual = &tokens[path_qual_idx];
      if (qual->kind == LANG_TOK_IDENT &&
          (size_t)qual->offset + (size_t)qual->length <= doc->len) {
        const LangItem *owner =
            find_item_named(mod, doc->text + qual->offset, qual->length);
        if (owner != NULL) {
          if (comp_add_enum_variants(&list, doc->uri, owner) != 0 ||
              comp_add_methods(&list, doc->uri, mod, owner) != 0) {
            fail = 1;
          }
        } else if (comp_add_workspace_type_members(
                       &list, s, doc, doc->text + qual->offset, qual->length,
                       1) != 0) {
          fail = 1;
        }
      }
    }
  }

  if (have_widx) {
    workspace_index_free(&widx);
  }
  lang_tokens_free(tokens);
  lsp_module_release(s, mod);
  if (fail) {
    comp_free(&list);
    return -1;
  }
  comp_sort_dedup(&list);
  comp_filter_prefix(&list, doc->text + prefix_start, prefix_len);

  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  int incomplete = (prefix_len > 0 || ctx != COMP_CTX_GENERAL) ? 1 : 0;
  if (response_head(&sb, id) != 0 ||
      sb_printf(&sb, "{\"isIncomplete\":%s,\"items\":[",
                incomplete ? "true" : "false") != 0) {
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
    if (e->data_uri != NULL) {
      if (sb_puts(&sb, ",\"data\":{\"uri\":") != 0 ||
          json_append_cstr(&sb, e->data_uri) != 0 ||
          sb_puts(&sb, ",\"label\":") != 0 ||
          json_append_cstr(&sb, e->label) != 0) {
        goto done;
      }
      if (e->data_kind != NULL) {
        if (sb_puts(&sb, ",\"kind\":") != 0 ||
            json_append_cstr(&sb, e->data_kind) != 0) {
          goto done;
        }
      }
      if (e->data_owner != NULL) {
        if (sb_puts(&sb, ",\"owner\":") != 0 ||
            json_append_cstr(&sb, e->data_owner) != 0) {
          goto done;
        }
      }
      if (sb_putc(&sb, '}') != 0) {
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

static const IndexSymbol *workspace_index_find_uri_name(
    const WorkspaceIndex *idx, const char *uri, const char *name,
    size_t name_len) {
  for (size_t i = 0; i < idx->n_syms; i++) {
    const IndexSymbol *sym = &idx->syms[i];
    if (strcmp(sym->uri, uri) != 0) {
      continue;
    }
    if (strlen(sym->name) == name_len &&
        memcmp(sym->name, name, name_len) == 0) {
      return sym;
    }
  }
  return NULL;
}

static int format_member_from_module(const LangModule *mod, const char *kind,
                                     const char *owner, const char *label,
                                     size_t label_len, StrBuf *sig) {
  if (mod == NULL || owner == NULL || kind == NULL) {
    return 0;
  }
  if (strcmp(kind, "field") == 0) {
    for (size_t i = 0; i < mod->n_items; i++) {
      const LangItem *it = mod->items[i];
      if (it == NULL || it->kind != LANG_ITEM_STRUCT || it->name == NULL ||
          strcmp(it->name, owner) != 0) {
        continue;
      }
      for (size_t j = 0; j < it->as.struct_decl.n_fields; j++) {
        const LangField *f = &it->as.struct_decl.fields[j];
        if (f->name == NULL || strlen(f->name) != label_len ||
            memcmp(f->name, label, label_len) != 0) {
          continue;
        }
        if (sb_puts(sig, "field ") != 0 || sb_puts(sig, f->name) != 0 ||
            sb_puts(sig, ": ") != 0) {
          return -1;
        }
        append_type_text(sig, f->type);
        return sig->len > 0 ? 1 : 0;
      }
    }
    return 0;
  }
  if (strcmp(kind, "variant") == 0) {
    for (size_t i = 0; i < mod->n_items; i++) {
      const LangItem *it = mod->items[i];
      if (it == NULL || it->kind != LANG_ITEM_ENUM || it->name == NULL ||
          strcmp(it->name, owner) != 0) {
        continue;
      }
      for (size_t j = 0; j < it->as.enum_decl.n_variants; j++) {
        const LangVariant *v = &it->as.enum_decl.variants[j];
        if (v->name == NULL || strlen(v->name) != label_len ||
            memcmp(v->name, label, label_len) != 0) {
          continue;
        }
        if (sb_puts(sig, it->name) != 0 || sb_puts(sig, "::") != 0 ||
            sb_puts(sig, v->name) != 0) {
          return -1;
        }
        if (v->n_payload > 0) {
          if (sb_putc(sig, '(') != 0) {
            return -1;
          }
          for (size_t k = 0; k < v->n_payload; k++) {
            if (k > 0 && sb_puts(sig, ", ") != 0) {
              return -1;
            }
            append_type_text(sig, v->payload[k]);
          }
          if (sb_putc(sig, ')') != 0) {
            return -1;
          }
        }
        return 1;
      }
    }
    return 0;
  }
  if (strcmp(kind, "method") == 0) {
    size_t owner_len = strlen(owner);
    for (size_t i = 0; i < mod->n_items; i++) {
      const LangItem *it = mod->items[i];
      if (it == NULL || it->kind != LANG_ITEM_IMPL) {
        continue;
      }
      const LangType *ft = it->as.methods.for_type;
      if (ft == NULL || ft->kind != LANG_TYPE_NAMED || ft->path.count == 0 ||
          ft->path.parts == NULL) {
        continue;
      }
      const char *last = ft->path.parts[ft->path.count - 1u];
      if (last == NULL || strlen(last) != owner_len ||
          memcmp(last, owner, owner_len) != 0) {
        continue;
      }
      for (size_t j = 0; j < it->as.methods.n_methods; j++) {
        const LangItem *m = it->as.methods.methods[j];
        if (m == NULL || m->name == NULL || strlen(m->name) != label_len ||
            memcmp(m->name, label, label_len) != 0) {
          continue;
        }
        if (format_item_signature(sig, m) != 0) {
          return -1;
        }
        return sig->len > 0 ? 1 : 0;
      }
    }
    return 0;
  }
  return 0;
}

static int resolve_member_signature(LspSession *s, const char *uri,
                                    const char *kind, const char *owner,
                                    const char *label, size_t label_len,
                                    StrBuf *sig) {
  LspDoc *doc = session_find_doc(s, uri);
  if (doc != NULL) {
    int parse_ok = 0;
    LangModule *mod = parse_doc(s, doc, &parse_ok);
    int found = 0;
    if (parse_ok && mod != NULL) {
      found =
          format_member_from_module(mod, kind, owner, label, label_len, sig);
    }
    lsp_module_release(s, mod);
    return found;
  }
  WorkspaceIndex widx;
  if (workspace_index_build(s, &widx) != 0) {
    return -1;
  }
  const IndexFile *file = NULL;
  for (size_t i = 0; i < widx.n_files; i++) {
    if (strcmp(widx.files[i].uri, uri) == 0) {
      file = &widx.files[i];
      break;
    }
  }
  int found = 0;
  if (file != NULL) {
    int parse_ok = 0;
    LangModule *mod = parse_source_text(s, file->uri, file->text, file->len,
                                        NULL, &parse_ok);
    if (parse_ok && mod != NULL) {
      found =
          format_member_from_module(mod, kind, owner, label, label_len, sig);
    }
    lsp_module_release(s, mod);
  }
  workspace_index_free(&widx);
  return found;
}

static int handle_completion_resolve(LspSession *s, const JsonValue *params,
                                     const JsonValue *id, MsgList *out) {
  if (params == NULL || params->type != JSON_OBJECT) {
    return push_error(out, id, -32602, "Invalid params");
  }
  const char *label = json_as_cstr(json_get(params, "label"), NULL);
  if (label == NULL || label[0] == '\0') {
    return push_error(out, id, -32602, "Invalid params");
  }
  if (json_get(params, "documentation") != NULL) {
    StrBuf sb;
    sb_init(&sb);
    int ok = 0;
    if (response_head(&sb, id) == 0 &&
        json_write_value(&sb, params) == 0 && sb_putc(&sb, '}') == 0) {
      ok = 1;
    }
    if (!ok) {
      sb_free(&sb);
      return -1;
    }
    return msglist_push(out, sb_take(&sb));
  }
  size_t label_len = strlen(label);
  StrBuf sig;
  sb_init(&sig);
  int have_sig = 0;
  JsonValue *data = json_get(params, "data");
  if (data != NULL && data->type == JSON_OBJECT) {
    const char *data_uri = json_as_cstr(json_get(data, "uri"), NULL);
    const char *data_label = json_as_cstr(json_get(data, "label"), NULL);
    if (data_uri != NULL && data_label != NULL &&
        strcmp(data_label, label) == 0) {
      const char *data_kind = json_as_cstr(json_get(data, "kind"), NULL);
      const char *data_owner = json_as_cstr(json_get(data, "owner"), NULL);
      int member_kind = data_kind != NULL &&
                        (strcmp(data_kind, "field") == 0 ||
                         strcmp(data_kind, "variant") == 0 ||
                         strcmp(data_kind, "method") == 0);
      if (member_kind) {
        int resolved = resolve_member_signature(
            s, data_uri, data_kind, data_owner, label, label_len, &sig);
        if (resolved < 0) {
          sb_free(&sig);
          return -1;
        }
        have_sig = resolved > 0 && sig.len > 0;
      } else {
        LspDoc *doc = session_find_doc(s, data_uri);
        if (doc != NULL) {
          int parse_ok = 0;
          LangModule *mod = parse_doc(s, doc, &parse_ok);
          LangItem *item =
              parse_ok ? find_item_named(mod, label, label_len) : NULL;
          if (item != NULL) {
            if (format_item_signature(&sig, item) != 0) {
              sb_free(&sig);
              lsp_module_release(s, mod);
              return -1;
            }
            have_sig = 1;
          }
          lsp_module_release(s, mod);
        }
        if (!have_sig) {
          WorkspaceIndex widx;
          if (workspace_index_build(s, &widx) != 0) {
            sb_free(&sig);
            return -1;
          }
          const IndexSymbol *sym =
              workspace_index_find_uri_name(&widx, data_uri, label, label_len);
          if (sym != NULL && sym->sig != NULL) {
            if (sb_append(&sig, sym->sig, strlen(sym->sig)) != 0) {
              workspace_index_free(&widx);
              sb_free(&sig);
              return -1;
            }
            have_sig = sig.len > 0;
          }
          workspace_index_free(&widx);
        }
      }
    }
  }
  if (!have_sig) {
    const char *detail = json_as_cstr(json_get(params, "detail"), NULL);
    if (detail != NULL && detail[0] != '\0' &&
        strcmp(detail, "keyword") != 0 && strcmp(detail, "local") != 0) {
      if (sb_puts(&sig, detail) != 0) {
        sb_free(&sig);
        return -1;
      }
      have_sig = sig.len > 0;
    }
  }
  if (!have_sig) {
    sb_free(&sig);
    StrBuf sb;
    sb_init(&sb);
    int ok = 0;
    if (response_head(&sb, id) == 0 &&
        json_write_value(&sb, params) == 0 && sb_putc(&sb, '}') == 0) {
      ok = 1;
    }
    if (!ok) {
      sb_free(&sb);
      return -1;
    }
    return msglist_push(out, sb_take(&sb));
  }
  StrBuf md;
  sb_init(&md);
  if (sb_puts(&md, "```lang\n") != 0 ||
      sb_append(&md, sig.data != NULL ? sig.data : "", sig.len) != 0 ||
      sb_puts(&md, "\n```") != 0) {
    sb_free(&md);
    sb_free(&sig);
    return -1;
  }
  sb_free(&sig);
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 || sb_putc(&sb, '{') != 0) {
    goto done;
  }
  size_t emitted = 0;
  for (size_t i = 0; i < params->as.object.count; i++) {
    const char *key = params->as.object.keys[i];
    if (strcmp(key, "documentation") == 0) {
      continue;
    }
    if (emitted > 0 && sb_putc(&sb, ',') != 0) {
      goto done;
    }
    if (json_append_cstr(&sb, key) != 0 || sb_putc(&sb, ':') != 0 ||
        json_write_value(&sb, params->as.object.vals[i]) != 0) {
      goto done;
    }
    emitted++;
  }
  if (emitted > 0 && sb_putc(&sb, ',') != 0) {
    goto done;
  }
  if (sb_puts(&sb, "\"documentation\":{\"kind\":\"markdown\",\"value\":") !=
          0 ||
      json_append_string(&sb, md.data != NULL ? md.data : "", md.len) != 0 ||
      sb_puts(&sb, "}}") != 0 || sb_putc(&sb, '}') != 0) {
    goto done;
  }
  ok = 1;
done:
  sb_free(&md);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- symbol declarations / references / rename ----------------------- */

typedef struct LspDecl {
  uint32_t offset;
  uint32_t length;
  int token_type;
  int mods;
  int top_level;
  uint32_t scope_start;
  uint32_t scope_end;
} LspDecl;

typedef struct LspDeclList {
  LspDecl *items;
  size_t count;
  size_t cap;
} LspDeclList;

typedef struct DeclWalkCtx {
  LspDeclList *decls;
  const char *src;
  size_t src_len;
  const LangToken *tokens;
  size_t n_tokens;
} DeclWalkCtx;

static void decls_init(LspDeclList *l) {
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static void decls_free(LspDeclList *l) {
  free(l->items);
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static int source_ident_at(const char *src, size_t src_len, uint32_t offset,
                           uint32_t length) {
  if (length == 0 || offset > src_len ||
      (size_t)length > src_len - (size_t)offset) {
    return 0;
  }
  if (!is_ident_start((unsigned char)src[offset])) {
    return 0;
  }
  for (uint32_t i = 1; i < length; i++) {
    if (!is_ident_char((unsigned char)src[(size_t)offset + i])) {
      return 0;
    }
  }
  return 1;
}

static int decls_add(LspDeclList *l, const char *src, size_t src_len,
                     uint32_t offset, uint32_t length, int token_type,
                     int mods, int top_level, uint32_t scope_start,
                     uint32_t scope_end) {
  if (!source_ident_at(src, src_len, offset, length)) {
    return 0;
  }
  for (size_t i = 0; i < l->count; i++) {
    if (l->items[i].offset == offset && l->items[i].length == length) {
      return 0;
    }
  }
  if (l->count == l->cap) {
    size_t ncap = l->cap == 0 ? 16u : l->cap * 2u;
    if (ncap > SIZE_MAX / sizeof(LspDecl)) {
      return -1;
    }
    LspDecl *grown = (LspDecl *)realloc(l->items, ncap * sizeof(LspDecl));
    if (grown == NULL) {
      return -1;
    }
    l->items = grown;
    l->cap = ncap;
  }
  LspDecl *d = &l->items[l->count++];
  memset(d, 0, sizeof(*d));
  d->offset = offset;
  d->length = length;
  d->token_type = token_type;
  d->mods = mods;
  d->top_level = top_level;
  d->scope_start = scope_start;
  d->scope_end = scope_end;
  return 0;
}

static int find_ident_token_exact(const LangToken *tokens, size_t n_tokens,
                                  size_t start, size_t end) {
  if (tokens == NULL || end <= start) {
    return 0;
  }
  size_t want_len = end - start;
  if (want_len > UINT32_MAX) {
    return 0;
  }
  for (size_t i = 0; i < n_tokens; i++) {
    const LangToken *t = &tokens[i];
    if (t->kind == LANG_TOK_EOF) {
      break;
    }
    if (t->kind == LANG_TOK_IDENT && (size_t)t->offset == start &&
        (size_t)t->length == want_len) {
      return 1;
    }
  }
  return 0;
}

static int find_param_name_span(const DeclWalkCtx *cx, const LangParam *p,
                                uint32_t *out_offset, uint32_t *out_len) {
  if (p == NULL || p->name == NULL) {
    return 0;
  }
  size_t plen = strlen(p->name);
  uint32_t span_start = p->span.offset;
  uint32_t span_end = span_start + p->span.length;
  for (size_t i = 0; i < cx->n_tokens; i++) {
    const LangToken *t = &cx->tokens[i];
    if (t->kind == LANG_TOK_EOF) {
      break;
    }
    if (t->kind != LANG_TOK_IDENT || t->offset < span_start ||
        t->offset >= span_end) {
      continue;
    }
    if ((size_t)t->length != plen ||
        (size_t)t->offset + (size_t)t->length > cx->src_len) {
      continue;
    }
    if (memcmp(cx->src + t->offset, p->name, plen) == 0) {
      *out_offset = t->offset;
      *out_len = t->length;
      return 1;
    }
  }
  return 0;
}

static int add_params_decls(DeclWalkCtx *cx, const LangParam *params,
                            size_t n_params, int token_type,
                            uint32_t scope_start, uint32_t scope_end) {
  for (size_t i = 0; i < n_params; i++) {
    uint32_t off = 0;
    uint32_t len = 0;
    if (!find_param_name_span(cx, &params[i], &off, &len)) {
      continue;
    }
    if (decls_add(cx->decls, cx->src, cx->src_len, off, len, token_type,
                  LSP_TOKEN_MOD_DECLARATION, 0, scope_start, scope_end) != 0) {
      return -1;
    }
  }
  return 0;
}

static int walk_block_decls(const LangBlock *blk, DeclWalkCtx *cx,
                            uint32_t scope_start, uint32_t scope_end);
static int walk_expr_decls(const LangExpr *expr, DeclWalkCtx *cx,
                           uint32_t scope_start, uint32_t scope_end);

static int walk_pattern_decls(const LangPattern *pat, DeclWalkCtx *cx,
                              uint32_t scope_start, uint32_t scope_end) {
  if (pat == NULL) {
    return 0;
  }
  if (pat->kind == LANG_PAT_IDENT) {
    uint32_t len = pat->span.length;
    if (len == 0 && pat->name != NULL) {
      size_t nlen = strlen(pat->name);
      if (nlen > UINT32_MAX) {
        return 0;
      }
      len = (uint32_t)nlen;
    }
    if (decls_add(cx->decls, cx->src, cx->src_len, pat->span.offset, len,
                  LSP_TOKEN_VARIABLE, LSP_TOKEN_MOD_DECLARATION, 0,
                  scope_start, scope_end) != 0) {
      return -1;
    }
    return 0;
  }
  if (pat->kind == LANG_PAT_PATH || pat->kind == LANG_PAT_STRUCT ||
      pat->kind == LANG_PAT_TUPLE) {
    for (size_t i = 0; i < pat->n_subpatterns; i++) {
      if (walk_pattern_decls(&pat->subpatterns[i], cx, scope_start,
                             scope_end) != 0) {
        return -1;
      }
    }
  }
  return 0;
}

static int walk_expr_decls(const LangExpr *expr, DeclWalkCtx *cx,
                           uint32_t scope_start, uint32_t scope_end) {
  if (expr == NULL) {
    return 0;
  }
  switch (expr->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
    case LANG_EXPR_PATH:
      return 0;
    case LANG_EXPR_UNARY:
      return walk_expr_decls(expr->as.unary.operand, cx, scope_start,
                             scope_end);
    case LANG_EXPR_BINARY:
      if (walk_expr_decls(expr->as.binary.lhs, cx, scope_start, scope_end) !=
          0) {
        return -1;
      }
      return walk_expr_decls(expr->as.binary.rhs, cx, scope_start, scope_end);
    case LANG_EXPR_ASSIGN:
      if (walk_expr_decls(expr->as.assign.target, cx, scope_start,
                          scope_end) != 0) {
        return -1;
      }
      return walk_expr_decls(expr->as.assign.value, cx, scope_start,
                             scope_end);
    case LANG_EXPR_CALL:
      if (walk_expr_decls(expr->as.call.callee, cx, scope_start, scope_end) !=
          0) {
        return -1;
      }
      for (size_t i = 0; i < expr->as.call.n_args; i++) {
        if (walk_expr_decls(expr->as.call.args[i], cx, scope_start,
                            scope_end) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_EXPR_INDEX:
      if (walk_expr_decls(expr->as.index.base, cx, scope_start, scope_end) !=
          0) {
        return -1;
      }
      return walk_expr_decls(expr->as.index.index, cx, scope_start,
                             scope_end);
    case LANG_EXPR_FIELD:
      return walk_expr_decls(expr->as.field.base, cx, scope_start, scope_end);
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < expr->as.array.count; i++) {
        if (walk_expr_decls(expr->as.array.elems[i], cx, scope_start,
                            scope_end) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < expr->as.tuple.count; i++) {
        if (walk_expr_decls(expr->as.tuple.elems[i], cx, scope_start,
                            scope_end) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_EXPR_BLOCK:
      return walk_block_decls(expr->as.block.block, cx, scope_start,
                              scope_end);
    case LANG_EXPR_CAST:
      return walk_expr_decls(expr->as.cast.operand, cx, scope_start,
                             scope_end);
    case LANG_EXPR_TRY:
      return walk_expr_decls(expr->as.try_expr.operand, cx, scope_start,
                             scope_end);
    case LANG_EXPR_COALESCE:
      if (walk_expr_decls(expr->as.coalesce.lhs, cx, scope_start, scope_end) !=
          0) {
        return -1;
      }
      return walk_expr_decls(expr->as.coalesce.rhs, cx, scope_start,
                             scope_end);
    case LANG_EXPR_SPAWN:
      if (walk_expr_decls(expr->as.spawn.delay, cx, scope_start, scope_end) !=
          0) {
        return -1;
      }
      return walk_expr_decls(expr->as.spawn.call, cx, scope_start, scope_end);
    case LANG_EXPR_TIMER:
      return walk_expr_decls(expr->as.timer.call, cx, scope_start, scope_end);
  }
  return 0;
}

static int walk_stmt_decls(const LangStmt *st, DeclWalkCtx *cx,
                           uint32_t scope_start, uint32_t scope_end) {
  if (st == NULL) {
    return 0;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL: {
      const LangSpan *ns = &st->as.local.name_span;
      if (decls_add(cx->decls, cx->src, cx->src_len, ns->offset, ns->length,
                    LSP_TOKEN_VARIABLE, LSP_TOKEN_MOD_DECLARATION, 0,
                    scope_start, scope_end) != 0) {
        return -1;
      }
      return walk_expr_decls(st->as.local.init, cx, scope_start, scope_end);
    }
    case LANG_STMT_EXPR:
      return walk_expr_decls(st->as.expr_stmt.expr, cx, scope_start,
                             scope_end);
    case LANG_STMT_IF:
      if (walk_expr_decls(st->as.if_stmt.cond, cx, scope_start, scope_end) !=
          0) {
        return -1;
      }
      if (walk_block_decls(st->as.if_stmt.then_block, cx, scope_start,
                           scope_end) != 0) {
        return -1;
      }
      if (walk_stmt_decls(st->as.if_stmt.else_if, cx, scope_start,
                          scope_end) != 0) {
        return -1;
      }
      return walk_block_decls(st->as.if_stmt.else_block, cx, scope_start,
                              scope_end);
    case LANG_STMT_WHILE:
      if (walk_expr_decls(st->as.while_stmt.cond, cx, scope_start,
                          scope_end) != 0) {
        return -1;
      }
      return walk_block_decls(st->as.while_stmt.body, cx, scope_start,
                              scope_end);
    case LANG_STMT_FOR:
      if (decls_add(cx->decls, cx->src, cx->src_len,
                    st->as.for_stmt.var_span.offset,
                    st->as.for_stmt.var_span.length, LSP_TOKEN_VARIABLE,
                    LSP_TOKEN_MOD_DECLARATION, 0, scope_start,
                    scope_end) != 0) {
        return -1;
      }
      if (walk_expr_decls(st->as.for_stmt.iter, cx, scope_start, scope_end) !=
          0) {
        return -1;
      }
      return walk_block_decls(st->as.for_stmt.body, cx, scope_start,
                              scope_end);
    case LANG_STMT_LOOP:
      return walk_block_decls(st->as.loop_stmt.body, cx, scope_start,
                              scope_end);
    case LANG_STMT_RETURN:
      return walk_expr_decls(st->as.return_stmt.value, cx, scope_start,
                             scope_end);
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      return 0;
    case LANG_STMT_DEFER:
      return walk_block_decls(st->as.defer_stmt.body, cx, scope_start,
                              scope_end);
    case LANG_STMT_MATCH: {
      if (walk_expr_decls(st->as.match_stmt.scrutinee, cx, scope_start,
                          scope_end) != 0) {
        return -1;
      }
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        if (walk_pattern_decls(&arm->pattern, cx, scope_start, scope_end) !=
            0) {
          return -1;
        }
        if (walk_expr_decls(arm->guard, cx, scope_start, scope_end) != 0) {
          return -1;
        }
        if (arm->block != NULL) {
          if (walk_block_decls(arm->block, cx, scope_start, scope_end) != 0) {
            return -1;
          }
        } else if (walk_expr_decls(arm->expr, cx, scope_start, scope_end) !=
                   0) {
          return -1;
        }
      }
      return 0;
    }
    case LANG_STMT_UNCHECKED:
      if (walk_expr_decls(st->as.unchecked_stmt.requires, cx, scope_start,
                          scope_end) != 0) {
        return -1;
      }
      return walk_block_decls(st->as.unchecked_stmt.body, cx, scope_start,
                              scope_end);
    case LANG_STMT_SCOPE:
      return walk_block_decls(st->as.scope_stmt.body, cx, scope_start,
                              scope_end);
  }
  return 0;
}

static int walk_block_decls(const LangBlock *blk, DeclWalkCtx *cx,
                            uint32_t scope_start, uint32_t scope_end) {
  if (blk == NULL) {
    return 0;
  }
  for (size_t i = 0; i < blk->count; i++) {
    if (walk_stmt_decls(blk->stmts[i], cx, scope_start, scope_end) != 0) {
      return -1;
    }
  }
  return 0;
}

static int token_type_for_item(LangItemKind kind) {
  switch (kind) {
    case LANG_ITEM_FN:
    case LANG_ITEM_EXTERN:
    case LANG_ITEM_TEST:
      return LSP_TOKEN_FUNCTION;
    case LANG_ITEM_STRUCT:
      return LSP_TOKEN_STRUCT;
    case LANG_ITEM_ENUM:
      return LSP_TOKEN_ENUM;
    case LANG_ITEM_TRAIT:
      return LSP_TOKEN_INTERFACE;
    case LANG_ITEM_TYPE:
      return LSP_TOKEN_TYPE;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      return LSP_TOKEN_VARIABLE;
    case LANG_ITEM_SERVICE:
      return LSP_TOKEN_INTERFACE;
    case LANG_ITEM_PROVIDER:
      return LSP_TOKEN_STRUCT;
    case LANG_ITEM_IMPL:
    case LANG_ITEM_DROP:
      return -1;
  }
  return -1;
}

static int walk_item_decls(const LangItem *it, DeclWalkCtx *cx, int top_level,
                           uint32_t outer_start, uint32_t outer_end) {
  if (it == NULL) {
    return 0;
  }
  uint32_t item_start = it->span.offset;
  uint32_t item_end = it->span.offset + it->span.length;
  if (item_end > (uint32_t)cx->src_len) {
    item_end = (uint32_t)cx->src_len;
  }
  uint32_t own_scope_start = top_level ? item_start : outer_start;
  uint32_t own_scope_end = top_level ? item_end : outer_end;
  if (own_scope_end <= own_scope_start) {
    own_scope_start = item_start;
    own_scope_end = item_end;
  }
  int own_type = token_type_for_item(it->kind);
  if (own_type >= 0 && it->name != NULL && it->name_span.length > 0) {
    int mods = LSP_TOKEN_MOD_DECLARATION;
    if (it->kind == LANG_ITEM_CONST) {
      mods |= LSP_TOKEN_MOD_READONLY;
    }
    if (decls_add(cx->decls, cx->src, cx->src_len, it->name_span.offset,
                  it->name_span.length, own_type, mods, top_level,
                  own_scope_start, own_scope_end) != 0) {
      return -1;
    }
  }
  for (size_t i = 0; i < it->n_generics; i++) {
    uint32_t len = it->generics[i].span.length;
    if (len == 0 && it->generics[i].name != NULL) {
      size_t nlen = strlen(it->generics[i].name);
      if (nlen > UINT32_MAX) {
        continue;
      }
      len = (uint32_t)nlen;
    }
    if (decls_add(cx->decls, cx->src, cx->src_len,
                  it->generics[i].span.offset, len, LSP_TOKEN_TYPE_PARAMETER,
                  LSP_TOKEN_MOD_DECLARATION, 0, item_start, item_end) != 0) {
      return -1;
    }
  }
  switch (it->kind) {
    case LANG_ITEM_FN:
      if (add_params_decls(cx, it->as.fn.params, it->as.fn.n_params,
                           LSP_TOKEN_PARAMETER, item_start, item_end) != 0) {
        return -1;
      }
      return walk_block_decls(it->as.fn.body, cx, item_start, item_end);
    case LANG_ITEM_STRUCT:
      for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
        const LangField *f = &it->as.struct_decl.fields[i];
        if (f->name == NULL) {
          continue;
        }
        size_t nlen = strlen(f->name);
        if (nlen > UINT32_MAX) {
          continue;
        }
        if (decls_add(cx->decls, cx->src, cx->src_len, f->span.offset,
                      (uint32_t)nlen, LSP_TOKEN_PROPERTY,
                      LSP_TOKEN_MOD_DECLARATION, 0, 0,
                      (uint32_t)cx->src_len) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_ITEM_ENUM:
      for (size_t i = 0; i < it->as.enum_decl.n_variants; i++) {
        const LangVariant *v = &it->as.enum_decl.variants[i];
        if (v->name == NULL) {
          continue;
        }
        size_t nlen = strlen(v->name);
        if (nlen > UINT32_MAX) {
          continue;
        }
        if (decls_add(cx->decls, cx->src, cx->src_len, v->span.offset,
                      (uint32_t)nlen, LSP_TOKEN_ENUM_MEMBER,
                      LSP_TOKEN_MOD_DECLARATION, 0, 0,
                      (uint32_t)cx->src_len) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_ITEM_TRAIT:
    case LANG_ITEM_IMPL:
      for (size_t i = 0; i < it->as.methods.n_methods; i++) {
        if (walk_item_decls(it->as.methods.methods[i], cx, 0, item_start,
                            item_end) != 0) {
          return -1;
        }
      }
      for (size_t i = 0; i < it->as.methods.n_assoc; i++) {
        const LangAssocType *at = &it->as.methods.assoc[i];
        if (at->name == NULL) {
          continue;
        }
        size_t nlen = strlen(at->name);
        if (nlen > UINT32_MAX) {
          continue;
        }
        if (decls_add(cx->decls, cx->src, cx->src_len, at->span.offset,
                      (uint32_t)nlen, LSP_TOKEN_TYPE,
                      LSP_TOKEN_MOD_DECLARATION, 0, item_start,
                      item_end) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      return walk_expr_decls(it->as.const_decl.init, cx, item_start,
                             item_end);
    case LANG_ITEM_EXTERN:
      return add_params_decls(cx, it->as.extern_decl.params,
                              it->as.extern_decl.n_params, LSP_TOKEN_PARAMETER,
                              item_start, item_end);
    case LANG_ITEM_TEST:
      if (add_params_decls(cx, it->as.test_decl.params,
                           it->as.test_decl.n_params, LSP_TOKEN_PARAMETER,
                           item_start, item_end) != 0) {
        return -1;
      }
      return walk_block_decls(it->as.test_decl.body, cx, item_start,
                              item_end);
    case LANG_ITEM_SERVICE:
      for (size_t i = 0; i < it->as.service_decl.n_methods; i++) {
        if (walk_item_decls(it->as.service_decl.methods[i], cx, 0,
                            item_start, item_end) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_ITEM_PROVIDER:
      for (size_t i = 0; i < it->as.provider_decl.n_methods; i++) {
        if (walk_item_decls(it->as.provider_decl.methods[i], cx, 0,
                            item_start, item_end) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_ITEM_DROP:
      return walk_block_decls(it->as.drop_decl.body, cx, item_start,
                              item_end);
    case LANG_ITEM_TYPE:
      return 0;
  }
  return 0;
}

static int collect_doc_decls(const LangModule *mod, const char *src,
                             size_t src_len, const LangToken *tokens,
                             size_t n_tokens, LspDeclList *out) {
  decls_init(out);
  if (mod == NULL) {
    return 0;
  }
  DeclWalkCtx cx;
  cx.decls = out;
  cx.src = src;
  cx.src_len = src_len;
  cx.tokens = tokens;
  cx.n_tokens = n_tokens;
  uint32_t src_end = src_len > UINT32_MAX ? UINT32_MAX : (uint32_t)src_len;
  for (size_t i = 0; i < mod->n_items; i++) {
    if (walk_item_decls(mod->items[i], &cx, 1, 0, src_end) != 0) {
      decls_free(out);
      return -1;
    }
  }
  return 0;
}

static int decl_has_name(const LspDecl *d, const char *src, const char *name,
                         size_t name_len) {
  return (size_t)d->length == name_len &&
         memcmp(src + d->offset, name, name_len) == 0;
}

static int decls_have_type_named(const LspDeclList *decls, const char *src,
                                 const char *name, size_t name_len,
                                 int want_type) {
  for (size_t i = 0; i < decls->count; i++) {
    const LspDecl *d = &decls->items[i];
    if (d->token_type == want_type &&
        decl_has_name(d, src, name, name_len)) {
      return 1;
    }
  }
  return 0;
}

static const LspDecl *decls_find_at(const LspDeclList *decls, uint32_t offset,
                                    uint32_t length) {
  for (size_t i = 0; i < decls->count; i++) {
    const LspDecl *d = &decls->items[i];
    if (d->offset == offset && d->length == length) {
      return d;
    }
  }
  return NULL;
}

static char prev_nonspace_char(const char *src, size_t offset) {
  size_t i = offset;
  while (i > 0) {
    unsigned char c = (unsigned char)src[i - 1u];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
      return (char)c;
    }
    i--;
  }
  return '\0';
}

static size_t prev_nonspace_index(const char *src, size_t offset) {
  size_t i = offset;
  while (i > 0) {
    unsigned char c = (unsigned char)src[i - 1u];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
      return i - 1u;
    }
    i--;
  }
  return SIZE_MAX;
}

static int ident_preceded_by_dot(const char *src, size_t offset) {
  return prev_nonspace_char(src, offset) == '.';
}

static int ident_preceded_by_double_colon(const char *src, size_t offset) {
  size_t p = prev_nonspace_index(src, offset);
  if (p == SIZE_MAX || src[p] != ':') {
    return 0;
  }
  return p > 0 && src[p - 1u] == ':';
}

static int index_symbol_is_ident(const IndexSymbol *sym) {
  if (sym->name == NULL || sym->text == NULL) {
    return 0;
  }
  size_t nlen = strlen(sym->name);
  if (nlen > UINT32_MAX) {
    return 0;
  }
  return source_ident_at(sym->text, sym->text_len, sym->name_span.offset,
                         (uint32_t)nlen);
}

static size_t workspace_count_symbols_named(const WorkspaceIndex *idx,
                                            const char *name,
                                            size_t name_len) {
  size_t count = 0;
  for (size_t i = 0; i < idx->n_syms; i++) {
    const IndexSymbol *sym = &idx->syms[i];
    if (!index_symbol_is_ident(sym)) {
      continue;
    }
    if (strlen(sym->name) == name_len &&
        memcmp(sym->name, name, name_len) == 0) {
      count++;
    }
  }
  return count;
}

static int workspace_symbol_is_decl_at(const WorkspaceIndex *idx,
                                       const char *uri, uint32_t offset,
                                       const char *name, size_t name_len) {
  for (size_t i = 0; i < idx->n_syms; i++) {
    const IndexSymbol *sym = &idx->syms[i];
    if (!index_symbol_is_ident(sym) || strcmp(sym->uri, uri) != 0) {
      continue;
    }
    if (strlen(sym->name) == name_len &&
        memcmp(sym->name, name, name_len) == 0 &&
        sym->name_span.offset == offset) {
      return 1;
    }
  }
  return 0;
}

typedef struct ResolvedSymbol {
  int top_level;
  LspDecl decl;
  uint32_t scope_start;
  uint32_t scope_end;
} ResolvedSymbol;

typedef enum ResolveStatus {
  RESOLVE_NONE = 0,
  RESOLVE_OK,
  RESOLVE_AMBIGUOUS
} ResolveStatus;

static ResolveStatus resolve_symbol(const char *src, size_t src_len,
                                    const LspDeclList *decls,
                                    const WorkspaceIndex *idx,
                                    size_t cursor_start, size_t cursor_end,
                                    const char *name, size_t name_len,
                                    ResolvedSymbol *out) {
  memset(out, 0, sizeof(*out));
  const LspDecl *chosen = NULL;
  uint32_t best_span = UINT32_MAX;
  size_t local_count = 0;
  int local_ambiguous = 0;
  for (size_t i = 0; i < decls->count; i++) {
    const LspDecl *d = &decls->items[i];
    if (d->top_level || !decl_has_name(d, src, name, name_len)) {
      continue;
    }
    int exact = (d->offset == cursor_start &&
                 (size_t)d->length == cursor_end - cursor_start);
    if (!exact) {
      if (cursor_start < d->scope_start || cursor_start >= d->scope_end) {
        continue;
      }
      int after_dot = ident_preceded_by_dot(src, cursor_start);
      if (after_dot && d->token_type != LSP_TOKEN_PROPERTY) {
        continue;
      }
      if (d->token_type == LSP_TOKEN_PROPERTY && !after_dot) {
        continue;
      }
      if (d->token_type == LSP_TOKEN_ENUM_MEMBER &&
          !ident_preceded_by_double_colon(src, cursor_start)) {
        continue;
      }
    }
    uint32_t span = d->scope_end - d->scope_start;
    if (chosen == NULL || span < best_span) {
      chosen = d;
      best_span = span;
      local_count = 1;
      local_ambiguous = 0;
    } else if (span == best_span) {
      local_count++;
      local_ambiguous = 1;
    }
  }
  (void)src_len;
  if (local_count > 0) {
    if (local_ambiguous) {
      return RESOLVE_AMBIGUOUS;
    }
    out->top_level = 0;
    out->decl = *chosen;
    out->scope_start = chosen->scope_start;
    out->scope_end = chosen->scope_end;
    return RESOLVE_OK;
  }
  size_t top_count = workspace_count_symbols_named(idx, name, name_len);
  if (top_count == 0) {
    for (size_t i = 0; i < decls->count; i++) {
      const LspDecl *d = &decls->items[i];
      if (d->top_level && decl_has_name(d, src, name, name_len)) {
        top_count++;
      }
    }
  }
  if (top_count == 0) {
    return RESOLVE_NONE;
  }
  if (top_count > 1) {
    return RESOLVE_AMBIGUOUS;
  }
  out->top_level = 1;
  return RESOLVE_OK;
}

typedef struct LspOcc {
  const char *uri;
  const char *text;
  size_t text_len;
  uint32_t offset;
  uint32_t length;
} LspOcc;

typedef struct LspOccList {
  LspOcc *items;
  size_t count;
  size_t cap;
} LspOccList;

static void occs_init(LspOccList *l) {
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static void occs_free(LspOccList *l) {
  free(l->items);
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static int occs_push(LspOccList *l, const char *uri, const char *text,
                     size_t text_len, uint32_t offset, uint32_t length) {
  if (l->count == l->cap) {
    size_t ncap = l->cap == 0 ? 16u : l->cap * 2u;
    if (ncap > SIZE_MAX / sizeof(LspOcc)) {
      return -1;
    }
    LspOcc *grown = (LspOcc *)realloc(l->items, ncap * sizeof(LspOcc));
    if (grown == NULL) {
      return -1;
    }
    l->items = grown;
    l->cap = ncap;
  }
  LspOcc *o = &l->items[l->count++];
  o->uri = uri;
  o->text = text;
  o->text_len = text_len;
  o->offset = offset;
  o->length = length;
  return 0;
}

static int occ_cmp(const void *pa, const void *pb) {
  const LspOcc *a = (const LspOcc *)pa;
  const LspOcc *b = (const LspOcc *)pb;
  int c = strcmp(a->uri, b->uri);
  if (c != 0) {
    return c;
  }
  if (a->offset != b->offset) {
    return a->offset < b->offset ? -1 : 1;
  }
  if (a->length != b->length) {
    return a->length < b->length ? -1 : 1;
  }
  return 0;
}

static int collect_local_occurrences(const LspDoc *doc,
                                     const LangToken *tokens,
                                     size_t n_tokens,
                                     const ResolvedSymbol *target,
                                     int include_decl, LspOccList *out) {
  const char *name = doc->text + target->decl.offset;
  size_t name_len = target->decl.length;
  for (size_t i = 0; i < n_tokens; i++) {
    const LangToken *t = &tokens[i];
    if (t->kind == LANG_TOK_EOF) {
      break;
    }
    if (t->kind != LANG_TOK_IDENT || (size_t)t->length != name_len) {
      continue;
    }
    if (t->offset < target->scope_start ||
        (size_t)t->offset >= target->scope_end) {
      continue;
    }
    if ((size_t)t->offset + (size_t)t->length > doc->len) {
      continue;
    }
    if (memcmp(doc->text + t->offset, name, name_len) != 0) {
      continue;
    }
    int is_decl = (t->offset == target->decl.offset &&
                   t->length == target->decl.length);
    if (is_decl && !include_decl) {
      continue;
    }
    if (occs_push(out, doc->uri, doc->text, doc->len, t->offset,
                  t->length) != 0) {
      return -1;
    }
  }
  return 0;
}

static int collect_workspace_occurrences(LspSession *s,
                                         const WorkspaceIndex *idx,
                                         const char *name, size_t name_len,
                                         int include_decl, LspOccList *out) {
  for (size_t f = 0; f < idx->n_files; f++) {
    if (lsp_cancelled(s)) {
      return -1;
    }
    const IndexFile *file = &idx->files[f];
    LangToken *tokens = NULL;
    size_t n_tokens = 0;
    LangDiag diag;
    lang_diag_init(&diag);
    if (lang_lex_buffer(file->text, file->len, file->uri, &tokens,
                        &n_tokens, &diag) != 0) {
      return -1;
    }
    for (size_t i = 0; i < n_tokens; i++) {
      if (lsp_cancelled(s)) {
        lang_tokens_free(tokens);
        return -1;
      }
      const LangToken *t = &tokens[i];
      if (t->kind == LANG_TOK_EOF) {
        break;
      }
      if (t->kind != LANG_TOK_IDENT || (size_t)t->length != name_len) {
        continue;
      }
      if ((size_t)t->offset + (size_t)t->length > file->len) {
        continue;
      }
      if (memcmp(file->text + t->offset, name, name_len) != 0) {
        continue;
      }
      int is_decl = workspace_symbol_is_decl_at(
          idx, file->uri, t->offset, name, name_len);
      if (is_decl && !include_decl) {
        continue;
      }
      if (occs_push(out, file->uri, file->text, file->len, t->offset,
                    t->length) != 0) {
        lang_tokens_free(tokens);
        return -1;
      }
    }
    lang_tokens_free(tokens);
  }
  return 0;
}

static int collect_occurrences(LspSession *s,
                               const WorkspaceIndex *idx,
                               const LspDoc *doc,
                               const LangToken *tokens, size_t n_tokens,
                               const ResolvedSymbol *target,
                               const char *name, size_t name_len,
                               int include_decl, LspOccList *out) {
  occs_init(out);
  int rc;
  if (target->top_level) {
    rc = collect_workspace_occurrences(s, idx, name, name_len, include_decl,
                                       out);
  } else {
    rc = collect_local_occurrences(doc, tokens, n_tokens, target,
                                   include_decl, out);
  }
  if (rc != 0) {
    occs_free(out);
    return -1;
  }
  if (out->count > 1) {
    qsort(out->items, out->count, sizeof(LspOcc), occ_cmp);
  }
  return 0;
}

typedef struct SymbolQuery {
  LspDoc *doc;
  LangToken *tokens;
  size_t n_tokens;
  LangModule *mod;
  LspDeclList decls;
  WorkspaceIndex idx;
  int have_idx;
  size_t start;
  size_t end;
  const char *name;
  size_t name_len;
  ResolvedSymbol target;
} SymbolQuery;

static void symbol_query_init(SymbolQuery *q) {
  memset(q, 0, sizeof(*q));
  decls_init(&q->decls);
  workspace_index_init(&q->idx);
}

static void symbol_query_free(LspSession *s, SymbolQuery *q) {
  lang_tokens_free(q->tokens);
  lsp_module_release(s, q->mod);
  decls_free(&q->decls);
  if (q->have_idx) {
    workspace_index_free(&q->idx);
  }
  memset(q, 0, sizeof(*q));
}

typedef enum SymbolQueryStatus {
  SYMBOL_QUERY_OK = 0,
  SYMBOL_QUERY_INTERNAL = -1,
  SYMBOL_QUERY_INVALID_PARAMS = -2,
  SYMBOL_QUERY_NOT_FOUND = -3,
  SYMBOL_QUERY_UNRESOLVED = -4,
  SYMBOL_QUERY_AMBIGUOUS = -5
} SymbolQueryStatus;

static SymbolQueryStatus symbol_query_resolve(LspSession *s,
                                              const JsonValue *params,
                                              SymbolQuery *q) {
  symbol_query_init(q);
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return SYMBOL_QUERY_INVALID_PARAMS;
  }
  long long line = 0;
  long long character = 0;
  if (get_position(params, &line, &character) != 0) {
    return SYMBOL_QUERY_INVALID_PARAMS;
  }
  q->doc = session_find_doc(s, uri);
  if (q->doc == NULL) {
    return SYMBOL_QUERY_NOT_FOUND;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  if (lang_lex_buffer(q->doc->text, q->doc->len, q->doc->uri, &q->tokens,
                      &q->n_tokens, &diag) != 0) {
    return SYMBOL_QUERY_NOT_FOUND;
  }
  if (!find_ident_at(q->doc->text, q->doc->len, line, character, &q->start,
                     &q->end)) {
    symbol_query_free(s, q);
    return SYMBOL_QUERY_NOT_FOUND;
  }
  if (!find_ident_token_exact(q->tokens, q->n_tokens, q->start, q->end)) {
    symbol_query_free(s, q);
    return SYMBOL_QUERY_NOT_FOUND;
  }
  int parse_ok = 0;
  q->mod = parse_doc(s, q->doc, &parse_ok);
  if (!parse_ok) {
    symbol_query_free(s, q);
    return SYMBOL_QUERY_NOT_FOUND;
  }
  if (collect_doc_decls(q->mod, q->doc->text, q->doc->len, q->tokens,
                        q->n_tokens, &q->decls) != 0) {
    symbol_query_free(s, q);
    return SYMBOL_QUERY_INTERNAL;
  }
  if (workspace_index_build(s, &q->idx) != 0) {
    symbol_query_free(s, q);
    return SYMBOL_QUERY_INTERNAL;
  }
  q->have_idx = 1;
  q->name = q->doc->text + q->start;
  q->name_len = q->end - q->start;
  ResolveStatus rs =
      resolve_symbol(q->doc->text, q->doc->len, &q->decls, &q->idx,
                     q->start, q->end, q->name, q->name_len, &q->target);
  if (rs == RESOLVE_NONE) {
    symbol_query_free(s, q);
    return SYMBOL_QUERY_UNRESOLVED;
  }
  if (rs == RESOLVE_AMBIGUOUS) {
    symbol_query_free(s, q);
    return SYMBOL_QUERY_AMBIGUOUS;
  }
  return SYMBOL_QUERY_OK;
}

static int get_include_declaration(const JsonValue *params, int *out) {
  *out = 1;
  JsonValue *ctx = json_get(params, "context");
  if (ctx == NULL) {
    return 0;
  }
  if (ctx->type != JSON_OBJECT) {
    return -1;
  }
  JsonValue *inc = json_get(ctx, "includeDeclaration");
  if (inc == NULL) {
    return 0;
  }
  if (inc->type != JSON_BOOL) {
    return -1;
  }
  *out = inc->as.boolean ? 1 : 0;
  return 0;
}

static int append_location_array(StrBuf *sb, const LspOccList *occs) {
  if (sb_putc(sb, '[') != 0) {
    return -1;
  }
  for (size_t i = 0; i < occs->count; i++) {
    const LspOcc *o = &occs->items[i];
    if (i > 0 && sb_putc(sb, ',') != 0) {
      return -1;
    }
    if (sb_puts(sb, "{\"uri\":") != 0 || json_append_cstr(sb, o->uri) != 0 ||
        sb_puts(sb, ",\"range\":") != 0 ||
        append_offset_range(sb, o->text, o->text_len, o->offset,
                            (size_t)o->offset + o->length) != 0 ||
        sb_putc(sb, '}') != 0) {
      return -1;
    }
  }
  return sb_putc(sb, ']');
}

static int handle_references(LspSession *s, const JsonValue *params,
                             const JsonValue *id, MsgList *out) {
  int include_decl = 1;
  if (get_include_declaration(params, &include_decl) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  SymbolQuery q;
  SymbolQueryStatus st = symbol_query_resolve(s, params, &q);
  if (st == SYMBOL_QUERY_INVALID_PARAMS) {
    return push_error(out, id, -32602, "Invalid params");
  }
  if (st == SYMBOL_QUERY_INTERNAL) {
    return -1;
  }
  if (st != SYMBOL_QUERY_OK) {
    return push_result_null(out, id);
  }
  LspOccList occs;
  if (collect_occurrences(s, &q.idx, q.doc, q.tokens, q.n_tokens, &q.target,
                          q.name, q.name_len, include_decl, &occs) != 0) {
    symbol_query_free(s, &q);
    return -1;
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 || append_location_array(&sb, &occs) != 0 ||
      sb_putc(&sb, '}') != 0) {
    goto done;
  }
  ok = 1;
done:
  occs_free(&occs);
  symbol_query_free(s, &q);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int handle_prepare_rename(LspSession *s, const JsonValue *params,
                                 const JsonValue *id, MsgList *out) {
  SymbolQuery q;
  SymbolQueryStatus st = symbol_query_resolve(s, params, &q);
  if (st == SYMBOL_QUERY_INVALID_PARAMS) {
    return push_error(out, id, -32602, "Invalid params");
  }
  if (st == SYMBOL_QUERY_INTERNAL) {
    return -1;
  }
  if (st != SYMBOL_QUERY_OK) {
    return push_result_null(out, id);
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 ||
      append_offset_range(&sb, q.doc->text, q.doc->len, q.start, q.end) !=
          0 ||
      sb_putc(&sb, '}') != 0) {
    goto done;
  }
  ok = 1;
done:
  symbol_query_free(s, &q);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static const char *const kBuiltinTypeNames[] = {
    "void", "bool", "i8",  "i16", "i32", "i64", "u8",   "u16",
    "u32",  "u64",  "f32", "f64", "str", "isize", "usize", "Box",
    "ptr",  "chan", "mutex", "atomic", "rwlock", "Task"};

static int is_builtin_type_name(const char *name, size_t len) {
  for (size_t i = 0; i < sizeof(kBuiltinTypeNames) / sizeof(kBuiltinTypeNames[0]);
       i++) {
    const char *b = kBuiltinTypeNames[i];
    if (strlen(b) == len && memcmp(b, name, len) == 0) {
      return 1;
    }
  }
  return 0;
}

static int valid_new_identifier(const char *name, size_t len) {
  if (len == 0 || len > UINT32_MAX) {
    return 0;
  }
  if (!is_ident_start((unsigned char)name[0])) {
    return 0;
  }
  for (size_t i = 1; i < len; i++) {
    if (!is_ident_char((unsigned char)name[i])) {
      return 0;
    }
  }
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  LangDiag diag;
  lang_diag_init(&diag);
  if (lang_lex_buffer(name, len, "<rename>", &tokens, &n_tokens, &diag) !=
      0) {
    return 0;
  }
  int ok = (n_tokens == 2 && tokens[0].kind == LANG_TOK_IDENT &&
            tokens[0].offset == 0 && (size_t)tokens[0].length == len &&
            tokens[1].kind == LANG_TOK_EOF);
  lang_tokens_free(tokens);
  if (!ok) {
    return 0;
  }
  return !is_builtin_type_name(name, len);
}

static int rename_target_safe(const SymbolQuery *q, const char *new_name,
                              size_t new_name_len) {
  if (new_name_len == q->name_len &&
      memcmp(new_name, q->name, new_name_len) == 0) {
    return 1;
  }
  if (workspace_count_symbols_named(&q->idx, new_name, new_name_len) > 0) {
    return 0;
  }
  for (size_t i = 0; i < q->decls.count; i++) {
    const LspDecl *d = &q->decls.items[i];
    if (!decl_has_name(d, q->doc->text, new_name, new_name_len)) {
      continue;
    }
    if (q->target.top_level) {
      if (d->top_level) {
        return 0;
      }
      continue;
    }
    if (d->top_level) {
      return 0;
    }
    int overlap = q->target.scope_start < d->scope_end &&
                  d->scope_start < q->target.scope_end;
    if (overlap) {
      return 0;
    }
  }
  return 1;
}

static int build_workspace_edit(StrBuf *sb, const JsonValue *id,
                                const LspOccList *occs, const char *new_name,
                                size_t new_name_len) {
  if (response_head(sb, id) != 0 || sb_puts(sb, "{\"changes\":{") != 0) {
    return -1;
  }
  size_t i = 0;
  int first_group = 1;
  while (i < occs->count) {
    const char *uri = occs->items[i].uri;
    size_t j = i;
    while (j < occs->count && strcmp(occs->items[j].uri, uri) == 0) {
      j++;
    }
    if (!first_group && sb_putc(sb, ',') != 0) {
      return -1;
    }
    first_group = 0;
    if (json_append_cstr(sb, uri) != 0 || sb_puts(sb, ":[") != 0) {
      return -1;
    }
    for (size_t k = i; k < j; k++) {
      const LspOcc *o = &occs->items[k];
      if (k > i && sb_putc(sb, ',') != 0) {
        return -1;
      }
      if (sb_puts(sb, "{\"range\":") != 0 ||
          append_offset_range(sb, o->text, o->text_len, o->offset,
                              (size_t)o->offset + o->length) != 0 ||
          sb_puts(sb, ",\"newText\":") != 0 ||
          json_append_string(sb, new_name, new_name_len) != 0 ||
          sb_putc(sb, '}') != 0) {
        return -1;
      }
    }
    if (sb_putc(sb, ']') != 0) {
      return -1;
    }
    i = j;
  }
  return sb_puts(sb, "}}}");
}

static int handle_rename(LspSession *s, const JsonValue *params,
                         const JsonValue *id, MsgList *out) {
  const char *new_name = NULL;
  size_t new_name_len = 0;
  JsonValue *nv = json_get(params, "newName");
  if (nv == NULL || nv->type != JSON_STRING) {
    return push_error(out, id, -32602, "Invalid params");
  }
  new_name = json_as_string(nv, &new_name_len);
  if (new_name == NULL) {
    return push_error(out, id, -32602, "Invalid params");
  }
  if (!valid_new_identifier(new_name, new_name_len)) {
    return push_error(out, id, -32602, "Invalid identifier");
  }
  SymbolQuery q;
  SymbolQueryStatus st = symbol_query_resolve(s, params, &q);
  if (st == SYMBOL_QUERY_INVALID_PARAMS) {
    return push_error(out, id, -32602, "Invalid params");
  }
  if (st == SYMBOL_QUERY_INTERNAL) {
    return -1;
  }
  if (st != SYMBOL_QUERY_OK) {
    return push_error(out, id, -32602, "Cannot rename symbol");
  }
  if (!rename_target_safe(&q, new_name, new_name_len)) {
    symbol_query_free(s, &q);
    return push_error(out, id, -32602, "Rename conflict");
  }
  LspOccList occs;
  if (collect_occurrences(s, &q.idx, q.doc, q.tokens, q.n_tokens, &q.target,
                          q.name, q.name_len, 1, &occs) != 0) {
    symbol_query_free(s, &q);
    return -1;
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (build_workspace_edit(&sb, id, &occs, new_name, new_name_len) != 0) {
    goto done;
  }
  ok = 1;
done:
  occs_free(&occs);
  symbol_query_free(s, &q);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- semantic tokens ------------------------------------------------- */

typedef struct SemTok {
  uint32_t offset;
  uint32_t length;
  int type;
  int mods;
} SemTok;

typedef struct SemTokList {
  SemTok *items;
  size_t count;
  size_t cap;
} SemTokList;

static void semtok_init(SemTokList *l) {
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static void semtok_free(SemTokList *l) {
  free(l->items);
  l->items = NULL;
  l->count = 0;
  l->cap = 0;
}

static int semtok_push(SemTokList *l, uint32_t offset, uint32_t length,
                       int type, int mods) {
  if (length == 0) {
    return 0;
  }
  if (l->count == l->cap) {
    size_t ncap = l->cap == 0 ? 64u : l->cap * 2u;
    if (ncap > SIZE_MAX / sizeof(SemTok)) {
      return -1;
    }
    SemTok *grown = (SemTok *)realloc(l->items, ncap * sizeof(SemTok));
    if (grown == NULL) {
      return -1;
    }
    l->items = grown;
    l->cap = ncap;
  }
  SemTok *t = &l->items[l->count++];
  t->offset = offset;
  t->length = length;
  t->type = type;
  t->mods = mods;
  return 0;
}

static int semtok_cmp(const void *pa, const void *pb) {
  const SemTok *a = (const SemTok *)pa;
  const SemTok *b = (const SemTok *)pb;
  if (a->offset != b->offset) {
    return a->offset < b->offset ? -1 : 1;
  }
  if (a->length != b->length) {
    return a->length < b->length ? -1 : 1;
  }
  if (a->type != b->type) {
    return a->type < b->type ? -1 : 1;
  }
  return 0;
}

static int token_in_import_path(const LangModule *mod, uint32_t offset) {
  if (mod == NULL) {
    return 0;
  }
  for (size_t i = 0; i < mod->n_imports; i++) {
    const LangSpan *sp = &mod->imports[i].path.span;
    if (offset >= sp->offset && offset < sp->offset + sp->length) {
      return 1;
    }
  }
  return 0;
}

static int classify_ident(const char *src, size_t src_len,
                          const LspDeclList *decls, const LangModule *mod,
                          uint32_t offset, uint32_t length, int *out_type,
                          int *out_mods) {
  (void)src_len;
  const LspDecl *d = decls_find_at(decls, offset, length);
  if (d != NULL) {
    *out_type = d->token_type;
    *out_mods = d->mods;
    return 0;
  }
  const char *name = src + offset;
  size_t name_len = length;
  *out_mods = 0;
  if (token_in_import_path(mod, offset)) {
    *out_type = LSP_TOKEN_NAMESPACE;
    return 0;
  }
  if (ident_preceded_by_dot(src, offset) &&
      decls_have_type_named(decls, src, name, name_len, LSP_TOKEN_PROPERTY)) {
    *out_type = LSP_TOKEN_PROPERTY;
    return 0;
  }
  if (ident_preceded_by_double_colon(src, offset) &&
      decls_have_type_named(decls, src, name, name_len,
                            LSP_TOKEN_ENUM_MEMBER)) {
    *out_type = LSP_TOKEN_ENUM_MEMBER;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len, LSP_TOKEN_FUNCTION)) {
    *out_type = LSP_TOKEN_FUNCTION;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len, LSP_TOKEN_STRUCT)) {
    *out_type = LSP_TOKEN_STRUCT;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len, LSP_TOKEN_ENUM)) {
    *out_type = LSP_TOKEN_ENUM;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len,
                            LSP_TOKEN_INTERFACE)) {
    *out_type = LSP_TOKEN_INTERFACE;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len, LSP_TOKEN_TYPE)) {
    *out_type = LSP_TOKEN_TYPE;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len,
                            LSP_TOKEN_TYPE_PARAMETER)) {
    *out_type = LSP_TOKEN_TYPE_PARAMETER;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len,
                            LSP_TOKEN_PARAMETER)) {
    *out_type = LSP_TOKEN_PARAMETER;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len, LSP_TOKEN_PROPERTY)) {
    *out_type = LSP_TOKEN_PROPERTY;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len,
                            LSP_TOKEN_ENUM_MEMBER)) {
    *out_type = LSP_TOKEN_ENUM_MEMBER;
    return 0;
  }
  if (decls_have_type_named(decls, src, name, name_len, LSP_TOKEN_VARIABLE)) {
    *out_type = LSP_TOKEN_VARIABLE;
    return 0;
  }
  if (is_builtin_type_name(name, name_len)) {
    *out_type = LSP_TOKEN_TYPE;
    return 0;
  }
  *out_type = LSP_TOKEN_VARIABLE;
  return 0;
}

static int classify_token(const char *src, size_t src_len,
                          const LspDeclList *decls, const LangModule *mod,
                          const LangToken *t, int *out_type, int *out_mods) {
  *out_mods = 0;
  if (t->kind == LANG_TOK_IDENT) {
    return classify_ident(src, src_len, decls, mod, t->offset, t->length,
                          out_type, out_mods);
  }
  if (t->kind >= LANG_TOK_KW_FN && t->kind <= LANG_TOK_KW_WHERE) {
    *out_type = LSP_TOKEN_KEYWORD;
    return 0;
  }
  if (t->kind == LANG_TOK_INT || t->kind == LANG_TOK_FLOAT) {
    *out_type = LSP_TOKEN_NUMBER;
    return 0;
  }
  if (t->kind == LANG_TOK_STRING) {
    *out_type = LSP_TOKEN_STRING;
    return 0;
  }
  if (t->kind >= LANG_TOK_PLUS && t->kind <= LANG_TOK_QUESTIONQUESTION) {
    *out_type = LSP_TOKEN_OPERATOR;
    return 0;
  }
  *out_type = -1;
  return 0;
}

static int scan_comment_gap(const char *src, size_t gap_start,
                            size_t gap_end, SemTokList *out) {
  size_t p = gap_start;
  while (p < gap_end) {
    if (src[p] != '/' || p + 1u >= gap_end) {
      p++;
      continue;
    }
    char n = src[p + 1u];
    if (n == '/') {
      size_t start = p;
      p += 2u;
      while (p < gap_end && src[p] != '\n' && src[p] != '\r') {
        p++;
      }
      if (p > start && start <= UINT32_MAX && p - start <= UINT32_MAX) {
        if (semtok_push(out, (uint32_t)start, (uint32_t)(p - start),
                        LSP_TOKEN_COMMENT, 0) != 0) {
          return -1;
        }
      }
      continue;
    }
    if (n == '*') {
      size_t start = p;
      p += 2u;
      unsigned depth = 1;
      while (p < gap_end && depth > 0) {
        if (p + 1u < gap_end && src[p] == '/' && src[p + 1u] == '*') {
          depth++;
          p += 2u;
        } else if (p + 1u < gap_end && src[p] == '*' && src[p + 1u] == '/') {
          depth--;
          p += 2u;
        } else {
          p++;
        }
      }
      if (p > start && start <= UINT32_MAX && p - start <= UINT32_MAX) {
        if (semtok_push(out, (uint32_t)start, (uint32_t)(p - start),
                        LSP_TOKEN_COMMENT, 0) != 0) {
          return -1;
        }
      }
      continue;
    }
    p++;
  }
  return 0;
}

static int add_comment_gap_tokens(const char *src, size_t src_len,
                                  const LangToken *tokens, size_t n_tokens,
                                  SemTokList *out) {
  size_t prev = 0;
  for (size_t i = 0; i < n_tokens; i++) {
    const LangToken *t = &tokens[i];
    size_t start = t->offset;
    if (start > src_len) {
      start = src_len;
    }
    if (start > prev) {
      if (scan_comment_gap(src, prev, start, out) != 0) {
        return -1;
      }
    }
    size_t end = start + (size_t)t->length;
    if (end > src_len) {
      end = src_len;
    }
    if (end > prev) {
      prev = end;
    }
  }
  if (prev < src_len) {
    if (scan_comment_gap(src, prev, src_len, out) != 0) {
      return -1;
    }
  }
  return 0;
}

static int collect_semantic_tokens(LspSession *s, LspDoc *doc,
                                   SemTokList *list) {
  semtok_init(list);
  if (lsp_cancelled(s)) {
    return -1;
  }
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  LangDiag diag;
  lang_diag_init(&diag);
  if (lang_lex_buffer(doc->text, doc->len, doc->uri, &tokens, &n_tokens,
                      &diag) != 0) {
    return 1;
  }
  if (lsp_cancelled(s)) {
    lang_tokens_free(tokens);
    return -1;
  }
  int parse_ok = 0;
  LangModule *mod = parse_doc(s, doc, &parse_ok);
  if (lsp_cancelled(s)) {
    lang_tokens_free(tokens);
    lsp_module_release(s, mod);
    return -1;
  }
  LspDeclList decls;
  decls_init(&decls);
  if (parse_ok) {
    if (collect_doc_decls(mod, doc->text, doc->len, tokens, n_tokens,
                          &decls) != 0) {
      lang_tokens_free(tokens);
      lsp_module_release(s, mod);
      return -1;
    }
  }
  int fail = 0;
  for (size_t i = 0; i < n_tokens && !fail; i++) {
    if (lsp_cancelled(s)) {
      fail = 1;
      break;
    }
    const LangToken *t = &tokens[i];
    if (t->kind == LANG_TOK_EOF || t->length == 0) {
      continue;
    }
    int type = -1;
    int mods = 0;
    if (classify_token(doc->text, doc->len, &decls,
                       parse_ok ? mod : NULL, t, &type, &mods) != 0) {
      fail = 1;
      break;
    }
    if (type < 0) {
      continue;
    }
    if (semtok_push(list, t->offset, t->length, type, mods) != 0) {
      fail = 1;
    }
  }
  if (!fail &&
      add_comment_gap_tokens(doc->text, doc->len, tokens, n_tokens, list) !=
          0) {
    fail = 1;
  }
  if (!fail && list->count > 1) {
    qsort(list->items, list->count, sizeof(SemTok), semtok_cmp);
  }
  decls_free(&decls);
  lang_tokens_free(tokens);
  lsp_module_release(s, mod);
  return fail ? -1 : 0;
}

typedef struct SemIntData {
  long long *vals;
  size_t count;
  size_t cap;
} SemIntData;

static void semint_init(SemIntData *d) {
  d->vals = NULL;
  d->count = 0;
  d->cap = 0;
}

static void semint_free(SemIntData *d) {
  free(d->vals);
  d->vals = NULL;
  d->count = 0;
  d->cap = 0;
}

static int semint_push(SemIntData *d, long long v) {
  if (d->count == d->cap) {
    size_t ncap = d->cap == 0 ? 128u : d->cap * 2u;
    if (ncap > SIZE_MAX / sizeof(long long)) {
      return -1;
    }
    long long *grown =
        (long long *)realloc(d->vals, ncap * sizeof(long long));
    if (grown == NULL) {
      return -1;
    }
    d->vals = grown;
    d->cap = ncap;
  }
  d->vals[d->count++] = v;
  return 0;
}

static int semint_push_segment(SemIntData *d, long long line, long long ch,
                               long long length, int type, int mods,
                               long long *prev_line, long long *prev_char) {
  if (length <= 0) {
    return length < 0 ? -1 : 0;
  }
  if (line < 0 || ch < 0) {
    return -1;
  }
  long long delta_line = line - *prev_line;
  if (delta_line < 0) {
    return -1;
  }
  long long delta_char = delta_line == 0 ? ch - *prev_char : ch;
  if (delta_char < 0) {
    return -1;
  }
  if (semint_push(d, delta_line) != 0 ||
      semint_push(d, delta_char) != 0 ||
      semint_push(d, length) != 0 || semint_push(d, (long long)type) != 0 ||
      semint_push(d, (long long)mods) != 0) {
    return -1;
  }
  *prev_line = line;
  *prev_char = ch;
  return 0;
}

/* Encode sorted semantic tokens into the flat LSP integer stream. When
 * `clipped` is nonzero only the byte range [clip_start, clip_end) is emitted,
 * clipping token segments at the range boundaries. */
static int encode_sem_tokens(LspSession *s, const char *src, size_t src_len,
                             const SemTok *items, size_t count, int clipped,
                             size_t clip_start, size_t clip_end,
                             SemIntData *out) {
  semint_init(out);
  long long prev_line = 0;
  long long prev_char = 0;
  for (size_t i = 0; i < count; i++) {
    if (lsp_cancelled(s)) {
      semint_free(out);
      return -1;
    }
    const SemTok *t = &items[i];
    size_t start = (size_t)t->offset;
    size_t end = start + (size_t)t->length;
    if (clipped) {
      if (end <= clip_start || start >= clip_end) {
        continue;
      }
      if (start < clip_start) {
        start = clip_start;
      }
      if (end > clip_end) {
        end = clip_end;
      }
    } else {
      if (start >= src_len) {
        continue;
      }
      if (end > src_len) {
        end = src_len;
      }
    }
    if (end <= start) {
      continue;
    }
    long long cur_line = 0;
    long long cur_char = 0;
    lsp_pos_from_offset(src, src_len, start, &cur_line, &cur_char);
    size_t p = start;
    while (p < end) {
      size_t line_end = p;
      while (line_end < end && src[line_end] != '\n' &&
             src[line_end] != '\r') {
        line_end++;
      }
      if (line_end > p) {
        size_t seg_len = line_end - p;
        uint32_t units = lang_lsp_utf16_col(src + p, seg_len, UINT32_MAX);
        if (semint_push_segment(out, cur_line, cur_char, (long long)units,
                                t->type, t->mods, &prev_line,
                                &prev_char) != 0) {
          semint_free(out);
          return -1;
        }
        cur_char += (long long)units;
      }
      if (line_end >= end) {
        break;
      }
      size_t next = line_end + 1u;
      if (src[line_end] == '\r' && next < end && src[next] == '\n') {
        next++;
      }
      p = next;
      cur_line++;
      cur_char = 0;
    }
  }
  return 0;
}

static int append_sem_data_array(StrBuf *sb, const SemIntData *d) {
  if (sb_putc(sb, '[') != 0) {
    return -1;
  }
  for (size_t i = 0; i < d->count; i++) {
    if (i > 0 && sb_putc(sb, ',') != 0) {
      return -1;
    }
    if (sb_printf(sb, "%lld", d->vals[i]) != 0) {
      return -1;
    }
  }
  return sb_putc(sb, ']');
}

/* Deterministic result id derived from the encoded semantic-token stream.
 * Equal streams always produce equal ids across runs and sessions. */
static char *sem_result_id_for(const SemIntData *data) {
  uint64_t hash = 1469598103934665603ULL;
  for (size_t i = 0; i < data->count; i++) {
    uint64_t v = (uint64_t)data->vals[i];
    for (int b = 0; b < 8; b++) {
      hash ^= (v >> (unsigned)(b * 8)) & 0xFFu;
      hash *= 1099511628211ULL;
    }
  }
  char buf[64];
  int n = snprintf(buf, sizeof(buf), "lang-sem-%zu-%016llx", data->count,
                   (unsigned long long)hash);
  if (n < 0 || (size_t)n >= sizeof(buf)) {
    return NULL;
  }
  return dup_bytes(buf, (size_t)n);
}

static int doc_sem_cache_store(LspDoc *doc, const char *result_id,
                               const SemIntData *data) {
  char *rid = dup_bytes(result_id, strlen(result_id));
  if (rid == NULL) {
    return -1;
  }
  long long *vals = NULL;
  if (data->count > 0) {
    if (data->count > SIZE_MAX / sizeof(long long)) {
      free(rid);
      return -1;
    }
    vals = (long long *)malloc(data->count * sizeof(long long));
    if (vals == NULL) {
      free(rid);
      return -1;
    }
    memcpy(vals, data->vals, data->count * sizeof(long long));
  }
  doc_sem_cache_clear(doc);
  doc->sem_data = vals;
  doc->sem_count = data->count;
  doc->sem_result_id = rid;
  return 0;
}

static int handle_semantic_tokens_full(LspSession *s, const JsonValue *params,
                                       const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return push_result_null(out, id);
  }
  SemTokList list;
  int collect = collect_semantic_tokens(s, doc, &list);
  if (collect > 0) {
    semtok_free(&list);
    return push_result_null(out, id);
  }
  if (collect < 0) {
    semtok_free(&list);
    return -1;
  }
  SemIntData data;
  if (encode_sem_tokens(s, doc->text, doc->len, list.items, list.count, 0, 0u,
                        0u, &data) != 0) {
    semtok_free(&list);
    return -1;
  }
  if (lsp_cancelled(s)) {
    semint_free(&data);
    semtok_free(&list);
    return -1;
  }
  char *result_id = sem_result_id_for(&data);
  if (result_id == NULL || doc_sem_cache_store(doc, result_id, &data) != 0) {
    free(result_id);
    semint_free(&data);
    semtok_free(&list);
    return -1;
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 ||
      sb_puts(&sb, "{\"resultId\":") != 0 ||
      json_append_cstr(&sb, result_id) != 0 ||
      sb_puts(&sb, ",\"data\":") != 0 ||
      append_sem_data_array(&sb, &data) != 0 || sb_puts(&sb, "}}") != 0) {
    goto done;
  }
  ok = 1;
done:
  free(result_id);
  semint_free(&data);
  semtok_free(&list);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int append_sem_delta_edit(StrBuf *sb, size_t start, size_t delete_count,
                                 const long long *vals, size_t val_count) {
  if (sb_puts(sb, "{\"start\":") != 0 ||
      sb_printf(sb, "%zu", start) != 0 ||
      sb_puts(sb, ",\"deleteCount\":") != 0 ||
      sb_printf(sb, "%zu", delete_count) != 0 ||
      sb_puts(sb, ",\"data\":[") != 0) {
    return -1;
  }
  for (size_t i = 0; i < val_count; i++) {
    if (i > 0 && sb_putc(sb, ',') != 0) {
      return -1;
    }
    if (sb_printf(sb, "%lld", vals[i]) != 0) {
      return -1;
    }
  }
  return sb_puts(sb, "]}");
}

static int handle_semantic_tokens_delta(LspSession *s,
                                        const JsonValue *params,
                                        const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  const char *previous = json_as_cstr(json_get(params, "previousResultId"),
                                      NULL);
  if (previous == NULL || previous[0] == '\0') {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return push_result_null(out, id);
  }
  SemTokList list;
  int collect = collect_semantic_tokens(s, doc, &list);
  if (collect > 0) {
    semtok_free(&list);
    return push_result_null(out, id);
  }
  if (collect < 0) {
    semtok_free(&list);
    return -1;
  }
  SemIntData data;
  if (encode_sem_tokens(s, doc->text, doc->len, list.items, list.count, 0, 0u,
                        0u, &data) != 0) {
    semtok_free(&list);
    return -1;
  }
  char *result_id = sem_result_id_for(&data);
  if (result_id == NULL) {
    semint_free(&data);
    semtok_free(&list);
    return -1;
  }
  int have_prev =
      doc->sem_result_id != NULL && strcmp(doc->sem_result_id, previous) == 0;
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (!have_prev) {
    /* Unknown or stale previousResultId: return a complete token stream. */
    if (response_head(&sb, id) != 0 ||
        sb_puts(&sb, "{\"resultId\":") != 0 ||
        json_append_cstr(&sb, result_id) != 0 ||
        sb_puts(&sb, ",\"data\":") != 0 ||
        append_sem_data_array(&sb, &data) != 0 || sb_puts(&sb, "}}") != 0) {
      goto done;
    }
  } else {
    size_t old_count = doc->sem_count;
    const long long *old_vals = doc->sem_data;
    size_t prefix = 0;
    while (prefix < old_count && prefix < data.count &&
           old_vals[prefix] == data.vals[prefix]) {
      prefix++;
    }
    size_t suffix = 0;
    while (suffix < old_count - prefix &&
           suffix < data.count - prefix &&
           old_vals[old_count - 1u - suffix] ==
               data.vals[data.count - 1u - suffix]) {
      suffix++;
    }
    size_t delete_count = old_count - prefix - suffix;
    size_t insert_count = data.count - prefix - suffix;
    if (response_head(&sb, id) != 0 ||
        sb_puts(&sb, "{\"resultId\":") != 0 ||
        json_append_cstr(&sb, result_id) != 0 ||
        sb_puts(&sb, ",\"edits\":[") != 0) {
      goto done;
    }
    if (delete_count > 0 || insert_count > 0) {
      if (append_sem_delta_edit(&sb, prefix, delete_count,
                                insert_count > 0 ? data.vals + prefix : NULL,
                                insert_count) != 0) {
        goto done;
      }
    }
    if (sb_puts(&sb, "]}}") != 0) {
      goto done;
    }
  }
  if (lsp_cancelled(s) || doc_sem_cache_store(doc, result_id, &data) != 0) {
    goto done;
  }
  ok = 1;
done:
  free(result_id);
  semint_free(&data);
  semtok_free(&list);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static int handle_semantic_tokens_range(LspSession *s, const JsonValue *params,
                                        const JsonValue *id, MsgList *out) {
  const char *uri = NULL;
  if (get_td_uri(params, &uri) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  long long sl = 0, sc = 0, el = 0, ec = 0;
  if (get_range_params(params, &sl, &sc, &el, &ec) != 0) {
    return push_error(out, id, -32602, "Invalid params");
  }
  LspDoc *doc = session_find_doc(s, uri);
  if (doc == NULL) {
    return push_result_null(out, id);
  }
  SemTokList list;
  int collect = collect_semantic_tokens(s, doc, &list);
  if (collect > 0) {
    semtok_free(&list);
    return push_result_null(out, id);
  }
  if (collect < 0) {
    semtok_free(&list);
    return -1;
  }
  size_t start_off = lsp_offset_from_pos(doc->text, doc->len, sl, sc);
  size_t end_off = lsp_offset_from_pos(doc->text, doc->len, el, ec);
  if (end_off < start_off) {
    end_off = start_off;
  }
  SemIntData data;
  if (encode_sem_tokens(s, doc->text, doc->len, list.items, list.count, 1,
                        start_off, end_off, &data) != 0) {
    semtok_free(&list);
    return -1;
  }
  StrBuf sb;
  sb_init(&sb);
  int ok = 0;
  if (response_head(&sb, id) != 0 ||
      sb_puts(&sb, "{\"data\":") != 0 ||
      append_sem_data_array(&sb, &data) != 0 || sb_puts(&sb, "}}") != 0) {
    goto done;
  }
  ok = 1;
done:
  semint_free(&data);
  semtok_free(&list);
  if (!ok) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

/* ---- JSON-RPC dispatch ----------------------------------------------- */

static int push_trace(LspSession *s, MsgList *out, const char *method,
                      int has_id, const JsonValue *params) {
  if (s->trace_level <= 0) {
    return 0;
  }
  StrBuf msg;
  sb_init(&msg);
  if (sb_puts(&msg, "lsp ") != 0 ||
      sb_puts(&msg, has_id ? "request " : "notification ") != 0 ||
      sb_puts(&msg, method != NULL ? method : "") != 0) {
    sb_free(&msg);
    return -1;
  }
  StrBuf sb;
  sb_init(&sb);
  if (sb_puts(&sb,
              "{\"jsonrpc\":\"2.0\",\"method\":\"$/logTrace\","
              "\"params\":{\"message\":") != 0 ||
      json_append_string(&sb, msg.data != NULL ? msg.data : "", msg.len) !=
          0) {
    sb_free(&msg);
    sb_free(&sb);
    return -1;
  }
  sb_free(&msg);
  if (s->trace_level >= 2) {
    StrBuf pv;
    sb_init(&pv);
    int ok = 0;
    if (params == NULL) {
      ok = sb_puts(&pv, "null") == 0;
    } else {
      ok = json_write_value(&pv, params) == 0;
    }
    if (!ok ||
        sb_puts(&sb, ",\"verbose\":") != 0 ||
        json_append_string(&sb, pv.data != NULL ? pv.data : "", pv.len) !=
            0) {
      sb_free(&pv);
      sb_free(&sb);
      return -1;
    }
    sb_free(&pv);
  }
  if (sb_puts(&sb, "}}") != 0) {
    sb_free(&sb);
    return -1;
  }
  return msglist_push(out, sb_take(&sb));
}

static void apply_trace_config(LspSession *s, const JsonValue *params) {
  JsonValue *settings = json_get(params, "settings");
  if (settings == NULL || settings->type != JSON_OBJECT) {
    return;
  }
  JsonValue *tv = NULL;
  JsonValue *lang = json_get(settings, "lang");
  if (lang != NULL && lang->type == JSON_OBJECT) {
    tv = json_get(lang, "trace");
  }
  if (tv == NULL) {
    tv = json_get(settings, "trace");
  }
  if (tv != NULL) {
    int level = trace_level_from_cstr(json_as_cstr(tv, NULL));
    if (level >= 0) {
      s->trace_level = level;
    }
  }
}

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

  if (lsp_cancelled(s)) {
    json_free(root);
    return 0;
  }

  if (s->trace_level > 0) {
    const char *trace_method = json_as_cstr(mv, NULL);
    if (push_trace(s, out, trace_method, has_id, params) != 0) {
      json_free(root);
      return -1;
    }
  }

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

  if (json_is_str(mv, "$/cancelRequest")) {
    /* Requests are handled atomically in arrival order, so a cancellation
     * notification can never interrupt an in-flight request. Valid and
     * malformed cancellations are accepted silently with no state change. */
    if (has_id) {
      rc = push_error(out, idv, -32601, "Method not found");
    }
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "$/setTrace")) {
    if (params != NULL && params->type == JSON_OBJECT) {
      int level =
          trace_level_from_cstr(json_as_cstr(json_get(params, "value"), NULL));
      if (level >= 0) {
        s->trace_level = level;
      }
    }
    if (has_id) {
      rc = push_result_null(out, idv);
    }
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "workspace/didChangeConfiguration")) {
    apply_trace_config(s, params);
    if (has_id) {
      rc = push_result_null(out, idv);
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
    if (s->async_mode && s->runtime != NULL) {
      runtime_cancel_all_diags(s->runtime);
    }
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
  if (json_is_str(mv, "completionItem/resolve")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_completion_resolve(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/signatureHelp")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_signature_help(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/codeAction")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_code_action(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/references")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_references(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/prepareRename")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_prepare_rename(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/rename")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_rename(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/semanticTokens/full")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_semantic_tokens_full(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/semanticTokens/range")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_semantic_tokens_range(s, params, idv, out);
    json_free(root);
    return rc;
  }
  if (json_is_str(mv, "textDocument/semanticTokens/full/delta")) {
    if (!has_id) {
      json_free(root);
      return 0;
    }
    rc = handle_semantic_tokens_delta(s, params, idv, out);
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

typedef struct WorkerArgs {
  LspSession *session;
  LspRuntime *runtime;
  int out_fd;
} WorkerArgs;

static int write_message_list(int fd, MsgList *out) {
  for (size_t i = 0; i < out->count; i++) {
    if (write_frame(fd, out->items[i], strlen(out->items[i])) != 0) {
      return -1;
    }
  }
  return 0;
}

static void *lsp_worker_main(void *arg) {
  WorkerArgs *wa = (WorkerArgs *)arg;
  LspSession *s = wa->session;
  LspRuntime *rt = wa->runtime;
  int out_fd = wa->out_fd;
  int result = 0;

  for (;;) {
    LspJob *job = NULL;
    DiagJob *res = NULL;
    pthread_mutex_lock(&rt->mu);
    for (;;) {
      if (rt->fg_head != NULL) {
        job = rt->fg_head;
        rt->fg_head = job->next;
        if (rt->fg_head == NULL) {
          rt->fg_tail = NULL;
        }
        job->next = NULL;
        rt->active = job;
        break;
      }
      while (rt->res_head != NULL) {
        DiagJob *cand = rt->res_head;
        if (atomic_load_explicit(&cand->cancel.flag,
                                 memory_order_acquire)) {
          rt->res_head = cand->next;
          if (rt->res_head == NULL) {
            rt->res_tail = NULL;
          }
          cand->next = NULL;
          diag_job_free(cand);
          continue;
        }
        res = cand;
        rt->res_head = res->next;
        if (rt->res_head == NULL) {
          rt->res_tail = NULL;
        }
        res->next = NULL;
        break;
      }
      if (res != NULL) {
        break;
      }
      if (rt->reader_eof) {
        if (rt->bg_head == NULL && rt->bg_active == NULL) {
          pthread_mutex_unlock(&rt->mu);
          if (rt->reader_error) {
            result = 1;
          } else {
            result = s->shutdown_seen ? 0 : 1;
          }
          goto done;
        }
      }
      pthread_cond_wait(&rt->cv_worker, &rt->mu);
    }
    if (job != NULL) {
      int pre_cancel = atomic_load_explicit(&job->cancel.flag,
                                            memory_order_acquire);
      pthread_mutex_unlock(&rt->mu);
      MsgList out;
      msglist_init(&out);
      int rc = 0;
      if (!pre_cancel) {
        s->cancel = &job->cancel;
        s->async_mode = 1;
        s->runtime = rt;
        rc = process_message(s, job->body, job->len, &out);
        s->cancel = NULL;
      }
      pthread_mutex_lock(&rt->mu);
      rt->active = NULL;
      int canceled = atomic_load_explicit(&job->cancel.flag,
                                          memory_order_acquire);
      pthread_mutex_unlock(&rt->mu);
      int exit_now = s->exit_requested;
      int exit_code = s->exit_code;
      if (canceled) {
        msglist_free(&out);
        msglist_init(&out);
      }
      int write_failed = 0;
      if (rc != 0) {
        msglist_free(&out);
        if (!canceled) {
          lsp_job_free(job);
          result = 1;
          goto done;
        }
      } else if (write_message_list(out_fd, &out) != 0) {
        write_failed = 1;
      }
      msglist_free(&out);
      lsp_job_free(job);
      if (write_failed) {
        result = 1;
        goto done;
      }
      if (exit_now) {
        result = exit_code;
        goto done;
      }
      continue;
    }
    /* Background diagnostics result, emitted only when no foreground message
     * is pending (foreground FIFO always has priority). */
    pthread_mutex_unlock(&rt->mu);
    int write_failed = 0;
    if (res->result_json != NULL &&
        write_frame(out_fd, res->result_json,
                    strlen(res->result_json)) != 0) {
      write_failed = 1;
    }
    diag_job_free(res);
    if (write_failed) {
      result = 1;
      goto done;
    }
  }

done:
  pthread_mutex_lock(&rt->mu);
  rt->finished = 1;
  rt->result = result;
  pthread_cond_broadcast(&rt->cv_worker);
  pthread_mutex_unlock(&rt->mu);
  return NULL;
}

/* Read one framed message. Returns 0 on message, 1 on clean EOF at a message
 * boundary, -1 on malformed header/truncated body/oversized message/I/O
 * error. */
static int read_one_message(ByteReader *br, StrBuf *line, char **out_body,
                            size_t *out_len) {
  *out_body = NULL;
  *out_len = 0;
  unsigned long long content_length = 0;
  int have_cl = 0;
  int bad_header = 0;
  int saw_header = 0;
  int header_done = 0;
  while (!header_done) {
    int lr = read_header_line(br, line);
    if (lr == 0) {
      return saw_header ? -1 : 1;
    }
    if (lr < 0) {
      return -1;
    }
    saw_header = 1;
    if (line->len == 0) {
      header_done = 1;
      break;
    }
    const char *colon = memchr(line->data, ':', line->len);
    if (colon == NULL) {
      bad_header = 1;
      continue;
    }
    size_t name_len = (size_t)(colon - line->data);
    const char *val = colon + 1;
    size_t val_len = line->len - name_len - 1u;
    if (header_name_is(line->data, name_len, "content-length")) {
      if (parse_content_length(val, val_len, &content_length) != 0) {
        bad_header = 1;
      } else if (content_length > (unsigned long long)LANG_LSP_MAX_MESSAGE) {
        return -1;
      } else {
        have_cl = 1;
      }
    }
  }
  if (bad_header || !have_cl) {
    return -1;
  }
  size_t body_len = (size_t)content_length;
  char *body = (char *)malloc(body_len + 1u);
  if (body == NULL) {
    return -1;
  }
  if (br_read_exact(br, body, body_len) != 0) {
    free(body);
    return -1;
  }
  body[body_len] = '\0';
  *out_body = body;
  *out_len = body_len;
  return 0;
}

typedef struct RawMsg {
  char *body;
  size_t len;
  int is_cancel;
  int is_exit;
  int has_id;
  char *id_key;
  char *cancel_key;
} RawMsg;

static void raw_msg_clear(RawMsg *m) {
  free(m->body);
  free(m->id_key);
  free(m->cancel_key);
  memset(m, 0, sizeof(*m));
}

static char *json_value_key(const JsonValue *v) {
  if (v == NULL) {
    return NULL;
  }
  StrBuf sb;
  sb_init(&sb);
  if (json_write_value(&sb, v) != 0) {
    sb_free(&sb);
    return NULL;
  }
  return sb_take(&sb);
}

static void inspect_message(RawMsg *m) {
  JsonValue *root = NULL;
  if (json_parse(m->body, m->len, &root) != 0 || root == NULL ||
      root->type != JSON_OBJECT) {
    json_free(root);
    return;
  }
  JsonValue *mv = json_get(root, "method");
  if (mv == NULL || mv->type != JSON_STRING) {
    json_free(root);
    return;
  }
  JsonValue *idv = json_get(root, "id");
  m->has_id = (idv != NULL);
  if (m->has_id) {
    m->id_key = json_value_key(idv);
  }
  if (json_is_str(mv, "exit")) {
    m->is_exit = 1;
  }
  if (!m->has_id && json_is_str(mv, "$/cancelRequest")) {
    JsonValue *params = json_get(root, "params");
    JsonValue *cid = json_get(params, "id");
    if (cid != NULL &&
        (cid->type == JSON_NUMBER || cid->type == JSON_STRING)) {
      m->is_cancel = 1;
      m->cancel_key = json_value_key(cid);
    } else {
      /* Malformed cancellation notification: accepted silently, not a
       * cancellable request. It still produces no output. */
      m->is_cancel = 1;
    }
  }
  json_free(root);
}

static int reader_has_more(ByteReader *br, int in_fd) {
  if (br->pos < br->len) {
    return 1;
  }
  struct pollfd pfd;
  pfd.fd = in_fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int pr = poll(&pfd, 1, 0);
  if (pr <= 0) {
    return 0;
  }
  return (pfd.revents & POLLIN) != 0;
}

int lang_lsp_run(int in_fd, int out_fd) {
  LspSession session;
  session_init(&session);
  session.async_mode = 1;
  LspRuntime rt;
  if (runtime_init(&rt) != 0) {
    session_free(&session);
    return 1;
  }
  session.runtime = &rt;
  if (runtime_start_bg(&rt) != 0) {
    runtime_destroy(&rt);
    session_free(&session);
    return 1;
  }
  WorkerArgs wa;
  wa.session = &session;
  wa.runtime = &rt;
  wa.out_fd = out_fd;
  pthread_t worker;
  if (pthread_create(&worker, NULL, lsp_worker_main, &wa) != 0) {
    runtime_stop_bg(&rt);
    runtime_destroy(&rt);
    session_free(&session);
    return 1;
  }

  ByteReader br;
  br_init(&br, in_fd);
  StrBuf line;
  sb_init(&line);
  int read_error = 0;
  int reader_done = 0;

  enum { LSP_BATCH_MAX = 64 };
  RawMsg batch[LSP_BATCH_MAX];

  while (!reader_done) {
    size_t n_batch = 0;
    int batch_exit = 0;
    int eof = 0;
    while (n_batch < LSP_BATCH_MAX) {
      char *body = NULL;
      size_t body_len = 0;
      int rr = read_one_message(&br, &line, &body, &body_len);
      if (rr != 0) {
        if (rr < 0) {
          read_error = 1;
        } else {
          eof = 1;
        }
        break;
      }
      RawMsg *m = &batch[n_batch++];
      memset(m, 0, sizeof(*m));
      m->body = body;
      m->len = body_len;
      inspect_message(m);
      if (m->is_exit) {
        batch_exit = 1;
        break;
      }
      if (n_batch >= LSP_BATCH_MAX || !reader_has_more(&br, in_fd)) {
        break;
      }
    }
    if (n_batch > 0) {
      pthread_mutex_lock(&rt.mu);
      size_t enqueued = 0;
      for (size_t i = 0; i < n_batch; i++) {
        RawMsg *m = &batch[i];
        if (m->is_cancel && m->cancel_key != NULL) {
          runtime_cancel_request_locked(&rt, m->cancel_key);
        }
        /* Cancellation notifications still flow through the foreground queue
         * so tracing observes them in arrival order; the cancel action itself
         * was applied immediately above. */
        LspJob *job = (LspJob *)calloc(1u, sizeof(LspJob));
        if (job == NULL) {
          read_error = 1;
          for (size_t k = i; k < n_batch; k++) {
            raw_msg_clear(&batch[k]);
          }
          break;
        }
        job->body = m->body;
        job->len = m->len;
        job->has_id = m->has_id;
        job->id_key = m->id_key;
        m->body = NULL;
        m->id_key = NULL;
        raw_msg_clear(m);
        atomic_init(&job->cancel.flag, 0);
        if (rt.fg_tail == NULL) {
          rt.fg_head = job;
        } else {
          rt.fg_tail->next = job;
        }
        rt.fg_tail = job;
        enqueued++;
      }
      if (enqueued > 0) {
        pthread_cond_signal(&rt.cv_worker);
      }
      pthread_mutex_unlock(&rt.mu);
    }
    if (eof) {
      pthread_mutex_lock(&rt.mu);
      rt.reader_eof = 1;
      rt.reader_error = read_error;
      pthread_cond_broadcast(&rt.cv_worker);
      pthread_mutex_unlock(&rt.mu);
      reader_done = 1;
    } else if (batch_exit) {
      reader_done = 1;
    } else if (read_error) {
      pthread_mutex_lock(&rt.mu);
      rt.reader_eof = 1;
      rt.reader_error = 1;
      pthread_cond_broadcast(&rt.cv_worker);
      pthread_mutex_unlock(&rt.mu);
      reader_done = 1;
    }
  }

  (void)pthread_join(worker, NULL);
  int result = 0;
  pthread_mutex_lock(&rt.mu);
  result = rt.result;
  if (read_error) {
    result = 1;
  }
  pthread_mutex_unlock(&rt.mu);
  runtime_stop_bg(&rt);
  runtime_destroy(&rt);
  session_free(&session);
  sb_free(&line);
  return result;
}
