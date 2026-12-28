#include "audit.h"

#include "../frontend/diag.h"
#include "../frontend/lexer.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#define LANG_AUDIT_MAX_DEPTH 64u

typedef enum AuditKind {
  AUDIT_KIND_UNCHECKED = 0,
  AUDIT_KIND_EXTERN,
  AUDIT_KIND_RAW_PTR,
  AUDIT_KIND_WAIVER
} AuditKind;

static const char *audit_kind_name(AuditKind k) {
  switch (k) {
    case AUDIT_KIND_UNCHECKED:
      return "unchecked";
    case AUDIT_KIND_EXTERN:
      return "extern";
    case AUDIT_KIND_RAW_PTR:
      return "raw_ptr";
    case AUDIT_KIND_WAIVER:
      return "waiver";
  }
  return "site";
}

static int audit_kind_rank(AuditKind k) {
  switch (k) {
    case AUDIT_KIND_UNCHECKED:
      return 0;
    case AUDIT_KIND_EXTERN:
      return 1;
    case AUDIT_KIND_RAW_PTR:
      return 2;
    case AUDIT_KIND_WAIVER:
      return 3;
  }
  return 9;
}

static char *audit_strdup_n(const char *s, size_t n) {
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

/* ---- sites and errors -------------------------------------------------- */

typedef struct AuditSite {
  AuditKind kind;
  char *file;
  uint32_t line;
  uint32_t column;
  char *detail;
} AuditSite;

typedef struct AuditSiteList {
  AuditSite *items;
  size_t count;
  size_t cap;
  int oom;
} AuditSiteList;

static void audit_sites_free(AuditSiteList *l) {
  if (l->items != NULL) {
    for (size_t i = 0; i < l->count; i++) {
      free(l->items[i].file);
      free(l->items[i].detail);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

static void audit_site_add(AuditSiteList *l, AuditKind kind, const char *file,
                           uint32_t line, uint32_t column,
                           const char *detail) {
  if (l->oom) {
    return;
  }
  if (l->count == l->cap) {
    size_t cap = l->cap == 0 ? 32u : l->cap * 2u;
    if (cap < l->cap) {
      l->oom = 1;
      return;
    }
    AuditSite *grown = (AuditSite *)realloc(l->items, cap * sizeof(*grown));
    if (grown == NULL) {
      l->oom = 1;
      return;
    }
    l->items = grown;
    l->cap = cap;
  }
  AuditSite s;
  memset(&s, 0, sizeof(s));
  s.kind = kind;
  s.file = audit_strdup_n(file != NULL ? file : "", strlen(file != NULL ? file : ""));
  s.line = line;
  s.column = column;
  s.detail = audit_strdup_n(detail != NULL ? detail : "", strlen(detail != NULL ? detail : ""));
  if (s.file == NULL || s.detail == NULL) {
    free(s.file);
    free(s.detail);
    l->oom = 1;
    return;
  }
  l->items[l->count++] = s;
}

typedef struct AuditError {
  char *file;
  char *code;
  char *message;
  uint32_t line;
  uint32_t column;
} AuditError;

typedef struct AuditErrorList {
  AuditError *items;
  size_t count;
  size_t cap;
  int oom;
} AuditErrorList;

static void audit_errors_free(AuditErrorList *l) {
  if (l->items != NULL) {
    for (size_t i = 0; i < l->count; i++) {
      free(l->items[i].file);
      free(l->items[i].code);
      free(l->items[i].message);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

static void audit_error_add(AuditErrorList *l, const char *file,
                            const char *code, const char *message,
                            uint32_t line, uint32_t col) {
  if (l->oom) {
    return;
  }
  if (l->count == l->cap) {
    size_t cap = l->cap == 0 ? 8u : l->cap * 2u;
    if (cap < l->cap) {
      l->oom = 1;
      return;
    }
    AuditError *grown = (AuditError *)realloc(l->items, cap * sizeof(*grown));
    if (grown == NULL) {
      l->oom = 1;
      return;
    }
    l->items = grown;
    l->cap = cap;
  }
  AuditError e;
  memset(&e, 0, sizeof(e));
  e.file = audit_strdup_n(file != NULL ? file : "", strlen(file != NULL ? file : ""));
  e.code = audit_strdup_n(code != NULL ? code : "E0001", strlen(code != NULL ? code : "E0001"));
  e.message = audit_strdup_n(message != NULL ? message : "", strlen(message != NULL ? message : ""));
  e.line = line;
  e.column = col;
  if (e.file == NULL || e.code == NULL || e.message == NULL) {
    free(e.file);
    free(e.code);
    free(e.message);
    l->oom = 1;
    return;
  }
  l->items[l->count++] = e;
}

typedef struct AuditViolation {
  char *rule;
  char *message;
} AuditViolation;

typedef struct AuditViolationList {
  AuditViolation *items;
  size_t count;
  size_t cap;
  int oom;
} AuditViolationList;

static void audit_violations_free(AuditViolationList *l) {
  if (l->items != NULL) {
    for (size_t i = 0; i < l->count; i++) {
      free(l->items[i].rule);
      free(l->items[i].message);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

static void audit_violation_add(AuditViolationList *l, const char *rule,
                                const char *message) {
  if (l->oom) {
    return;
  }
  if (l->count == l->cap) {
    size_t cap = l->cap == 0 ? 4u : l->cap * 2u;
    if (cap < l->cap) {
      l->oom = 1;
      return;
    }
    AuditViolation *grown =
        (AuditViolation *)realloc(l->items, cap * sizeof(*grown));
    if (grown == NULL) {
      l->oom = 1;
      return;
    }
    l->items = grown;
    l->cap = cap;
  }
  AuditViolation v;
  memset(&v, 0, sizeof(v));
  v.rule = audit_strdup_n(rule != NULL ? rule : "", strlen(rule != NULL ? rule : ""));
  v.message = audit_strdup_n(message != NULL ? message : "",
                             strlen(message != NULL ? message : ""));
  if (v.rule == NULL || v.message == NULL) {
    free(v.rule);
    free(v.message);
    l->oom = 1;
    return;
  }
  l->items[l->count++] = v;
}

typedef struct AuditReport {
  AuditSiteList sites;
  AuditErrorList errors;
  AuditViolationList violations;
  const LangAuditPolicy *policy;
  size_t unjustified;
  size_t malformed_waivers;
} AuditReport;

static int audit_policy_has_waiver_id(const LangAuditPolicy *policy,
                                      const char *id, size_t id_len) {
  if (policy == NULL || policy->waiver_id_count == 0) {
    return 1;
  }
  for (size_t i = 0; i < policy->waiver_id_count; i++) {
    const char *allowed = policy->waiver_ids[i];
    if (allowed != NULL && strlen(allowed) == id_len &&
        memcmp(allowed, id, id_len) == 0) {
      return 1;
    }
  }
  return 0;
}

/* ---- comment scanner --------------------------------------------------- */

typedef struct AuditComment {
  size_t offset;
  size_t length;
  uint32_t start_line;
  uint32_t end_line;
  uint32_t start_col;
  int is_block;
  int own_line;
} AuditComment;

typedef struct AuditComments {
  AuditComment *items;
  size_t count;
  size_t cap;
  int oom;
} AuditComments;

static void audit_comments_push(AuditComments *cs, AuditComment c) {
  if (cs->oom) {
    return;
  }
  if (cs->count == cs->cap) {
    size_t cap = cs->cap == 0 ? 32u : cs->cap * 2u;
    if (cap < cs->cap) {
      cs->oom = 1;
      return;
    }
    AuditComment *grown =
        (AuditComment *)realloc(cs->items, cap * sizeof(*grown));
    if (grown == NULL) {
      cs->oom = 1;
      return;
    }
    cs->items = grown;
    cs->cap = cap;
  }
  cs->items[cs->count++] = c;
}

static size_t audit_utf8_width(const char *src, size_t i, size_t end) {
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

static void audit_scan_comments(const char *src, size_t len,
                                const LangToken *tokens, size_t n_tokens,
                                AuditComments *out) {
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
        AuditComment ac;
        memset(&ac, 0, sizeof(ac));
        ac.offset = i;
        ac.start_line = line;
        ac.end_line = line;
        ac.start_col = col;
        ac.is_block = 0;
        ac.own_line = !line_has_token;
        i += 2u;
        col += 2u;
        while (i < gap_end && src[i] != '\n' && src[i] != '\r') {
          size_t w = audit_utf8_width(src, i, gap_end);
          i += w;
          col++;
        }
        ac.length = i - ac.offset;
        audit_comments_push(out, ac);
        line_has_token = 1;
        continue;
      }
      if (c == '/' && i + 1u < gap_end && src[i + 1u] == '*') {
        AuditComment ac;
        memset(&ac, 0, sizeof(ac));
        ac.offset = i;
        ac.start_line = line;
        ac.start_col = col;
        ac.is_block = 1;
        ac.own_line = !line_has_token;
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
            size_t w = audit_utf8_width(src, i, gap_end);
            i += w;
            col++;
          }
        }
        ac.length = i - ac.offset;
        ac.end_line = line;
        audit_comments_push(out, ac);
        line_has_token = 1;
        continue;
      }
      size_t w = audit_utf8_width(src, i, gap_end);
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

/* ---- annotations, directives, token helpers --------------------------- */

typedef enum AuditAnnotKind {
  ANNOT_WAIVER_VALID = 0,
  ANNOT_WAIVER_MALFORMED,
  ANNOT_INVARIANT,
  ANNOT_REASON
} AuditAnnotKind;

typedef struct AuditAnnot {
  uint32_t line;
  AuditAnnotKind kind;
  const char *text;
  size_t text_len;
} AuditAnnot;

typedef struct AuditAnnots {
  AuditAnnot *items;
  size_t count;
  size_t cap;
  int oom;
} AuditAnnots;

static void audit_annots_push(AuditAnnots *as, AuditAnnot a) {
  if (as->oom) {
    return;
  }
  if (as->count == as->cap) {
    size_t cap = as->cap == 0 ? 16u : as->cap * 2u;
    if (cap < as->cap) {
      as->oom = 1;
      return;
    }
    AuditAnnot *grown = (AuditAnnot *)realloc(as->items, cap * sizeof(*grown));
    if (grown == NULL) {
      as->oom = 1;
      return;
    }
    as->items = grown;
    as->cap = cap;
  }
  as->items[as->count++] = a;
}

static int audit_is_ident_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

static int audit_starts_with(const char *s, size_t n, const char *prefix) {
  size_t plen = strlen(prefix);
  return n >= plen && memcmp(s, prefix, plen) == 0;
}

static void audit_trim(const char **s, size_t *n) {
  while (*n > 0 && ((*s)[0] == ' ' || (*s)[0] == '\t' ||
                    (*s)[0] == '\r' || (*s)[0] == '\n')) {
    (*s)++;
    (*n)--;
  }
  while (*n > 0 && ((*s)[*n - 1u] == ' ' || (*s)[*n - 1u] == '\t' ||
                    (*s)[*n - 1u] == '\r' || (*s)[*n - 1u] == '\n')) {
    (*n)--;
  }
}

static void audit_detail_set(char *dst, size_t cap, const char *s, size_t n) {
  if (cap == 0) {
    return;
  }
  size_t used = 0;
  for (size_t i = 0; i < n && used + 1u < cap; i++) {
    char c = s[i];
    if (c == '\n' || c == '\r' || c == '\t') {
      c = ' ';
    }
    dst[used++] = c;
  }
  dst[used] = '\0';
}

static void audit_pos_at(const char *src, const AuditComment *c,
                         size_t target_offset, uint32_t *out_line,
                         uint32_t *out_col) {
  uint32_t line = c->start_line;
  uint32_t col = c->start_col;
  size_t i = c->offset;
  size_t end = target_offset;
  if (end > c->offset + c->length) {
    end = c->offset + c->length;
  }
  while (i < end) {
    unsigned char ch = (unsigned char)src[i];
    if (ch == '\r') {
      i++;
      if (i < end && src[i] == '\n') {
        i++;
      }
      line++;
      col = 1;
    } else if (ch == '\n') {
      i++;
      line++;
      col = 1;
    } else if ((ch & 0xC0u) != 0x80u) {
      i++;
      col++;
    } else {
      i++;
    }
  }
  *out_line = line;
  *out_col = col;
}

/* Scan a comment for @allow/@suppress directives and waiver annotations. */
static void audit_scan_comment_directives(const char *src,
                                          const AuditComment *c,
                                          const char *file,
                                          AuditReport *report,
                                          AuditAnnots *annots) {
  /* @allow(...) / @suppress(...) anywhere in a comment. */
  size_t start = c->offset;
  size_t end = c->offset + c->length;
  for (size_t i = start; i < end; i++) {
    if (src[i] != '@') {
      continue;
    }
    size_t kw_len = 0;
    if (i + 6u <= end && memcmp(src + i + 1u, "allow", 5u) == 0) {
      kw_len = 5u;
    } else if (i + 9u <= end && memcmp(src + i + 1u, "suppress", 8u) == 0) {
      kw_len = 8u;
    } else {
      continue;
    }
    size_t after = i + 1u + kw_len;
    if (after < end &&
        audit_is_ident_char((unsigned char)src[after])) {
      continue;
    }
    size_t dend = after;
    if (dend < end && src[dend] == '(') {
      while (dend < end && src[dend] != ')' && src[dend] != '\n' &&
             src[dend] != '\r') {
        dend++;
      }
      if (dend < end && src[dend] == ')') {
        dend++;
      }
    } else {
      while (dend < end && src[dend] != '\n' && src[dend] != '\r') {
        if (c->is_block && dend + 1u < end && src[dend] == '*' &&
            src[dend + 1u] == '/') {
          break;
        }
        dend++;
      }
    }
    while (dend > i &&
           (src[dend - 1u] == ' ' || src[dend - 1u] == '\t')) {
      dend--;
    }
    char detail[256];
    audit_detail_set(detail, sizeof(detail), src + i, dend - i);
    uint32_t dline = c->start_line;
    uint32_t dcol = c->start_col;
    audit_pos_at(src, c, i, &dline, &dcol);
    audit_site_add(&report->sites, AUDIT_KIND_WAIVER, file, dline, dcol,
                   detail);
    i = dend > i ? dend - 1u : i;
  }

  if (c->is_block) {
    return;
  }
  if (c->length < 2u) {
    return;
  }
  const char *text = src + c->offset + 2u;
  size_t tlen = c->length - 2u;
  const char *trim = text;
  size_t trim_len = tlen;
  audit_trim(&trim, &trim_len);

  if (audit_starts_with(trim, trim_len, "waiver:")) {
    size_t prefix_len = 7u;
    const char *rest = trim + prefix_len;
    size_t rest_len = trim_len - prefix_len;
    audit_trim(&rest, &rest_len);
    size_t id_len = 0;
    while (id_len < rest_len && rest[id_len] != ' ' &&
           rest[id_len] != '\t') {
      id_len++;
    }
    size_t reason_pos = id_len;
    while (reason_pos < rest_len &&
           (rest[reason_pos] == ' ' || rest[reason_pos] == '\t')) {
      reason_pos++;
    }
    size_t reason_len = rest_len - reason_pos;
    char detail[256];
    AuditAnnot an;
    memset(&an, 0, sizeof(an));
    an.line = c->start_line;
    an.text = trim;
    an.text_len = trim_len;
    if (id_len == 0 || reason_len == 0) {
      const char *msg;
      if (id_len == 0 && reason_len == 0) {
        msg = "malformed waiver (missing id and reason)";
      } else if (id_len == 0) {
        msg = "malformed waiver (missing id)";
      } else {
        msg = "malformed waiver (missing reason)";
      }
      audit_detail_set(detail, sizeof(detail), msg, strlen(msg));
      an.kind = ANNOT_WAIVER_MALFORMED;
      report->malformed_waivers++;
    } else {
      audit_detail_set(detail, sizeof(detail), trim, trim_len);
      an.kind = ANNOT_WAIVER_VALID;
      if (report->policy != NULL && report->policy->waiver_id_count > 0 &&
          !audit_policy_has_waiver_id(report->policy, rest, id_len)) {
        char idbuf[96];
        audit_detail_set(idbuf, sizeof(idbuf), rest, id_len);
        char msg[320];
        (void)snprintf(msg, sizeof(msg),
                       "%s:%lu: waiver id '%s' is not allowed by policy",
                       file != NULL ? file : "", (unsigned long)c->start_line,
                       idbuf);
        audit_violation_add(&report->violations, "waiver_id", msg);
      }
    }
    audit_annots_push(annots, an);
    audit_site_add(&report->sites, AUDIT_KIND_WAIVER, file, c->start_line,
                   c->start_col, detail);
    return;
  }
  if (audit_starts_with(trim, trim_len, "invariant:")) {
    const char *rest = trim + 10u;
    size_t rlen = trim_len - 10u;
    audit_trim(&rest, &rlen);
    if (rlen > 0) {
      AuditAnnot an;
      memset(&an, 0, sizeof(an));
      an.line = c->start_line;
      an.kind = ANNOT_INVARIANT;
      an.text = trim;
      an.text_len = trim_len;
      audit_annots_push(annots, an);
    }
    return;
  }
  if (audit_starts_with(trim, trim_len, "reason:")) {
    const char *rest = trim + 7u;
    size_t rlen = trim_len - 7u;
    audit_trim(&rest, &rlen);
    if (rlen > 0) {
      AuditAnnot an;
      memset(&an, 0, sizeof(an));
      an.line = c->start_line;
      an.kind = ANNOT_REASON;
      an.text = trim;
      an.text_len = trim_len;
      audit_annots_push(annots, an);
    }
    return;
  }
}

static void audit_scan_comments_directives(const char *src,
                                           const AuditComment *comments,
                                           size_t n_comments,
                                           const char *file,
                                           AuditReport *report,
                                           AuditAnnots *annots) {
  for (size_t i = 0; i < n_comments; i++) {
    audit_scan_comment_directives(src, &comments[i], file, report, annots);
  }
}

static int audit_tok_ident_eq(const char *src, size_t len,
                              const LangToken *tok, const char *text) {
  if (tok->kind != LANG_TOK_IDENT) {
    return 0;
  }
  size_t n = strlen(text);
  if ((size_t)tok->length != n) {
    return 0;
  }
  if ((size_t)tok->offset + n > len) {
    return 0;
  }
  return memcmp(src + tok->offset, text, n) == 0;
}

static int audit_is_type_start(const LangToken *tok) {
  return tok->kind == LANG_TOK_IDENT || tok->kind == LANG_TOK_KW_FN;
}

static void audit_token_slice_text(const char *src, size_t len,
                                   const LangToken *tok, char *dst,
                                   size_t cap) {
  if (cap == 0) {
    return;
  }
  size_t off = (size_t)tok->offset;
  size_t n = (size_t)tok->length;
  if (off > len) {
    off = len;
  }
  if (off + n > len) {
    n = len - off;
  }
  if (n > cap - 1u) {
    n = cap - 1u;
  }
  if (n > 0) {
    memcpy(dst, src + off, n);
  }
  dst[n] = '\0';
}

static int audit_tok_name_is_container(const char *src, size_t len,
                                       const LangToken *tok) {
  if (tok == NULL || tok->kind != LANG_TOK_IDENT) {
    return 0;
  }
  size_t off = (size_t)tok->offset;
  size_t n = (size_t)tok->length;
  if (off > len || n == 0 || n > len - off) {
    return 0;
  }
  unsigned char c0 = (unsigned char)src[off];
  if (c0 >= 'A' && c0 <= 'Z') {
    return 1;
  }
  static const char *const names[] = {"buf", "vec", "box", "array", "slice"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    size_t nl = strlen(names[i]);
    if (nl == n && memcmp(src + off, names[i], n) == 0) {
      return 1;
    }
  }
  return 0;
}

/* True when the `*` at star_idx sits inside `fn(...)` parameter types or a
 * generic type-argument list `Type[...]`.  Expression calls/arrays are not
 * treated as type lists. */
static int audit_list_is_type_context(const char *src, size_t len,
                                      const LangToken *tokens,
                                      size_t star_idx) {
  size_t pdepth = 0;
  size_t bdepth = 0;
  for (size_t j = star_idx; j > 0; j--) {
    const LangToken *t = &tokens[j - 1u];
    switch (t->kind) {
      case LANG_TOK_RPAREN:
        pdepth++;
        break;
      case LANG_TOK_RBRACKET:
        bdepth++;
        break;
      case LANG_TOK_LPAREN:
        if (pdepth == 0) {
          return j >= 2u && tokens[j - 2u].kind == LANG_TOK_KW_FN;
        }
        pdepth--;
        break;
      case LANG_TOK_LBRACKET:
        if (bdepth == 0) {
          return j >= 2u &&
                 audit_tok_name_is_container(src, len, &tokens[j - 2u]);
        }
        bdepth--;
        break;
      case LANG_TOK_SEMI:
      case LANG_TOK_LBRACE:
      case LANG_TOK_RBRACE:
        return 0;
      default:
        break;
    }
    if (pdepth > 64u || bdepth > 64u) {
      return 0;
    }
  }
  return 0;
}

static int audit_is_type_context(const char *src, size_t len,
                                 const LangToken *tokens, size_t star_idx) {
  if (star_idx == 0) {
    return 0;
  }
  const LangToken *prev = &tokens[star_idx - 1u];
  switch (prev->kind) {
    case LANG_TOK_COLON:
    case LANG_TOK_ARROW:
    case LANG_TOK_KW_AS:
      return 1;
    case LANG_TOK_EQ:
      for (size_t j = star_idx; j > 0; j--) {
        const LangToken *t = &tokens[j - 1u];
        if (t->kind == LANG_TOK_SEMI || t->kind == LANG_TOK_LBRACE ||
            t->kind == LANG_TOK_RBRACE) {
          break;
        }
        if (t->kind == LANG_TOK_KW_TYPE) {
          return 1;
        }
      }
      return 0;
    case LANG_TOK_COMMA:
    case LANG_TOK_LPAREN:
    case LANG_TOK_LBRACKET:
      return audit_list_is_type_context(src, len, tokens, star_idx);
    default:
      return 0;
  }
}

/* Raw pointer heuristic: `*` in a type position followed by one or more
 * `*`/`mut` markers and a type name (including `fn`).  Type positions are
 * annotations (`:`), returns (`->`), casts (`as`), type aliases
 * (`type X = *T`), `fn(...)` parameter types, and generic type arguments.
 * Unary deref and multiplication (`*p`, `*Ptr`, `a * b`, `**Ptr`) are not
 * counted.  Inner stars of a chain (`**T`) are skipped so a chain yields one
 * site. */
static int audit_raw_ptr_at(const char *src, size_t len,
                            const LangToken *tokens, size_t n_tokens,
                            size_t i, int *out_is_mut, size_t *out_stars,
                            size_t *out_type_idx) {
  if (i + 1u >= n_tokens) {
    return 0;
  }
  const LangToken *prev = i > 0 ? &tokens[i - 1u] : NULL;
  if (prev != NULL && prev->kind == LANG_TOK_STAR) {
    return 0;
  }
  if (!audit_is_type_context(src, len, tokens, i)) {
    return 0;
  }
  size_t ti = i + 1u;
  size_t stars = 1u;
  int is_mut = 0;
  while (ti < n_tokens) {
    const LangToken *t = &tokens[ti];
    if (t->kind == LANG_TOK_STAR) {
      stars++;
      ti++;
      continue;
    }
    if (t->kind == LANG_TOK_KW_MUT) {
      is_mut = 1;
      ti++;
      continue;
    }
    break;
  }
  if (ti >= n_tokens) {
    return 0;
  }
  const LangToken *base = &tokens[ti];
  if (!audit_is_type_start(base)) {
    return 0;
  }
  *out_is_mut = is_mut;
  *out_stars = stars;
  *out_type_idx = ti;
  return 1;
}

static const AuditAnnot *audit_find_annotation(const AuditAnnots *annots,
                                               uint32_t line,
                                               uint32_t open_line,
                                               uint32_t close_line,
                                               int have_block) {
  uint32_t target = line > 1u ? line - 1u : 1u;
  size_t lo = 0;
  size_t hi = annots->count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2u;
    if (annots->items[mid].line < target) {
      lo = mid + 1u;
    } else {
      hi = mid;
    }
  }
  for (size_t i = lo; i < annots->count; i++) {
    const AuditAnnot *a = &annots->items[i];
    if (a->line > line &&
        !(have_block && a->line <= close_line &&
          a->line >= open_line)) {
      break;
    }
    int adjacent = (a->line == line) || (line > 1u && a->line == line - 1u);
    int inside = have_block && a->line >= open_line && a->line <= close_line;
    if (!adjacent && !inside) {
      continue;
    }
    if (a->kind == ANNOT_WAIVER_VALID || a->kind == ANNOT_INVARIANT ||
        a->kind == ANNOT_REASON) {
      return a;
    }
  }
  return NULL;
}

static int audit_scan_source(const char *src, size_t len,
                             const char *display_path, int json,
                             AuditReport *report) {
  LangDiag diag;
  lang_diag_init(&diag);
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_buffer(src, len, display_path, &tokens, &n_tokens, &diag) !=
      0) {
    audit_error_add(&report->errors, display_path, diag.code, diag.message,
                    diag.span.line, diag.span.column);
    if (!json) {
      lang_diag_render_human(stderr, &diag, src, len);
    }
    lang_tokens_free(tokens);
    return 1;
  }

  AuditComments comments;
  audit_scan_comments(src, len, tokens, n_tokens, &comments);
  if (comments.oom) {
    audit_error_add(&report->errors, display_path, "E0001", "out of memory",
                    1u, 1u);
    if (!json) {
      fprintf(stderr, "%s: error: out of memory\n", display_path);
    }
    free(comments.items);
    lang_tokens_free(tokens);
    return 1;
  }

  AuditAnnots annots;
  memset(&annots, 0, sizeof(annots));
  audit_scan_comments_directives(src, comments.items, comments.count,
                                 display_path, report, &annots);
  if (annots.oom || report->sites.oom || report->errors.oom) {
    audit_error_add(&report->errors, display_path, "E0001", "out of memory",
                    1u, 1u);
    if (!json) {
      fprintf(stderr, "%s: error: out of memory\n", display_path);
    }
    free(annots.items);
    free(comments.items);
    lang_tokens_free(tokens);
    return 1;
  }

  for (size_t i = 0; i < n_tokens; i++) {
    const LangToken *tok = &tokens[i];
    if (tok->kind == LANG_TOK_EOF) {
      break;
    }
    if (tok->kind == LANG_TOK_KW_UNCHECKED) {
      char reason[192];
      reason[0] = '\0';
      size_t reason_len = 0;
      if (i + 1u < n_tokens && tokens[i + 1u].kind == LANG_TOK_STRING) {
        const LangToken *st = &tokens[i + 1u];
        size_t off = (size_t)st->offset;
        size_t slen = (size_t)st->length;
        if (slen >= 2u) {
          const char *inner = src + off + 1u;
          size_t ilen = slen - 2u;
          const char *trim = inner;
          size_t tlen = ilen;
          audit_trim(&trim, &tlen);
          if (tlen > 0) {
            reason_len = tlen;
            audit_detail_set(reason, sizeof(reason), trim, tlen);
          }
        }
      }
      int have_block = 0;
      uint32_t open_line = tok->line;
      uint32_t close_line = tok->line;
      size_t j = i + 1u;
      while (j < n_tokens && tokens[j].kind != LANG_TOK_EOF) {
        if (tokens[j].kind == LANG_TOK_LBRACE) {
          have_block = 1;
          break;
        }
        if (tokens[j].kind == LANG_TOK_SEMI) {
          break;
        }
        j++;
      }
      if (have_block) {
        open_line = tokens[j].line;
        unsigned depth = 0;
        for (size_t k = j; k < n_tokens; k++) {
          if (tokens[k].kind == LANG_TOK_LBRACE) {
            depth++;
          } else if (tokens[k].kind == LANG_TOK_RBRACE) {
            if (depth > 0) {
              depth--;
            }
            if (depth == 0) {
              close_line = tokens[k].line;
              break;
            }
          } else if (tokens[k].kind == LANG_TOK_EOF) {
            break;
          }
        }
      }
      char detail[320];
      int justified = 0;
      if (reason_len > 0) {
        justified = 1;
        audit_detail_set(detail, sizeof(detail), reason, strlen(reason));
      } else {
        const AuditAnnot *a = audit_find_annotation(
            &annots, tok->line, open_line, close_line, have_block);
        if (a != NULL) {
          justified = 1;
          audit_detail_set(detail, sizeof(detail), a->text, a->text_len);
        }
      }
      if (!justified) {
        report->unjustified++;
        audit_detail_set(detail, sizeof(detail), "unjustified", 11u);
      }
      audit_site_add(&report->sites, AUDIT_KIND_UNCHECKED, display_path,
                     tok->line, tok->column, detail);
      continue;
    }
    if ((tok->kind == LANG_TOK_KW_EXTERN ||
         audit_tok_ident_eq(src, len, tok, "extern")) && i + 2u < n_tokens) {
      const LangToken *abi = &tokens[i + 1u];
      const LangToken *fn_tok = &tokens[i + 2u];
      if (abi->kind == LANG_TOK_STRING && fn_tok->kind == LANG_TOK_KW_FN &&
          abi->length == 3u && (size_t)abi->offset + 3u <= len &&
          memcmp(src + abi->offset, "\"C\"", 3u) == 0) {
        char detail[192];
        char name[80];
        name[0] = '\0';
        if (i + 3u < n_tokens && tokens[i + 3u].kind == LANG_TOK_IDENT) {
          audit_token_slice_text(src, len, &tokens[i + 3u], name,
                                 sizeof(name));
        }
        if (name[0] != '\0') {
          (void)snprintf(detail, sizeof(detail), "extern \"C\" fn %s", name);
        } else {
          (void)snprintf(detail, sizeof(detail), "extern \"C\"");
        }
        audit_site_add(&report->sites, AUDIT_KIND_EXTERN, display_path,
                       tok->line, tok->column, detail);
      }
    }
    if (tok->kind == LANG_TOK_STAR) {
      int is_mut = 0;
      size_t stars = 0;
      size_t type_idx = 0;
      if (audit_raw_ptr_at(src, len, tokens, n_tokens, i, &is_mut, &stars,
                           &type_idx)) {
        char detail[160];
        char type_text[80];
        char stars_buf[17];
        size_t ns = stars < sizeof(stars_buf) - 1u ? stars
                                                   : sizeof(stars_buf) - 1u;
        for (size_t si = 0; si < ns; si++) {
          stars_buf[si] = '*';
        }
        stars_buf[ns] = '\0';
        type_text[0] = '\0';
        if (type_idx < n_tokens && tokens[type_idx].kind != LANG_TOK_EOF) {
          audit_token_slice_text(src, len, &tokens[type_idx], type_text,
                                 sizeof(type_text));
        }
        (void)snprintf(detail, sizeof(detail), "%s%s%s", stars_buf,
                       is_mut ? "mut " : "", type_text);
        audit_site_add(&report->sites, AUDIT_KIND_RAW_PTR, display_path,
                       tok->line, tok->column, detail);
      }
    }
  }

  free(annots.items);
  free(comments.items);
  lang_tokens_free(tokens);
  return 0;
}

/* ---- files and directories --------------------------------------------- */

/* Returns 0 ok, -1 I/O error, -2 too large. */
static int audit_read_file(const char *path, char **out_buf,
                           size_t *out_len) {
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

typedef struct PathList {
  char **items;
  size_t count;
  size_t cap;
  int oom;
} PathList;

static void pathlist_free(PathList *l) {
  if (l->items != NULL) {
    for (size_t i = 0; i < l->count; i++) {
      free(l->items[i]);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

static void pathlist_push(PathList *l, const char *path) {
  if (l->oom) {
    return;
  }
  if (l->count == l->cap) {
    size_t cap = l->cap == 0 ? 16u : l->cap * 2u;
    if (cap < l->cap) {
      l->oom = 1;
      return;
    }
    char **grown = (char **)realloc(l->items, cap * sizeof(*grown));
    if (grown == NULL) {
      l->oom = 1;
      return;
    }
    l->items = grown;
    l->cap = cap;
  }
  char *copy = audit_strdup_n(path, strlen(path));
  if (copy == NULL) {
    l->oom = 1;
    return;
  }
  l->items[l->count++] = copy;
}

static int audit_has_lore_suffix(const char *name) {
  size_t n = strlen(name);
  return n >= 5u && strcmp(name + n - 5u, ".lore") == 0;
}

static int audit_collect_dir(const char *dir, unsigned depth, PathList *out) {
  if (depth > LANG_AUDIT_MAX_DEPTH) {
    return 1;
  }
  DIR *d = opendir(dir);
  if (d == NULL) {
    return 0;
  }
  struct dirent *ent;
  int ok = 1;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
      continue;
    }
    size_t dl = strlen(dir);
    size_t nl = strlen(ent->d_name);
    int need_slash = dl > 0 && dir[dl - 1u] != '/';
    char *child = (char *)malloc(dl + (size_t)need_slash + nl + 1u);
    if (child == NULL) {
      out->oom = 1;
      ok = 0;
      break;
    }
    memcpy(child, dir, dl);
    size_t at = dl;
    if (need_slash) {
      child[at++] = '/';
    }
    memcpy(child + at, ent->d_name, nl + 1u);
    struct stat st;
    if (lstat(child, &st) == 0) {
      if (S_ISDIR(st.st_mode)) {
        if (!audit_collect_dir(child, depth + 1u, out)) {
          free(child);
          ok = 0;
          break;
        }
      } else if (S_ISREG(st.st_mode) &&
                 audit_has_lore_suffix(ent->d_name)) {
        pathlist_push(out, child);
        if (out->oom) {
          free(child);
          ok = 0;
          break;
        }
      }
    }
    free(child);
  }
  closedir(d);
  return ok;
}

static int audit_path_cmp(const void *a, const void *b) {
  const char *const *sa = (const char *const *)a;
  const char *const *sb = (const char *const *)b;
  return strcmp(*sa, *sb);
}

static int audit_site_cmp(const void *a, const void *b) {
  const AuditSite *sa = (const AuditSite *)a;
  const AuditSite *sb = (const AuditSite *)b;
  int c = strcmp(sa->file != NULL ? sa->file : "",
                 sb->file != NULL ? sb->file : "");
  if (c != 0) {
    return c;
  }
  if (sa->line != sb->line) {
    return sa->line < sb->line ? -1 : 1;
  }
  if (sa->column != sb->column) {
    return sa->column < sb->column ? -1 : 1;
  }
  int ra = audit_kind_rank(sa->kind);
  int rb = audit_kind_rank(sb->kind);
  if (ra != rb) {
    return ra < rb ? -1 : 1;
  }
  return strcmp(sa->detail != NULL ? sa->detail : "",
                sb->detail != NULL ? sb->detail : "");
}

/* ---- JSON output ------------------------------------------------------- */

static void audit_json_string(FILE *out, const char *s) {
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

static int audit_policy_is_default(const LangAuditPolicy *policy) {
  if (policy == NULL) {
    return 1;
  }
  return policy->require_justifications != 0 &&
         policy->allow_unproved_unchecked == 0 &&
         policy->waiver_budget < 0 && policy->waiver_id_count == 0;
}

static void audit_emit_policy_json(const LangAuditPolicy *policy) {
  int require = 1;
  int allow = 0;
  long budget = -1;
  size_t nids = 0;
  char *const *ids = NULL;
  if (policy != NULL) {
    require = policy->require_justifications != 0;
    allow = policy->allow_unproved_unchecked != 0;
    budget = policy->waiver_budget;
    nids = policy->waiver_id_count;
    ids = policy->waiver_ids;
  }
  fputs(",\"policy\":{\"require_justifications\":", stdout);
  fputs(require ? "true" : "false", stdout);
  fputs(",\"allow_unproved_unchecked\":", stdout);
  fputs(allow ? "true" : "false", stdout);
  fprintf(stdout, ",\"waiver_budget\":%ld,\"waiver_ids\":[",
          budget);
  for (size_t i = 0; i < nids; i++) {
    if (i > 0) {
      fputc(',', stdout);
    }
    audit_json_string(stdout, ids[i]);
  }
  fputs("],\"non_default\":", stdout);
  fputs(audit_policy_is_default(policy) ? "false" : "true", stdout);
  fputc('}', stdout);
}

static void audit_emit_json(const AuditReport *report, int ok) {
  size_t n_unchecked = 0;
  size_t n_extern = 0;
  size_t n_raw = 0;
  size_t n_waivers = 0;
  for (size_t i = 0; i < report->sites.count; i++) {
    switch (report->sites.items[i].kind) {
      case AUDIT_KIND_UNCHECKED:
        n_unchecked++;
        break;
      case AUDIT_KIND_EXTERN:
        n_extern++;
        break;
      case AUDIT_KIND_RAW_PTR:
        n_raw++;
        break;
      case AUDIT_KIND_WAIVER:
        n_waivers++;
        break;
    }
  }
  fputs("{\"schema_version\":1,\"command\":\"audit\",\"ok\":", stdout);
  fputs(ok ? "true" : "false", stdout);
  audit_emit_policy_json(report->policy);
  fputs(",\"sites\":[", stdout);
  for (size_t i = 0; i < report->sites.count; i++) {
    const AuditSite *s = &report->sites.items[i];
    if (i > 0) {
      fputc(',', stdout);
    }
    fputs("{\"kind\":", stdout);
    audit_json_string(stdout, audit_kind_name(s->kind));
    fputs(",\"file\":", stdout);
    audit_json_string(stdout, s->file);
    fprintf(stdout, ",\"line\":%lu,\"column\":%lu,\"detail\":",
            (unsigned long)s->line, (unsigned long)s->column);
    audit_json_string(stdout, s->detail);
    fputc('}', stdout);
  }
  fprintf(stdout,
          "],\"summary\":{\"unchecked\":%lu,\"extern\":%lu,\"raw_ptr\":%lu,"
          "\"waivers\":%lu}",
          (unsigned long)n_unchecked, (unsigned long)n_extern,
          (unsigned long)n_raw, (unsigned long)n_waivers);
  if (report->violations.count > 0) {
    fputs(",\"policy_violations\":[", stdout);
    for (size_t i = 0; i < report->violations.count; i++) {
      const AuditViolation *v = &report->violations.items[i];
      if (i > 0) {
        fputc(',', stdout);
      }
      fputs("{\"rule\":", stdout);
      audit_json_string(stdout, v->rule);
      fputs(",\"message\":", stdout);
      audit_json_string(stdout, v->message);
      fputc('}', stdout);
    }
    fputc(']', stdout);
  }
  if (report->errors.count > 0) {
    fputs(",\"diagnostics\":[", stdout);
    for (size_t i = 0; i < report->errors.count; i++) {
      const AuditError *e = &report->errors.items[i];
      if (i > 0) {
        fputc(',', stdout);
      }
      fputs("{\"code\":", stdout);
      audit_json_string(stdout, e->code);
      fputs(",\"message\":", stdout);
      audit_json_string(stdout, e->message);
      fputs(",\"file\":", stdout);
      audit_json_string(stdout, e->file);
      fprintf(stdout, ",\"line\":%lu,\"column\":%lu,\"severity\":\"error\"}",
              (unsigned long)e->line, (unsigned long)e->column);
    }
    fputc(']', stdout);
  }
  fputs("}\n", stdout);
}

static void audit_emit_human(const AuditReport *report, int ok) {
  size_t n_unchecked = 0;
  size_t n_extern = 0;
  size_t n_raw = 0;
  size_t n_waivers = 0;
  for (size_t i = 0; i < report->sites.count; i++) {
    const AuditSite *s = &report->sites.items[i];
    switch (s->kind) {
      case AUDIT_KIND_UNCHECKED:
        n_unchecked++;
        break;
      case AUDIT_KIND_EXTERN:
        n_extern++;
        break;
      case AUDIT_KIND_RAW_PTR:
        n_raw++;
        break;
      case AUDIT_KIND_WAIVER:
        n_waivers++;
        break;
    }
    fprintf(stderr, "%s:%lu:%lu: %s: %s\n",
            s->file != NULL ? s->file : "", (unsigned long)s->line,
            (unsigned long)s->column, audit_kind_name(s->kind),
            s->detail != NULL ? s->detail : "");
  }
  if (!audit_policy_is_default(report->policy)) {
    const LangAuditPolicy *p = report->policy;
    fprintf(stderr,
            "audit: policy: require_justifications=%s "
            "allow_unproved_unchecked=%s waiver_budget=%ld waiver_ids=%lu "
            "(non-default)\n",
            p->require_justifications ? "true" : "false",
            p->allow_unproved_unchecked ? "true" : "false", p->waiver_budget,
            (unsigned long)p->waiver_id_count);
  }
  for (size_t i = 0; i < report->violations.count; i++) {
    const AuditViolation *v = &report->violations.items[i];
    fprintf(stderr, "audit: policy violation [%s]: %s\n",
            v->rule != NULL ? v->rule : "",
            v->message != NULL ? v->message : "");
  }
  fprintf(stderr,
          "audit: unchecked=%lu extern=%lu raw_ptr=%lu waivers=%lu (%s)\n",
          (unsigned long)n_unchecked, (unsigned long)n_extern,
          (unsigned long)n_raw, (unsigned long)n_waivers,
          ok ? "ok" : "failed");
}

/* ---- audit policy config ----------------------------------------------- */

static void audit_set_err(char *err, size_t cap, const char *fmt, ...) {
  if (err == NULL || cap == 0) {
    return;
  }
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(err, cap, fmt, ap);
  va_end(ap);
}

void lang_audit_policy_init(LangAuditPolicy *policy) {
  if (policy == NULL) {
    return;
  }
  memset(policy, 0, sizeof(*policy));
  policy->require_justifications = 1;
  policy->allow_unproved_unchecked = 0;
  policy->waiver_budget = -1;
}

void lang_audit_policy_free(LangAuditPolicy *policy) {
  if (policy == NULL) {
    return;
  }
  if (policy->waiver_ids != NULL) {
    for (size_t i = 0; i < policy->waiver_id_count; i++) {
      free(policy->waiver_ids[i]);
    }
    free(policy->waiver_ids);
  }
  lang_audit_policy_init(policy);
}

static void audit_policy_clear_waiver_ids(LangAuditPolicy *policy) {
  if (policy->waiver_ids != NULL) {
    for (size_t i = 0; i < policy->waiver_id_count; i++) {
      free(policy->waiver_ids[i]);
    }
    free(policy->waiver_ids);
  }
  policy->waiver_ids = NULL;
  policy->waiver_id_count = 0;
  policy->waiver_id_cap = 0;
}

int lang_audit_policy_add_waiver_id(LangAuditPolicy *policy, const char *id) {
  if (policy == NULL || id == NULL || id[0] == '\0') {
    return -1;
  }
  if (policy->waiver_id_count == policy->waiver_id_cap) {
    size_t cap = policy->waiver_id_cap == 0 ? 4u : policy->waiver_id_cap * 2u;
    if (cap < policy->waiver_id_cap) {
      return -1;
    }
    char **grown =
        (char **)realloc(policy->waiver_ids, cap * sizeof(*grown));
    if (grown == NULL) {
      return -1;
    }
    policy->waiver_ids = grown;
    policy->waiver_id_cap = cap;
  }
  char *copy = audit_strdup_n(id, strlen(id));
  if (copy == NULL) {
    return -1;
  }
  policy->waiver_ids[policy->waiver_id_count++] = copy;
  return 0;
}

static char *audit_trim_inplace(char *s) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
    s++;
  }
  size_t n = strlen(s);
  while (n > 0 && (s[n - 1u] == ' ' || s[n - 1u] == '\t' ||
                   s[n - 1u] == '\r' || s[n - 1u] == '\n')) {
    s[--n] = '\0';
  }
  return s;
}

static void audit_strip_line_comment(char *line) {
  int in_str = 0;
  int esc = 0;
  for (char *p = line; *p != '\0'; p++) {
    char c = *p;
    if (in_str) {
      if (esc) {
        esc = 0;
      } else if (c == '\\') {
        esc = 1;
      } else if (c == '"') {
        in_str = 0;
      }
      continue;
    }
    if (c == '"') {
      in_str = 1;
    } else if (c == '#') {
      *p = '\0';
      break;
    }
  }
}

static int audit_parse_bool_value(const char *value, int *out) {
  if (strcmp(value, "true") == 0) {
    *out = 1;
    return 0;
  }
  if (strcmp(value, "false") == 0) {
    *out = 0;
    return 0;
  }
  return -1;
}

static int audit_parse_budget_value(const char *value, long *out) {
  if (value[0] == '\0') {
    return -1;
  }
  errno = 0;
  char *end = NULL;
  long v = strtol(value, &end, 10);
  if (errno != 0 || end == value || *end != '\0') {
    return -1;
  }
  if (v < -1) {
    return -1;
  }
  *out = v;
  return 0;
}

static int audit_parse_waiver_ids(LangAuditPolicy *policy, const char *value,
                                  const char *path, size_t lineno,
                                  char *errbuf, size_t errcap) {
  const char *p = value;
  while (*p == ' ' || *p == '\t') {
    p++;
  }
  if (*p != '[') {
    audit_set_err(errbuf, errcap, "%s:%lu: expected '[' for waiver_ids", path,
                  (unsigned long)lineno);
    return -2;
  }
  p++;
  audit_policy_clear_waiver_ids(policy);
  while (*p == ' ' || *p == '\t') {
    p++;
  }
  if (*p == ']') {
    p++;
  } else {
    for (;;) {
      while (*p == ' ' || *p == '\t') {
        p++;
      }
      if (*p != '"') {
        audit_set_err(errbuf, errcap,
                      "%s:%lu: expected quoted string in waiver_ids", path,
                      (unsigned long)lineno);
        return -2;
      }
      p++;
      char id[256];
      size_t id_len = 0;
      int closed = 0;
      while (*p != '\0') {
        char c = *p;
        if (c == '"') {
          p++;
          closed = 1;
          break;
        }
        if (c == '\\') {
          p++;
          if (*p == '\0') {
            break;
          }
          char esc = *p;
          if (esc != '\\' && esc != '"') {
            audit_set_err(errbuf, errcap,
                          "%s:%lu: unsupported escape in waiver_ids", path,
                          (unsigned long)lineno);
            return -2;
          }
          c = esc;
        }
        if (id_len + 1u >= sizeof(id)) {
          audit_set_err(errbuf, errcap,
                        "%s:%lu: waiver id too long", path,
                        (unsigned long)lineno);
          return -2;
        }
        id[id_len++] = c;
        p++;
      }
      if (!closed) {
        audit_set_err(errbuf, errcap,
                      "%s:%lu: unterminated string in waiver_ids", path,
                      (unsigned long)lineno);
        return -2;
      }
      id[id_len] = '\0';
      if (id_len == 0) {
        audit_set_err(errbuf, errcap, "%s:%lu: empty waiver id", path,
                      (unsigned long)lineno);
        return -2;
      }
      if (lang_audit_policy_add_waiver_id(policy, id) != 0) {
        audit_set_err(errbuf, errcap, "out of memory");
        return -1;
      }
      while (*p == ' ' || *p == '\t') {
        p++;
      }
      if (*p == ',') {
        p++;
        while (*p == ' ' || *p == '\t') {
          p++;
        }
        if (*p == ']') {
          p++;
          break;
        }
        continue;
      }
      if (*p == ']') {
        p++;
        break;
      }
      audit_set_err(errbuf, errcap,
                    "%s:%lu: expected ',' or ']' in waiver_ids", path,
                    (unsigned long)lineno);
      return -2;
    }
  }
  while (*p == ' ' || *p == '\t') {
    p++;
  }
  if (*p != '\0') {
    audit_set_err(errbuf, errcap, "%s:%lu: trailing text after waiver_ids",
                  path, (unsigned long)lineno);
    return -2;
  }
  return 0;
}

int lang_audit_policy_load_file(LangAuditPolicy *policy, const char *path,
                                char *errbuf, size_t errcap) {
  if (policy == NULL || path == NULL) {
    audit_set_err(errbuf, errcap, "invalid policy path");
    return -1;
  }
  char *buf = NULL;
  size_t len = 0;
  int rr = audit_read_file(path, &buf, &len);
  if (rr == -2) {
    audit_set_err(errbuf, errcap, "%s: file exceeds maximum size", path);
    return -1;
  }
  if (rr != 0) {
    audit_set_err(errbuf, errcap, "%s: %s", path, strerror(errno));
    return -1;
  }
  (void)len;
  int rc = 0;
  size_t lineno = 0;
  char *p = buf;
  while (*p != '\0') {
    char *line = p;
    while (*p != '\0' && *p != '\n') {
      p++;
    }
    if (*p == '\n') {
      *p++ = '\0';
    }
    lineno++;
    audit_strip_line_comment(line);
    line = audit_trim_inplace(line);
    if (*line == '\0') {
      continue;
    }
    if (*line == '[') {
      size_t n = strlen(line);
      if (n < 2u || line[n - 1u] != ']') {
        audit_set_err(errbuf, errcap, "%s:%lu: malformed section header", path,
                      (unsigned long)lineno);
        rc = -2;
        break;
      }
      line[n - 1u] = '\0';
      char *section = audit_trim_inplace(line + 1);
      if (strcmp(section, "audit") != 0) {
        audit_set_err(errbuf, errcap, "%s:%lu: unknown section '[%s]'", path,
                      (unsigned long)lineno, section);
        rc = -2;
        break;
      }
      continue;
    }
    char *eq = strchr(line, '=');
    if (eq == NULL) {
      audit_set_err(errbuf, errcap, "%s:%lu: expected 'key = value'", path,
                    (unsigned long)lineno);
      rc = -2;
      break;
    }
    *eq = '\0';
    char *key = audit_trim_inplace(line);
    char *value = audit_trim_inplace(eq + 1);
    if (*key == '\0' || *value == '\0') {
      audit_set_err(errbuf, errcap, "%s:%lu: empty key or value", path,
                    (unsigned long)lineno);
      rc = -2;
      break;
    }
    if (strcmp(key, "require_justifications") == 0) {
      int v = 0;
      if (audit_parse_bool_value(value, &v) != 0) {
        audit_set_err(errbuf, errcap,
                      "%s:%lu: expected true or false for %s", path,
                      (unsigned long)lineno, key);
        rc = -2;
        break;
      }
      policy->require_justifications = v;
    } else if (strcmp(key, "allow_unproved_unchecked") == 0) {
      int v = 0;
      if (audit_parse_bool_value(value, &v) != 0) {
        audit_set_err(errbuf, errcap,
                      "%s:%lu: expected true or false for %s", path,
                      (unsigned long)lineno, key);
        rc = -2;
        break;
      }
      policy->allow_unproved_unchecked = v;
    } else if (strcmp(key, "waiver_budget") == 0) {
      long v = -1;
      if (audit_parse_budget_value(value, &v) != 0) {
        audit_set_err(errbuf, errcap,
                      "%s:%lu: expected integer >= 0 or -1 for %s", path,
                      (unsigned long)lineno, key);
        rc = -2;
        break;
      }
      policy->waiver_budget = v;
    } else if (strcmp(key, "waiver_ids") == 0) {
      rc = audit_parse_waiver_ids(policy, value, path, lineno, errbuf, errcap);
      if (rc != 0) {
        break;
      }
    } else {
      audit_set_err(errbuf, errcap, "%s:%lu: unknown key '%s'", path,
                    (unsigned long)lineno, key);
      rc = -2;
      break;
    }
  }
  free(buf);
  return rc;
}

int lang_audit_policy_load_default(LangAuditPolicy *policy, char *errbuf,
                                   size_t errcap) {
  const char *path = ".langaudit.toml";
  struct stat st;
  if (stat(path, &st) != 0) {
    if (errno == ENOENT) {
      return 0;
    }
    audit_set_err(errbuf, errcap, "%s: %s", path, strerror(errno));
    return -1;
  }
  return lang_audit_policy_load_file(policy, path, errbuf, errcap);
}

/* ---- public API -------------------------------------------------------- */

int lang_audit_file_with_policy(const char *path, int json,
                                const LangAuditPolicy *policy) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input path for 'audit'\n");
    return 2;
  }
  LangAuditPolicy default_policy;
  lang_audit_policy_init(&default_policy);
  const LangAuditPolicy *effective =
      policy != NULL ? policy : &default_policy;
  struct stat st;
  if (stat(path, &st) != 0) {
    fprintf(stderr, "lang: error: cannot access '%s': %s\n", path,
            strerror(errno));
    lang_audit_policy_free(&default_policy);
    return 2;
  }
  PathList paths;
  memset(&paths, 0, sizeof(paths));
  if (S_ISDIR(st.st_mode)) {
    if (!audit_collect_dir(path, 0, &paths) || paths.oom) {
      fprintf(stderr, "lang: error: cannot scan directory '%s': %s\n", path,
              strerror(errno));
      pathlist_free(&paths);
      lang_audit_policy_free(&default_policy);
      return 2;
    }
    qsort(paths.items, paths.count, sizeof(paths.items[0]), audit_path_cmp);
  } else if (S_ISREG(st.st_mode)) {
    pathlist_push(&paths, path);
    if (paths.oom) {
      fprintf(stderr, "lang: error: out of memory\n");
      pathlist_free(&paths);
      lang_audit_policy_free(&default_policy);
      return 2;
    }
  } else {
    fprintf(stderr, "lang: error: '%s' is not a regular file or directory\n",
            path);
    lang_audit_policy_free(&default_policy);
    return 2;
  }

  AuditReport report;
  memset(&report, 0, sizeof(report));
  report.policy = effective;
  int io_error = 0;
  for (size_t i = 0; i < paths.count; i++) {
    const char *file = paths.items[i];
    char *src = NULL;
    size_t len = 0;
    int rr = audit_read_file(file, &src, &len);
    if (rr == -2) {
      audit_error_add(&report.errors, file, "E0001",
                      "file exceeds maximum size (256 MiB)", 1u, 1u);
      if (!json) {
        fprintf(stderr, "%s: error: file exceeds maximum size (256 MiB)\n",
                file);
      }
      continue;
    }
    if (rr != 0) {
      fprintf(stderr, "lang: error: cannot read '%s': %s\n", file,
              strerror(errno));
      io_error = 1;
      continue;
    }
    (void)audit_scan_source(src, len, file, json, &report);
    free(src);
    if (report.sites.oom || report.errors.oom || report.violations.oom) {
      fprintf(stderr, "lang: error: out of memory\n");
      break;
    }
  }

  if (report.sites.count > 1) {
    qsort(report.sites.items, report.sites.count,
          sizeof(report.sites.items[0]), audit_site_cmp);
  }

  size_t n_waivers = 0;
  for (size_t i = 0; i < report.sites.count; i++) {
    if (report.sites.items[i].kind == AUDIT_KIND_WAIVER) {
      n_waivers++;
    }
  }
  if (effective->waiver_budget >= 0 &&
      (unsigned long)n_waivers > (unsigned long)effective->waiver_budget) {
    char msg[160];
    (void)snprintf(msg, sizeof(msg),
                   "waiver count %lu exceeds budget %ld",
                   (unsigned long)n_waivers, effective->waiver_budget);
    audit_violation_add(&report.violations, "waiver_budget", msg);
  }
  int unproved_denied = report.unjustified > 0 &&
                        effective->require_justifications != 0 &&
                        effective->allow_unproved_unchecked == 0;
  if (unproved_denied) {
    char msg[160];
    (void)snprintf(msg, sizeof(msg),
                   "%lu unchecked block(s) lack justification",
                   (unsigned long)report.unjustified);
    audit_violation_add(&report.violations, "require_justifications", msg);
  }
  if (report.violations.oom) {
    fprintf(stderr, "lang: error: out of memory\n");
  }
  int ok = !io_error && !unproved_denied && report.malformed_waivers == 0 &&
           report.errors.count == 0 && report.violations.count == 0 &&
           !report.sites.oom && !report.errors.oom && !report.violations.oom;
  if (json) {
    audit_emit_json(&report, ok);
  } else {
    audit_emit_human(&report, ok);
  }
  int rc;
  if (io_error || report.sites.oom || report.errors.oom ||
      report.violations.oom) {
    rc = 2;
  } else {
    rc = ok ? 0 : 1;
  }
  audit_sites_free(&report.sites);
  audit_errors_free(&report.errors);
  audit_violations_free(&report.violations);
  pathlist_free(&paths);
  lang_audit_policy_free(&default_policy);
  return rc;
}

int lang_audit_file(const char *path, int json) {
  LangAuditPolicy policy;
  lang_audit_policy_init(&policy);
  char errbuf[256];
  errbuf[0] = '\0';
  if (lang_audit_policy_load_default(&policy, errbuf, sizeof(errbuf)) != 0) {
    fprintf(stderr, "lang: error: audit config: %s\n", errbuf);
    lang_audit_policy_free(&policy);
    return 2;
  }
  int rc = lang_audit_file_with_policy(path, json, &policy);
  lang_audit_policy_free(&policy);
  return rc;
}
