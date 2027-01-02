#include "audit.h"

#include "../frontend/ast.h"
#include "../frontend/diag.h"
#include "../frontend/lexer.h"
#include "waiver.h"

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
  AUDIT_KIND_INLINE_ASM,
  AUDIT_KIND_FFI,
  AUDIT_KIND_RUNTIME,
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
    case AUDIT_KIND_INLINE_ASM:
      return "inline_asm";
    case AUDIT_KIND_FFI:
      return "ffi";
    case AUDIT_KIND_RUNTIME:
      return "runtime";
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
    case AUDIT_KIND_INLINE_ASM:
      return 3;
    case AUDIT_KIND_FFI:
      return 4;
    case AUDIT_KIND_RUNTIME:
      return 5;
    case AUDIT_KIND_WAIVER:
      return 6;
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
  char *id;
  char *file;
  uint32_t line;
  uint32_t column;
  char *detail;
  char *justification;
  int justified;
  int is_waiver;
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
      free(l->items[i].id);
      free(l->items[i].file);
      free(l->items[i].detail);
      free(l->items[i].justification);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

static const char *audit_norm_path(const char *path) {
  if (path == NULL) {
    return "";
  }
  while (path[0] == '.' && path[1] == '/') {
    path += 2;
  }
  return path;
}

static char *audit_default_site_id(AuditKind kind, const char *file,
                                   uint32_t line, uint32_t column) {
  char buf[640];
  (void)snprintf(buf, sizeof(buf), "%s.%s:%lu:%lu", audit_kind_name(kind),
                 audit_norm_path(file), (unsigned long)line,
                 (unsigned long)column);
  return audit_strdup_n(buf, strlen(buf));
}

static AuditSite *audit_site_add_full(AuditSiteList *l, AuditKind kind,
                                      const char *id, const char *file,
                                      uint32_t line, uint32_t column,
                                      const char *detail, int justified) {
  if (l->oom) {
    return NULL;
  }
  if (l->count == l->cap) {
    size_t cap = l->cap == 0 ? 32u : l->cap * 2u;
    if (cap < l->cap) {
      l->oom = 1;
      return NULL;
    }
    AuditSite *grown = (AuditSite *)realloc(l->items, cap * sizeof(*grown));
    if (grown == NULL) {
      l->oom = 1;
      return NULL;
    }
    l->items = grown;
    l->cap = cap;
  }
  AuditSite s;
  memset(&s, 0, sizeof(s));
  s.kind = kind;
  if (id != NULL && id[0] != '\0') {
    s.id = audit_strdup_n(id, strlen(id));
  } else {
    s.id = audit_default_site_id(kind, file, line, column);
  }
  s.file = audit_strdup_n(file != NULL ? file : "", strlen(file != NULL ? file : ""));
  s.line = line;
  s.column = column;
  s.detail = audit_strdup_n(detail != NULL ? detail : "", strlen(detail != NULL ? detail : ""));
  s.justified = justified;
  s.is_waiver = kind == AUDIT_KIND_WAIVER;
  if (s.id == NULL || s.file == NULL || s.detail == NULL) {
    free(s.id);
    free(s.file);
    free(s.detail);
    l->oom = 1;
    return NULL;
  }
  l->items[l->count++] = s;
  return &l->items[l->count - 1u];
}

static void audit_site_add(AuditSiteList *l, AuditKind kind, const char *file,
                           uint32_t line, uint32_t column,
                           const char *detail) {
  (void)audit_site_add_full(l, kind, NULL, file, line, column, detail, 1);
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

typedef struct AuditApi {
  char *id;
  char *file;
  char *fn;
  char *primitives;
  uint32_t line;
  uint32_t column;
} AuditApi;

typedef struct AuditApiList {
  AuditApi *items;
  size_t count;
  size_t cap;
  int oom;
} AuditApiList;

static void audit_apis_free(AuditApiList *l) {
  if (l->items != NULL) {
    for (size_t i = 0; i < l->count; i++) {
      free(l->items[i].id);
      free(l->items[i].file);
      free(l->items[i].fn);
      free(l->items[i].primitives);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

static void audit_api_add(AuditApiList *l, const char *id, const char *file,
                          uint32_t line, uint32_t column, const char *fn,
                          const char *primitives) {
  if (l->oom) {
    return;
  }
  if (l->count == l->cap) {
    size_t cap = l->cap == 0 ? 16u : l->cap * 2u;
    if (cap < l->cap) {
      l->oom = 1;
      return;
    }
    AuditApi *grown = (AuditApi *)realloc(l->items, cap * sizeof(*grown));
    if (grown == NULL) {
      l->oom = 1;
      return;
    }
    l->items = grown;
    l->cap = cap;
  }
  AuditApi a;
  memset(&a, 0, sizeof(a));
  a.id = audit_strdup_n(id != NULL ? id : "", strlen(id != NULL ? id : ""));
  a.file = audit_strdup_n(file != NULL ? file : "", strlen(file != NULL ? file : ""));
  a.fn = audit_strdup_n(fn != NULL ? fn : "", strlen(fn != NULL ? fn : ""));
  a.primitives = audit_strdup_n(primitives != NULL ? primitives : "",
                                strlen(primitives != NULL ? primitives : ""));
  a.line = line;
  a.column = column;
  if (a.id == NULL || a.file == NULL || a.fn == NULL || a.primitives == NULL) {
    free(a.id);
    free(a.file);
    free(a.fn);
    free(a.primitives);
    l->oom = 1;
    return;
  }
  l->items[l->count++] = a;
}

typedef struct AuditSourceWaiver {
  char *id;
  char *file;
  uint32_t line;
} AuditSourceWaiver;

typedef struct AuditSourceWaiverList {
  AuditSourceWaiver *items;
  size_t count;
  size_t cap;
  int oom;
} AuditSourceWaiverList;

static void audit_source_waivers_free(AuditSourceWaiverList *l) {
  if (l->items != NULL) {
    for (size_t i = 0; i < l->count; i++) {
      free(l->items[i].id);
      free(l->items[i].file);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

typedef struct AuditInvEntry {
  char *id;
  char *status;
  char *reason;
  char *evidence;
  int has_evidence;
  int has_reason;
} AuditInvEntry;

typedef struct AuditInventory {
  AuditInvEntry *items;
  size_t count;
  size_t cap;
  int oom;
} AuditInventory;

static void audit_inventory_free(AuditInventory *inv) {
  if (inv->items != NULL) {
    for (size_t i = 0; i < inv->count; i++) {
      free(inv->items[i].id);
      free(inv->items[i].status);
      free(inv->items[i].reason);
      free(inv->items[i].evidence);
    }
    free(inv->items);
  }
  memset(inv, 0, sizeof(*inv));
}

typedef struct AuditReport {
  AuditSiteList sites;
  AuditApiList apis;
  AuditErrorList errors;
  AuditViolationList violations;
  AuditSourceWaiverList source_waivers;
  AuditInventory inventory;
  int have_inventory;
  LangWaiverRegistry registry;
  int have_registry;
  const LangAuditPolicy *policy;
  size_t unjustified;
  size_t unjustified_other;
  size_t malformed_waivers;
} AuditReport;

static void audit_report_violation(AuditReport *report, const char *rule,
                                   const char *code, const char *file,
                                   uint32_t line, uint32_t col,
                                   const char *message) {
  audit_violation_add(&report->violations, rule, message);
  if (code != NULL && code[0] != '\0') {
    audit_error_add(&report->errors, file, code, message, line, col);
  }
}


static int audit_source_waiver_seen(AuditReport *report, const char *id,
                                    const char *file, uint32_t line) {
  for (size_t i = 0; i < report->source_waivers.count; i++) {
    if (strcmp(report->source_waivers.items[i].id, id) == 0) {
      char msg[512];
      (void)snprintf(msg, sizeof(msg),
                     "%s:%lu: duplicate waiver ID '%s' (already declared at "
                     "%s:%lu)",
                     file != NULL ? file : "", (unsigned long)line, id,
                     report->source_waivers.items[i].file,
                     (unsigned long)report->source_waivers.items[i].line);
      audit_report_violation(report, "waiver_duplicate", "E0346", file, line,
                             1u, msg);
      return 1;
    }
  }
  AuditSourceWaiverList *l = &report->source_waivers;
  if (l->count == l->cap) {
    size_t cap = l->cap == 0 ? 8u : l->cap * 2u;
    if (cap < l->cap) {
      l->oom = 1;
      return 0;
    }
    AuditSourceWaiver *grown =
        (AuditSourceWaiver *)realloc(l->items, cap * sizeof(*grown));
    if (grown == NULL) {
      l->oom = 1;
      return 0;
    }
    l->items = grown;
    l->cap = cap;
  }
  AuditSourceWaiver sw;
  memset(&sw, 0, sizeof(sw));
  sw.id = audit_strdup_n(id, strlen(id));
  sw.file = audit_strdup_n(file != NULL ? file : "",
                           strlen(file != NULL ? file : ""));
  sw.line = line;
  if (sw.id == NULL || sw.file == NULL) {
    free(sw.id);
    free(sw.file);
    l->oom = 1;
    return 0;
  }
  l->items[l->count++] = sw;
  return 0;
}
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
  char waiver_id[128];
  int used;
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
      char idbuf[128];
      audit_detail_set(idbuf, sizeof(idbuf), rest, id_len);
      (void)snprintf(an.waiver_id, sizeof(an.waiver_id), "%s", idbuf);
      if (lang_waiver_id_is_blanket(idbuf)) {
        char msg[320];
        (void)snprintf(msg, sizeof(msg),
                       "%s:%lu: blanket/wildcard waiver ID '%s' is forbidden",
                       file != NULL ? file : "", (unsigned long)c->start_line,
                       idbuf);
        audit_report_violation(report, "waiver_blanket", "E0346", file,
                               c->start_line, c->start_col, msg);
      } else {
        (void)audit_source_waiver_seen(report, idbuf, file, c->start_line);
      }
      if (report->policy != NULL && report->policy->waiver_id_count > 0 &&
          !audit_policy_has_waiver_id(report->policy, rest, id_len)) {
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

static void audit_annots_free(AuditAnnots *as) {
  free(as->items);
  memset(as, 0, sizeof(*as));
}

static AuditAnnot *audit_find_annotation(AuditAnnots *annots,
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
    AuditAnnot *a = &annots->items[i];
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

/* ---- safety inventory manifest ----------------------------------------- */

typedef struct AuditInvParser {
  const char *p;
  char *err;
  size_t errcap;
} AuditInvParser;

static void audit_inv_error(AuditInvParser *jp, const char *msg) {
  if (jp->err != NULL && jp->errcap > 0 && jp->err[0] == '\0') {
    (void)snprintf(jp->err, jp->errcap, "%s", msg);
  }
}

static void audit_inv_skip(AuditInvParser *jp) {
  while (*jp->p == ' ' || *jp->p == '\t' || *jp->p == '\n' ||
         *jp->p == '\r') {
    jp->p++;
  }
}

static int audit_inv_string(AuditInvParser *jp, char *out, size_t cap) {
  audit_inv_skip(jp);
  if (*jp->p != '"') {
    audit_inv_error(jp, "expected JSON string");
    return 0;
  }
  jp->p++;
  size_t n = 0;
  while (*jp->p != '\0' && *jp->p != '"') {
    unsigned char c = (unsigned char)*jp->p;
    if (c < 0x20u) {
      audit_inv_error(jp, "control character in JSON string");
      return 0;
    }
    if (c == '\\') {
      jp->p++;
      char e = *jp->p;
      if (e == '\0') {
        audit_inv_error(jp, "unterminated JSON escape");
        return 0;
      }
      switch (e) {
        case '"':
        case '\\':
        case '/':
          c = (unsigned char)e;
          break;
        case 'n':
          c = '\n';
          break;
        case 'r':
          c = '\r';
          break;
        case 't':
          c = '\t';
          break;
        default:
          audit_inv_error(jp, "unsupported JSON escape");
          return 0;
      }
      jp->p++;
    } else {
      jp->p++;
    }
    if (out != NULL) {
      if (n + 1u >= cap) {
        audit_inv_error(jp, "inventory string too long");
        return 0;
      }
      out[n++] = (char)c;
    } else {
      n++;
    }
  }
  if (*jp->p != '"') {
    audit_inv_error(jp, "unterminated JSON string");
    return 0;
  }
  jp->p++;
  if (out != NULL) {
    out[n] = '\0';
  }
  return 1;
}

static int audit_inv_skip_value(AuditInvParser *jp);

static int audit_inv_skip_value(AuditInvParser *jp) {
  audit_inv_skip(jp);
  if (*jp->p == '"') {
    return audit_inv_string(jp, NULL, 0);
  }
  if (*jp->p == '{') {
    jp->p++;
    audit_inv_skip(jp);
    if (*jp->p == '}') {
      jp->p++;
      return 1;
    }
    for (;;) {
      if (!audit_inv_string(jp, NULL, 0)) {
        return 0;
      }
      audit_inv_skip(jp);
      if (*jp->p != ':') {
        audit_inv_error(jp, "expected ':' in inventory object");
        return 0;
      }
      jp->p++;
      if (!audit_inv_skip_value(jp)) {
        return 0;
      }
      audit_inv_skip(jp);
      if (*jp->p == ',') {
        jp->p++;
        continue;
      }
      if (*jp->p == '}') {
        jp->p++;
        return 1;
      }
      audit_inv_error(jp, "expected ',' or '}' in inventory object");
      return 0;
    }
  }
  if (*jp->p == '[') {
    jp->p++;
    audit_inv_skip(jp);
    if (*jp->p == ']') {
      jp->p++;
      return 1;
    }
    for (;;) {
      if (!audit_inv_skip_value(jp)) {
        return 0;
      }
      audit_inv_skip(jp);
      if (*jp->p == ',') {
        jp->p++;
        continue;
      }
      if (*jp->p == ']') {
        jp->p++;
        return 1;
      }
      audit_inv_error(jp, "expected ',' or ']' in inventory array");
      return 0;
    }
  }
  const char *start = jp->p;
  while (*jp->p != '\0' && *jp->p != ',' && *jp->p != '}' &&
         *jp->p != ']' && *jp->p != ' ' && *jp->p != '\t' &&
         *jp->p != '\n' && *jp->p != '\r') {
    jp->p++;
  }
  if (jp->p == start) {
    audit_inv_error(jp, "expected JSON value");
    return 0;
  }
  return 1;
}

static void audit_inventory_add(AuditInventory *inv, const char *id,
                                const char *status, const char *reason,
                                const char *evidence, int has_reason,
                                int has_evidence) {
  if (inv->oom) {
    return;
  }
  if (inv->count == inv->cap) {
    size_t cap = inv->cap == 0 ? 16u : inv->cap * 2u;
    if (cap < inv->cap) {
      inv->oom = 1;
      return;
    }
    AuditInvEntry *grown =
        (AuditInvEntry *)realloc(inv->items, cap * sizeof(*grown));
    if (grown == NULL) {
      inv->oom = 1;
      return;
    }
    inv->items = grown;
    inv->cap = cap;
  }
  AuditInvEntry e;
  memset(&e, 0, sizeof(e));
  e.id = audit_strdup_n(id, strlen(id));
  e.status = audit_strdup_n(status, strlen(status));
  e.reason = audit_strdup_n(reason, strlen(reason));
  e.evidence = audit_strdup_n(evidence, strlen(evidence));
  e.has_reason = has_reason;
  e.has_evidence = has_evidence;
  if (e.id == NULL || e.status == NULL || e.reason == NULL ||
      e.evidence == NULL) {
    free(e.id);
    free(e.status);
    free(e.reason);
    free(e.evidence);
    inv->oom = 1;
    return;
  }
  inv->items[inv->count++] = e;
}

static int audit_inventory_load(const char *path, AuditInventory *inv,
                                char *errbuf, size_t errcap) {
  if (errbuf != NULL && errcap > 0) {
    errbuf[0] = '\0';
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "cannot read inventory '%s': %s", path,
                     strerror(errno));
    }
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "cannot seek inventory '%s'", path);
    }
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0 || (unsigned long long)sz > (16ull * 1024ull * 1024ull)) {
    fclose(f);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "inventory '%s' is too large", path);
    }
    return -1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "cannot seek inventory '%s'", path);
    }
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "out of memory reading inventory");
    }
    return -1;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  fclose(f);
  if (got != len) {
    free(buf);
    if (errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "cannot read inventory '%s'", path);
    }
    return -1;
  }
  buf[len] = '\0';
  AuditInvParser jp;
  jp.p = buf;
  jp.err = errbuf;
  jp.errcap = errcap;
  audit_inv_skip(&jp);
  if (*jp.p != '{') {
    audit_inv_error(&jp, "inventory must be a JSON object");
  }
  int saw_schema = 0;
  int saw_entries = 0;
  int ok = 1;
  if (jp.err == NULL || jp.err[0] == '\0') {
    jp.p++;
    audit_inv_skip(&jp);
    if (*jp.p == '}') {
      ok = 0;
      audit_inv_error(&jp, "inventory missing schema_version and entries");
    }
    while (ok && *jp.p != '}') {
      char key[64];
      if (!audit_inv_string(&jp, key, sizeof(key))) {
        ok = 0;
        break;
      }
      audit_inv_skip(&jp);
      if (*jp.p != ':') {
        audit_inv_error(&jp, "expected ':' after inventory key");
        ok = 0;
        break;
      }
      jp.p++;
      if (strcmp(key, "schema_version") == 0) {
        if (saw_schema) {
          audit_inv_error(&jp, "duplicate schema_version in inventory");
          ok = 0;
          break;
        }
        saw_schema = 1;
        audit_inv_skip(&jp);
        if (*jp.p != '1') {
          audit_inv_error(&jp, "inventory schema_version must be 1");
          ok = 0;
          break;
        }
        jp.p++;
      } else if (strcmp(key, "entries") == 0) {
        if (saw_entries) {
          audit_inv_error(&jp, "duplicate entries in inventory");
          ok = 0;
          break;
        }
        saw_entries = 1;
        audit_inv_skip(&jp);
        if (*jp.p != '[') {
          audit_inv_error(&jp, "inventory entries must be an array");
          ok = 0;
          break;
        }
        jp.p++;
        audit_inv_skip(&jp);
        if (*jp.p == ']') {
          jp.p++;
        } else {
          for (;;) {
            audit_inv_skip(&jp);
            if (*jp.p != '{') {
              audit_inv_error(&jp, "inventory entry must be an object");
              ok = 0;
              break;
            }
            jp.p++;
            char id[512] = "";
            char status[32] = "";
            char reason[1024] = "";
            char evidence[1024] = "";
            int has_reason = 0;
            int has_evidence = 0;
            int saw_id = 0;
            int saw_status = 0;
            audit_inv_skip(&jp);
            if (*jp.p == '}') {
              audit_inv_error(&jp, "empty inventory entry");
              ok = 0;
              break;
            }
            while (*jp.p != '}') {
              char field[64];
              if (!audit_inv_string(&jp, field, sizeof(field))) {
                ok = 0;
                break;
              }
              audit_inv_skip(&jp);
              if (*jp.p != ':') {
                audit_inv_error(&jp, "expected ':' in inventory entry");
                ok = 0;
                break;
              }
              jp.p++;
              if (strcmp(field, "id") == 0) {
                if (saw_id || !audit_inv_string(&jp, id, sizeof(id))) {
                  if (saw_id) {
                    audit_inv_error(&jp, "duplicate id in inventory entry");
                  }
                  ok = 0;
                  break;
                }
                saw_id = 1;
              } else if (strcmp(field, "status") == 0) {
                if (saw_status ||
                    !audit_inv_string(&jp, status, sizeof(status))) {
                  if (saw_status) {
                    audit_inv_error(&jp, "duplicate status in inventory entry");
                  }
                  ok = 0;
                  break;
                }
                saw_status = 1;
              } else if (strcmp(field, "reason") == 0) {
                if (!audit_inv_string(&jp, reason, sizeof(reason))) {
                  ok = 0;
                  break;
                }
                has_reason = 1;
              } else if (strcmp(field, "evidence") == 0) {
                if (!audit_inv_string(&jp, evidence, sizeof(evidence))) {
                  ok = 0;
                  break;
                }
                has_evidence = 1;
              } else {
                audit_inv_skip(&jp);
                if (!audit_inv_skip_value(&jp)) {
                  ok = 0;
                  break;
                }
                char msg[160];
                (void)snprintf(msg, sizeof(msg),
                               "unknown field '%s' in inventory entry",
                               field);
                audit_inv_error(&jp, msg);
                ok = 0;
                break;
              }
              audit_inv_skip(&jp);
              if (*jp.p == ',') {
                jp.p++;
                audit_inv_skip(&jp);
                continue;
              }
              if (*jp.p == '}') {
                break;
              }
              audit_inv_error(&jp, "expected ',' or '}' in inventory entry");
              ok = 0;
              break;
            }
            if (!ok) {
              break;
            }
            jp.p++;
            if (!saw_id || id[0] == '\0' || !saw_status) {
              audit_inv_error(&jp,
                              "inventory entry requires id and status");
              ok = 0;
              break;
            }
            if (lang_waiver_id_is_blanket(id) ||
                strstr(id, "*") != NULL) {
              audit_inv_error(&jp,
                              "blanket/wildcard IDs are forbidden in inventory");
              ok = 0;
              break;
            }
            for (size_t di = 0; di < inv->count; di++) {
              if (strcmp(inv->items[di].id, id) == 0) {
                char msg[640];
                (void)snprintf(msg, sizeof(msg),
                               "duplicate inventory entry '%s'", id);
                audit_inv_error(&jp, msg);
                ok = 0;
                break;
              }
            }
            if (!ok) {
              break;
            }
            audit_inventory_add(inv, id, status, reason, evidence, has_reason,
                                has_evidence);
            audit_inv_skip(&jp);
            if (*jp.p == ',') {
              jp.p++;
              continue;
            }
            if (*jp.p == ']') {
              jp.p++;
              break;
            }
            audit_inv_error(&jp, "expected ',' or ']' in inventory entries");
            ok = 0;
            break;
          }
        }
      } else {
        audit_inv_skip(&jp);
        if (!audit_inv_skip_value(&jp)) {
          ok = 0;
          break;
        }
        char msg[160];
        (void)snprintf(msg, sizeof(msg), "unknown inventory key '%s'", key);
        audit_inv_error(&jp, msg);
        ok = 0;
        break;
      }
      audit_inv_skip(&jp);
      if (*jp.p == ',') {
        jp.p++;
        audit_inv_skip(&jp);
        continue;
      }
      if (*jp.p == '}') {
        break;
      }
      audit_inv_error(&jp, "expected ',' or '}' in inventory");
      ok = 0;
      break;
    }
    if (ok) {
      if (*jp.p != '}') {
        ok = 0;
      } else {
        jp.p++;
        audit_inv_skip(&jp);
        if (*jp.p != '\0') {
          audit_inv_error(&jp, "trailing data after inventory");
          ok = 0;
        }
      }
    }
    if (ok && (!saw_schema || !saw_entries)) {
      audit_inv_error(&jp, "inventory requires schema_version and entries");
      ok = 0;
    }
  } else {
    ok = 0;
  }
  free(buf);
  if (!ok || inv->oom) {
    audit_inventory_free(inv);
    if (inv->oom && errbuf != NULL && errcap > 0) {
      (void)snprintf(errbuf, errcap, "out of memory reading inventory");
    }
    return -2;
  }
  return 0;
}

static const AuditInvEntry *audit_inventory_find(const AuditInventory *inv,
                                                 const char *id) {
  if (inv == NULL || id == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < inv->count; i++) {
    if (strcmp(inv->items[i].id, id) == 0) {
      return &inv->items[i];
    }
  }
  return NULL;
}

static const AuditSite *audit_report_site_by_id(const AuditReport *r,
                                                const char *id) {
  for (size_t i = 0; i < r->sites.count; i++) {
    if (strcmp(r->sites.items[i].id, id) == 0) {
      return &r->sites.items[i];
    }
  }
  return NULL;
}

static const AuditApi *audit_report_api_by_id(const AuditReport *r,
                                              const char *id) {
  for (size_t i = 0; i < r->apis.count; i++) {
    if (strcmp(r->apis.items[i].id, id) == 0) {
      return &r->apis.items[i];
    }
  }
  return NULL;
}

/* ---- stdlib/runtime API discovery -------------------------------------- */

typedef struct AuditStrList {
  char **items;
  size_t count;
  size_t cap;
  int oom;
} AuditStrList;

static void audit_strlist_free(AuditStrList *l) {
  if (l->items != NULL) {
    for (size_t i = 0; i < l->count; i++) {
      free(l->items[i]);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

static int audit_strlist_contains(const AuditStrList *l, const char *s) {
  for (size_t i = 0; i < l->count; i++) {
    if (strcmp(l->items[i], s) == 0) {
      return 1;
    }
  }
  return 0;
}

static void audit_strlist_add(AuditStrList *l, const char *s) {
  if (l->oom || s == NULL || s[0] == '\0' || audit_strlist_contains(l, s)) {
    return;
  }
  if (l->count == l->cap) {
    size_t cap = l->cap == 0 ? 8u : l->cap * 2u;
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
  l->items[l->count] = audit_strdup_n(s, strlen(s));
  if (l->items[l->count] == NULL) {
    l->oom = 1;
    return;
  }
  l->count++;
}

static int audit_str_cmp(const void *a, const void *b) {
  const char *const *sa = (const char *const *)a;
  const char *const *sb = (const char *const *)b;
  return strcmp(*sa, *sb);
}

static int audit_runtime_primitive_name(const char *name) {
  for (size_t i = 0; i < (size_t)lang_builtin_fn_count(); i++) {
    const LangBuiltinFnSig *sig = lang_builtin_fn((unsigned)i);
    if (sig != NULL && sig->name != NULL && strcmp(sig->name, name) == 0) {
      return 1;
    }
  }
  static const char *const exact[] = {
      "sleep_ns", "monotonic_ns", "join", "join_value", "join_timeout",
      "join_timeout_value", "cancel", "scope_enter", "scope_exit"};
  for (size_t i = 0; i < sizeof(exact) / sizeof(exact[0]); i++) {
    if (strcmp(name, exact[i]) == 0) {
      return 1;
    }
  }
  static const char *const prefixes[] = {"chan_", "mutex_", "rwlock_",
                                         "atomic_", "task_", "timer_"};
  for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
    size_t n = strlen(prefixes[i]);
    if (strncmp(name, prefixes[i], n) == 0) {
      return 1;
    }
  }
  return 0;
}

typedef struct AuditFnInfo {
  char name[128];
  int is_pub;
  size_t open_tok;
  size_t close_tok;
  uint32_t line;
  uint32_t column;
  AuditStrList prims;
  AuditStrList calls;
  int touched;
} AuditFnInfo;

typedef struct AuditFnList {
  AuditFnInfo *items;
  size_t count;
  size_t cap;
  int oom;
} AuditFnList;

static void audit_fnlist_free(AuditFnList *l) {
  if (l->items != NULL) {
    for (size_t i = 0; i < l->count; i++) {
      audit_strlist_free(&l->items[i].prims);
      audit_strlist_free(&l->items[i].calls);
    }
    free(l->items);
  }
  memset(l, 0, sizeof(*l));
}

static int audit_token_ident_name(const char *src, size_t len,
                                  const LangToken *tok, char *out,
                                  size_t cap) {
  if (tok->kind != LANG_TOK_IDENT) {
    return 0;
  }
  size_t off = (size_t)tok->offset;
  size_t n = (size_t)tok->length;
  if (off > len || n == 0 || n > len - off || n >= cap) {
    return 0;
  }
  memcpy(out, src + off, n);
  out[n] = '\0';
  return 1;
}

static void audit_make_api_id(const char *file, const char *fn, char *out,
                              size_t cap) {
  const char *p = audit_norm_path(file);
  size_t n = strlen(p);
  if (n > 5u && strcmp(p + n - 5u, ".lore") == 0) {
    n -= 5u;
  }
  size_t used = 0;
  int rc = snprintf(out, cap, "api.");
  if (rc > 0) {
    used = (size_t)rc < cap ? (size_t)rc : cap - 1u;
  }
  for (size_t i = 0; i < n && used + 2u < cap; i++) {
    char c = p[i];
    if (c == '/' || c == '\\') {
      c = '.';
    }
    out[used++] = c;
  }
  if (used + 2u < cap) {
    out[used++] = '.';
  }
  size_t fl = strlen(fn);
  for (size_t i = 0; i < fl && used + 1u < cap; i++) {
    out[used++] = fn[i];
  }
  out[used] = '\0';
}

static int audit_asm_token_name(const char *src, size_t len,
                                const LangToken *tok, char *out, size_t cap) {
  if (!audit_token_ident_name(src, len, tok, out, cap)) {
    return 0;
  }
  return strcmp(out, "asm") == 0 || strcmp(out, "__asm__") == 0 ||
         strcmp(out, "__asm") == 0;
}

static void audit_discover_apis(const char *src, size_t len,
                                const LangToken *tokens, size_t n_tokens,
                                const char *file, AuditReport *report) {
  AuditStrList extern_names;
  memset(&extern_names, 0, sizeof(extern_names));
  for (size_t i = 0; i + 3u < n_tokens; i++) {
    const LangToken *tok = &tokens[i];
    int is_extern = tok->kind == LANG_TOK_KW_EXTERN ||
                    audit_tok_ident_eq(src, len, tok, "extern");
    if (!is_extern) {
      continue;
    }
    const LangToken *abi = &tokens[i + 1u];
    const LangToken *fn = &tokens[i + 2u];
    const LangToken *name = &tokens[i + 3u];
    if (abi->kind == LANG_TOK_STRING && fn->kind == LANG_TOK_KW_FN) {
      char nm[128];
      if (audit_token_ident_name(src, len, name, nm, sizeof(nm))) {
        audit_strlist_add(&extern_names, nm);
      }
    }
  }
  AuditFnList fns;
  memset(&fns, 0, sizeof(fns));
  for (size_t i = 0; i < n_tokens; i++) {
    const LangToken *tok = &tokens[i];
    if (tok->kind != LANG_TOK_KW_FN || i + 1u >= n_tokens) {
      continue;
    }
    char fn_name[128];
    if (!audit_token_ident_name(src, len, &tokens[i + 1u], fn_name,
                                sizeof(fn_name))) {
      continue;
    }
    size_t b = i + 2u;
    while (b < n_tokens) {
      if (tokens[b].kind == LANG_TOK_LBRACE ||
          tokens[b].kind == LANG_TOK_SEMI ||
          tokens[b].kind == LANG_TOK_EOF) {
        break;
      }
      /* Contextual `needs { ... }` / `provide { ... }` clauses precede the
       * body brace; skip the clause block instead of mistaking it for the
       * function body. */
      if ((audit_tok_ident_eq(src, len, &tokens[b], "needs") ||
           audit_tok_ident_eq(src, len, &tokens[b], "provide")) &&
          b + 1u < n_tokens &&
          tokens[b + 1u].kind == LANG_TOK_LBRACE) {
        size_t nb = b + 1u;
        unsigned d = 0u;
        for (; nb < n_tokens; nb++) {
          if (tokens[nb].kind == LANG_TOK_LBRACE) {
            d++;
          } else if (tokens[nb].kind == LANG_TOK_RBRACE) {
            if (d > 0u) {
              d--;
            }
            if (d == 0u) {
              break;
            }
          } else if (tokens[nb].kind == LANG_TOK_EOF) {
            break;
          }
        }
        b = nb + 1u;
        continue;
      }
      b++;
    }
    if (b >= n_tokens || tokens[b].kind != LANG_TOK_LBRACE) {
      continue;
    }
    unsigned depth = 0;
    size_t e = b;
    for (; e < n_tokens; e++) {
      if (tokens[e].kind == LANG_TOK_LBRACE) {
        depth++;
      } else if (tokens[e].kind == LANG_TOK_RBRACE) {
        if (depth > 0) {
          depth--;
        }
        if (depth == 0) {
          break;
        }
      } else if (tokens[e].kind == LANG_TOK_EOF) {
        break;
      }
    }
    if (fns.count == fns.cap) {
      size_t cap = fns.cap == 0 ? 16u : fns.cap * 2u;
      if (cap < fns.cap) {
        fns.oom = 1;
        break;
      }
      AuditFnInfo *grown =
          (AuditFnInfo *)realloc(fns.items, cap * sizeof(*grown));
      if (grown == NULL) {
        fns.oom = 1;
        break;
      }
      fns.items = grown;
      fns.cap = cap;
    }
    AuditFnInfo *fi = &fns.items[fns.count++];
    memset(fi, 0, sizeof(*fi));
    (void)snprintf(fi->name, sizeof(fi->name), "%s", fn_name);
    fi->is_pub = i > 0 && tokens[i - 1u].kind == LANG_TOK_KW_PUB;
    fi->open_tok = b;
    fi->close_tok = e;
    fi->line = tok->line;
    fi->column = tok->column;
  }
  for (size_t f = 0; f < fns.count; f++) {
    AuditFnInfo *fi = &fns.items[f];
    for (size_t i = fi->open_tok + 1u; i < fi->close_tok; i++) {
      const LangToken *tok = &tokens[i];
      if (tok->kind == LANG_TOK_KW_UNCHECKED) {
        audit_strlist_add(&fi->prims, "unsafe:unchecked");
        continue;
      }
      char nm[128];
      if (audit_asm_token_name(src, len, tok, nm, sizeof(nm)) &&
          i + 1u < fi->close_tok &&
          (tokens[i + 1u].kind == LANG_TOK_LPAREN ||
           tokens[i + 1u].kind == LANG_TOK_BANG ||
           tokens[i + 1u].kind == LANG_TOK_STRING)) {
        audit_strlist_add(&fi->prims, "unsafe:inline_asm");
        continue;
      }
      int is_mut = 0;
      size_t stars = 0;
      size_t tidx = 0;
      if (tok->kind == LANG_TOK_STAR &&
          audit_raw_ptr_at(src, len, tokens, n_tokens, i, &is_mut, &stars,
                           &tidx)) {
        audit_strlist_add(&fi->prims, "unsafe:raw_ptr");
        continue;
      }
      if (tok->kind == LANG_TOK_AT && i + 1u < fi->close_tok &&
          audit_tok_ident_eq(src, len, &tokens[i + 1u], "repr")) {
        audit_strlist_add(&fi->prims, "unsafe:ffi_repr_c");
        continue;
      }
      if (!audit_token_ident_name(src, len, tok, nm, sizeof(nm))) {
        continue;
      }
      size_t next = i + 1u;
      while (next < fi->close_tok && tokens[next].kind == LANG_TOK_COLONCOLON) {
        next++;
      }
      if (next < fi->close_tok && tokens[next].kind == LANG_TOK_LPAREN) {
        if (audit_runtime_primitive_name(nm) ||
            audit_strlist_contains(&extern_names, nm)) {
          audit_strlist_add(&fi->prims, nm);
        } else {
          audit_strlist_add(&fi->calls, nm);
        }
      }
    }
  }
  for (size_t pass = 0; pass < fns.count; pass++) {
    int changed = 0;
    for (size_t f = 0; f < fns.count; f++) {
      AuditFnInfo *fi = &fns.items[f];
      for (size_t c = 0; c < fi->calls.count; c++) {
        for (size_t g = 0; g < fns.count; g++) {
          if (g == f || strcmp(fns.items[g].name, fi->calls.items[c]) != 0) {
            continue;
          }
          if (fns.items[g].prims.count == 0) {
            continue;
          }
          for (size_t p = 0; p < fns.items[g].prims.count; p++) {
            if (!audit_strlist_contains(&fi->prims,
                                        fns.items[g].prims.items[p])) {
              audit_strlist_add(&fi->prims, fns.items[g].prims.items[p]);
              changed = 1;
            }
          }
        }
      }
    }
    if (!changed) {
      break;
    }
  }
  for (size_t f = 0; f < fns.count; f++) {
    AuditFnInfo *fi = &fns.items[f];
    if (!fi->is_pub || fi->prims.count == 0) {
      continue;
    }
    if (fi->prims.count > 1) {
      qsort(fi->prims.items, fi->prims.count, sizeof(fi->prims.items[0]),
            audit_str_cmp);
    }
    char prims[1024];
    prims[0] = '\0';
    size_t used = 0;
    for (size_t p = 0; p < fi->prims.count; p++) {
      int n = snprintf(prims + used, sizeof(prims) - used, "%s%s",
                       p == 0 ? "" : ",", fi->prims.items[p]);
      if (n > 0) {
        size_t add = (size_t)n;
        used = used + add < sizeof(prims) ? used + add : sizeof(prims) - 1u;
      }
    }
    char id[1024];
    audit_make_api_id(file, fi->name, id, sizeof(id));
    audit_api_add(&report->apis, id, file, fi->line, fi->column, fi->name,
                  prims);
  }
  audit_strlist_free(&extern_names);
  audit_fnlist_free(&fns);
}

typedef struct AuditFnFrame {
  char name[128];
  int depth;
  size_t unchecked_ord;
} AuditFnFrame;

static const AuditInvEntry *audit_inv_lookup(const AuditReport *report,
                                             const char *id) {
  if (!report->have_inventory) {
    return NULL;
  }
  return audit_inventory_find(&report->inventory, id);
}

static int audit_inv_covers_site(const AuditInvEntry *e) {
  if (e == NULL) {
    return 0;
  }
  return strcmp(e->status, "proved") == 0 ||
         strcmp(e->status, "audited") == 0 ||
         strcmp(e->status, "waived") == 0;
}

static int audit_site_justify(AuditReport *report, AuditAnnots *annots,
                              AuditSite *site, uint32_t line,
                              uint32_t open_line, uint32_t close_line,
                              int have_block, char *detail, size_t detail_cap,
                              const char *reason, size_t reason_len) {
  int justified = reason_len > 0;
  if (justified) {
    audit_detail_set(detail, detail_cap, reason, reason_len);
  }
  AuditAnnot *a = audit_find_annotation(annots, line, open_line, close_line,
                                        have_block);
  if (a != NULL) {
    if (a->kind == ANNOT_WAIVER_VALID) {
      if (strcmp(a->waiver_id, site->id) != 0) {
        char msg[512];
        (void)snprintf(msg, sizeof(msg),
                       "%s:%lu: waiver ID '%s' does not bind to site '%s'",
                       site->file, (unsigned long)a->line, a->waiver_id,
                       site->id);
        audit_report_violation(report, "waiver_unbound", "E0346",
                               site->file, a->line, 1u, msg);
        justified = 1;
      } else if (!justified) {
        justified = 1;
        audit_detail_set(detail, detail_cap, a->text, a->text_len);
      }
      a->used = 1;
    } else if (!justified) {
      a->used = 1;
      justified = 1;
      audit_detail_set(detail, detail_cap, a->text, a->text_len);
    }
  }
  if (!justified && report->have_registry) {
    const LangWaiverEntry *w = lang_waiver_registry_find(&report->registry,
                                                         site->id);
    if (w != NULL) {
      justified = 1;
      char tmp[320];
      (void)snprintf(tmp, sizeof(tmp), "registry waiver: %s", w->reason);
      audit_detail_set(detail, detail_cap, tmp, strlen(tmp));
    }
  }
  if (!justified) {
    const AuditInvEntry *inv = audit_inv_lookup(report, site->id);
    if (audit_inv_covers_site(inv)) {
      justified = 1;
      char tmp[320];
      (void)snprintf(tmp, sizeof(tmp), "inventory %s: %s", inv->status,
                     inv->reason);
      audit_detail_set(detail, detail_cap, tmp, strlen(tmp));
    }
  }
  site->justified = justified;
  if (justified && detail_cap > 1u) {
    free(site->justification);
    site->justification = audit_strdup_n(detail, strlen(detail));
    if (site->justification == NULL) {
      report->sites.oom = 1;
    }
  }
  return justified;
}

static void audit_unchecked_id(const char *src, size_t len,
                               const LangToken *tokens, size_t n_tokens,
                               size_t i, const AuditFnFrame *frames,
                               size_t nframes, const char *display_path,
                               const LangToken *tok, char *id, size_t idcap) {
  /* Unchecked impl opt-in: `unchecked "reason" [requires ...] impl Trait for Type`. */
  size_t term = i + 1u;
  size_t impl_idx = (size_t)-1;
  while (term < n_tokens && tokens[term].kind != LANG_TOK_EOF &&
         tokens[term].kind != LANG_TOK_LBRACE &&
         tokens[term].kind != LANG_TOK_SEMI) {
    if (tokens[term].kind == LANG_TOK_KW_IMPL && impl_idx == (size_t)-1) {
      impl_idx = term;
    }
    term++;
  }
  if (impl_idx != (size_t)-1) {
    char trait[128] = "";
    char ty[128] = "";
    if (impl_idx + 1u < term) {
      audit_token_slice_text(src, len, &tokens[impl_idx + 1u], trait,
                             sizeof(trait));
    }
    for (size_t k = impl_idx + 1u; k < term; k++) {
      if (tokens[k].kind == LANG_TOK_KW_FOR && k + 1u < term) {
        audit_token_slice_text(src, len, &tokens[k + 1u], ty, sizeof(ty));
        break;
      }
    }
    if (trait[0] != '\0' && ty[0] != '\0') {
      (void)snprintf(id, idcap, "impl.%s.%s.unchecked.0", trait, ty);
      return;
    }
  }
  if (nframes > 0) {
    const AuditFnFrame *fr = &frames[nframes - 1u];
    (void)snprintf(id, idcap, "fn.%s.unchecked.%lu", fr->name,
                   (unsigned long)fr->unchecked_ord);
    return;
  }
  (void)snprintf(id, idcap, "unchecked.%s:%lu:%lu",
                 audit_norm_path(display_path), (unsigned long)tok->line,
                 (unsigned long)tok->column);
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
    audit_annots_free(&annots);
    free(comments.items);
    lang_tokens_free(tokens);
    return 1;
  }

  AuditFnFrame frames[64];
  size_t nframes = 0;
  int brace_depth = 0;
  char pending_fn[128];
  pending_fn[0] = '\0';

  for (size_t i = 0; i < n_tokens; i++) {
    const LangToken *tok = &tokens[i];
    if (tok->kind == LANG_TOK_EOF) {
      break;
    }
    if (tok->kind == LANG_TOK_KW_FN && i + 1u < n_tokens &&
        tokens[i + 1u].kind == LANG_TOK_IDENT) {
      audit_token_slice_text(src, len, &tokens[i + 1u], pending_fn,
                             sizeof(pending_fn));
    } else if (tok->kind == LANG_TOK_SEMI) {
      pending_fn[0] = '\0';
    } else if (tok->kind == LANG_TOK_LBRACE) {
      brace_depth++;
      if (pending_fn[0] != '\0' && nframes < sizeof(frames) / sizeof(frames[0])) {
        AuditFnFrame *fr = &frames[nframes++];
        (void)snprintf(fr->name, sizeof(fr->name), "%s", pending_fn);
        fr->depth = brace_depth;
        fr->unchecked_ord = 0;
        pending_fn[0] = '\0';
      }
    } else if (tok->kind == LANG_TOK_RBRACE) {
      if (nframes > 0 && frames[nframes - 1u].depth == brace_depth) {
        nframes--;
      }
      if (brace_depth > 0) {
        brace_depth--;
      }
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
      char id[768];
      audit_unchecked_id(src, len, tokens, n_tokens, i, frames, nframes,
                         display_path, tok, id, sizeof(id));
      char detail[320];
      detail[0] = '\0';
      int preceded_by_fn = nframes > 0 && frames[nframes - 1u].depth <= brace_depth &&
                           strstr(id, ".unchecked.") != NULL &&
                           strncmp(id, "fn.", 3u) == 0;
      if (preceded_by_fn) {
        frames[nframes - 1u].unchecked_ord++;
      }
      AuditSite *site = audit_site_add_full(&report->sites,
                                            AUDIT_KIND_UNCHECKED, id,
                                            display_path, tok->line,
                                            tok->column, "unjustified", 0);
      if (site != NULL) {
        int justified = audit_site_justify(
            report, &annots, site, tok->line, open_line, close_line,
            have_block, detail, sizeof(detail), reason, reason_len);
        if (!justified) {
          report->unjustified++;
          audit_detail_set(detail, sizeof(detail), "unjustified", 11u);
        }
        free(site->detail);
        site->detail = audit_strdup_n(detail, strlen(detail));
        if (site->detail == NULL) {
          report->sites.oom = 1;
        }
      }
      continue;
    }

    if ((tok->kind == LANG_TOK_KW_EXTERN ||
         audit_tok_ident_eq(src, len, tok, "extern")) && i + 2u < n_tokens) {
      const LangToken *abi = &tokens[i + 1u];
      const LangToken *fn_tok = &tokens[i + 2u];
      if (abi->kind == LANG_TOK_STRING && fn_tok->kind == LANG_TOK_KW_FN) {
        char abi_text[32];
        audit_token_slice_text(src, len, abi, abi_text, sizeof(abi_text));
        char name[80];
        name[0] = '\0';
        if (i + 3u < n_tokens && tokens[i + 3u].kind == LANG_TOK_IDENT) {
          audit_token_slice_text(src, len, &tokens[i + 3u], name,
                                 sizeof(name));
        }
        if (strcmp(abi_text, "\"C\"") == 0) {
          char detail[192];
          if (name[0] != '\0') {
            (void)snprintf(detail, sizeof(detail), "extern \"C\" fn %s", name);
          } else {
            (void)snprintf(detail, sizeof(detail), "extern \"C\"");
          }
          char id[768];
          (void)snprintf(id, sizeof(id), "extern.%s:%lu:%lu",
                         audit_norm_path(display_path),
                         (unsigned long)tok->line,
                         (unsigned long)tok->column);
          AuditSite *site = audit_site_add_full(
              &report->sites, AUDIT_KIND_EXTERN, id, display_path, tok->line,
              tok->column, detail, 0);
          if (site != NULL) {
            char jd[256];
            int ok = audit_site_justify(report, &annots, site, tok->line,
                                        tok->line, tok->line, 0, jd,
                                        sizeof(jd), NULL, 0);
            if (!ok) {
              report->unjustified_other++;
            }
          }
        } else if (strcmp(abi_text, "\"lang\"") == 0) {
          char detail[192];
          if (name[0] != '\0') {
            (void)snprintf(detail, sizeof(detail), "extern \"lang\" fn %s",
                           name);
          } else {
            (void)snprintf(detail, sizeof(detail), "extern \"lang\"");
          }
          char id[768];
          (void)snprintf(id, sizeof(id), "runtime.%s:%lu:%lu",
                         audit_norm_path(display_path),
                         (unsigned long)tok->line,
                         (unsigned long)tok->column);
          AuditSite *site = audit_site_add_full(
              &report->sites, AUDIT_KIND_RUNTIME, id, display_path, tok->line,
              tok->column, detail, 0);
          if (site != NULL) {
            char jd[256];
            int ok = audit_site_justify(report, &annots, site, tok->line,
                                        tok->line, tok->line, 0, jd,
                                        sizeof(jd), NULL, 0);
            if (!ok) {
              report->unjustified_other++;
            }
          }
        }
      }
    }

    if (tok->kind == LANG_TOK_AT && i + 1u < n_tokens &&
        audit_tok_ident_eq(src, len, &tokens[i + 1u], "repr")) {
      int is_c = 0;
      size_t j = i + 2u;
      if (j < n_tokens && tokens[j].kind == LANG_TOK_LPAREN) {
        for (size_t k = j + 1u; k < n_tokens &&
                                tokens[k].kind != LANG_TOK_RPAREN &&
                                tokens[k].kind != LANG_TOK_EOF;
             k++) {
          if (audit_tok_ident_eq(src, len, &tokens[k], "c")) {
            is_c = 1;
            break;
          }
        }
      }
      if (is_c) {
        char detail[128];
        (void)snprintf(detail, sizeof(detail), "@repr(c)");
        char id[768];
        (void)snprintf(id, sizeof(id), "ffi.%s:%lu:%lu",
                       audit_norm_path(display_path),
                       (unsigned long)tok->line, (unsigned long)tok->column);
        AuditSite *site = audit_site_add_full(
            &report->sites, AUDIT_KIND_FFI, id, display_path, tok->line,
            tok->column, detail, 0);
        if (site != NULL) {
          char jd[256];
          int ok = audit_site_justify(report, &annots, site, tok->line,
                                      tok->line, tok->line, 0, jd, sizeof(jd),
                                      NULL, 0);
          if (!ok) {
            report->unjustified_other++;
          }
        }
      }
    }

    char asm_name[64];
    if (audit_asm_token_name(src, len, tok, asm_name, sizeof(asm_name))) {
      int is_asm = 0;
      if (i > 0 && tokens[i - 1u].kind == LANG_TOK_AT) {
        is_asm = 1;
      } else if (i + 1u < n_tokens &&
                 (tokens[i + 1u].kind == LANG_TOK_LPAREN ||
                  tokens[i + 1u].kind == LANG_TOK_LBRACE ||
                  tokens[i + 1u].kind == LANG_TOK_BANG ||
                  tokens[i + 1u].kind == LANG_TOK_STRING)) {
        is_asm = 1;
      }
      if (is_asm) {
        char detail[128];
        (void)snprintf(detail, sizeof(detail), "%s inline asm", asm_name);
        char id[768];
        (void)snprintf(id, sizeof(id), "inline_asm.%s:%lu:%lu",
                       audit_norm_path(display_path),
                       (unsigned long)tok->line, (unsigned long)tok->column);
        AuditSite *site = audit_site_add_full(
            &report->sites, AUDIT_KIND_INLINE_ASM, id, display_path,
            tok->line, tok->column, detail, 0);
        if (site != NULL) {
          char jd[256];
          int ok = audit_site_justify(report, &annots, site, tok->line,
                                      tok->line, tok->line, 0, jd, sizeof(jd),
                                      NULL, 0);
          if (!ok) {
            report->unjustified_other++;
          }
        }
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
        char id[768];
        (void)snprintf(id, sizeof(id), "raw_ptr.%s:%lu:%lu",
                       audit_norm_path(display_path),
                       (unsigned long)tok->line, (unsigned long)tok->column);
        AuditSite *site = audit_site_add_full(
            &report->sites, AUDIT_KIND_RAW_PTR, id, display_path, tok->line,
            tok->column, detail, 0);
        if (site != NULL) {
          char jd[256];
          int ok = audit_site_justify(report, &annots, site, tok->line,
                                      tok->line, tok->line, 0, jd, sizeof(jd),
                                      NULL, 0);
          if (!ok) {
            report->unjustified_other++;
          }
        }
      }
    }
  }

  /* Every source `// waiver: <id>` directive must bind to a real site. */
  for (size_t i = 0; i < annots.count; i++) {
    const AuditAnnot *a = &annots.items[i];
    if (a->kind == ANNOT_WAIVER_VALID && !a->used) {
      char msg[512];
      (void)snprintf(msg, sizeof(msg),
                     "%s:%lu: waiver ID '%s' is not bound to any unsafe site "
                     "(unknown or stale source waiver)",
                     display_path, (unsigned long)a->line, a->waiver_id);
      audit_report_violation(report, "waiver_unbound", "E0346",
                             display_path, a->line, 1u, msg);
    }
  }

  audit_discover_apis(src, len, tokens, n_tokens, display_path, report);

  audit_annots_free(&annots);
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
         policy->waiver_budget < 0 && policy->waiver_id_count == 0 &&
         policy->waivers_file == NULL && policy->inventory_file == NULL;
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
  fputs("],\"waivers_file\":", stdout);
  if (policy->waivers_file != NULL) {
    audit_json_string(stdout, policy->waivers_file);
  } else {
    fputs("null", stdout);
  }
  fputs(",\"inventory_file\":", stdout);
  if (policy->inventory_file != NULL) {
    audit_json_string(stdout, policy->inventory_file);
  } else {
    fputs("null", stdout);
  }
  fputs(",\"non_default\":", stdout);
  fputs(audit_policy_is_default(policy) ? "false" : "true", stdout);
  fputc('}', stdout);
}

static void audit_emit_json(const AuditReport *report, int ok) {
  size_t counts[7] = {0, 0, 0, 0, 0, 0, 0};
  for (size_t i = 0; i < report->sites.count; i++) {
    AuditKind k = report->sites.items[i].kind;
    if ((unsigned)k < 7u) {
      counts[(unsigned)k]++;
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
    fputs(",\"id\":", stdout);
    audit_json_string(stdout, s->id);
    fputs(",\"file\":", stdout);
    audit_json_string(stdout, s->file);
    fprintf(stdout,
            ",\"line\":%lu,\"column\":%lu,\"justified\":%s,\"detail\":",
            (unsigned long)s->line, (unsigned long)s->column,
            s->justified ? "true" : "false");
    audit_json_string(stdout, s->detail);
    fputs(",\"justification\":", stdout);
    if (s->justification != NULL) {
      audit_json_string(stdout, s->justification);
    } else {
      fputs("null", stdout);
    }
    fputc('}', stdout);
  }
  fputs("],\"apis\":[", stdout);
  for (size_t i = 0; i < report->apis.count; i++) {
    const AuditApi *a = &report->apis.items[i];
    if (i > 0) {
      fputc(',', stdout);
    }
    fputs("{\"id\":", stdout);
    audit_json_string(stdout, a->id);
    fputs(",\"file\":", stdout);
    audit_json_string(stdout, a->file);
    fprintf(stdout, ",\"line\":%lu,\"column\":%lu,\"fn\":",
            (unsigned long)a->line, (unsigned long)a->column);
    audit_json_string(stdout, a->fn);
    fputs(",\"primitives\":[", stdout);
    const char *p = a->primitives;
    int first = 1;
    while (p != NULL && *p != '\0') {
      const char *comma = strchr(p, ',');
      size_t n = comma != NULL ? (size_t)(comma - p) : strlen(p);
      char item[160];
      if (n >= sizeof(item)) {
        n = sizeof(item) - 1u;
      }
      memcpy(item, p, n);
      item[n] = '\0';
      if (!first) {
        fputc(',', stdout);
      }
      audit_json_string(stdout, item);
      first = 0;
      p = comma != NULL ? comma + 1 : NULL;
    }
    fputs("]}", stdout);
  }
  fprintf(stdout,
          "],\"summary\":{\"unchecked\":%lu,\"extern\":%lu,\"raw_ptr\":%lu,"
          "\"inline_asm\":%lu,\"ffi\":%lu,\"runtime\":%lu,\"waivers\":%lu,"
          "\"apis\":%lu}",
          (unsigned long)counts[0], (unsigned long)counts[1],
          (unsigned long)counts[2], (unsigned long)counts[3],
          (unsigned long)counts[4], (unsigned long)counts[5],
          (unsigned long)counts[6], (unsigned long)report->apis.count);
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
  size_t n_asm = 0;
  size_t n_ffi = 0;
  size_t n_runtime = 0;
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
      case AUDIT_KIND_INLINE_ASM:
        n_asm++;
        break;
      case AUDIT_KIND_FFI:
        n_ffi++;
        break;
      case AUDIT_KIND_RUNTIME:
        n_runtime++;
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
  if (n_asm > 0 || n_ffi > 0 || n_runtime > 0 || report->apis.count > 0) {
    fprintf(stderr,
            "audit: inline_asm=%lu ffi=%lu runtime=%lu apis=%lu\n",
            (unsigned long)n_asm, (unsigned long)n_ffi,
            (unsigned long)n_runtime, (unsigned long)report->apis.count);
  }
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
  free(policy->waivers_file);
  free(policy->inventory_file);
  lang_audit_policy_init(policy);
}

static int audit_policy_set_path(char **dst, const char *path) {
  free(*dst);
  *dst = NULL;
  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  *dst = audit_strdup_n(path, strlen(path));
  return *dst != NULL ? 0 : -1;
}

int lang_audit_policy_set_waivers_file(LangAuditPolicy *policy,
                                       const char *path) {
  if (policy == NULL) {
    return -1;
  }
  return audit_policy_set_path(&policy->waivers_file, path);
}

int lang_audit_policy_set_inventory_file(LangAuditPolicy *policy,
                                         const char *path) {
  if (policy == NULL) {
    return -1;
  }
  return audit_policy_set_path(&policy->inventory_file, path);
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

static int audit_parse_quoted_path(const char *value, char *out,
                                   size_t outcap) {
  size_t vlen = strlen(value);
  if (vlen < 2u || value[0] != '"' || value[vlen - 1u] != '"') {
    return -1;
  }
  size_t n = 0;
  for (size_t i = 1u; i + 1u < vlen; i++) {
    char c = value[i];
    if (c == '\\') {
      i++;
      if (i + 1u >= vlen) {
        return -1;
      }
      char e = value[i];
      if (e != '\\' && e != '"') {
        return -1;
      }
      c = e;
    } else if (c == '"') {
      return -1;
    }
    if (n + 1u >= outcap) {
      return -1;
    }
    out[n++] = c;
  }
  out[n] = '\0';
  return n > 0 ? 0 : -1;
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
    } else if (strcmp(key, "waivers_file") == 0 ||
               strcmp(key, "inventory_file") == 0) {
      char pbuf[512];
      if (audit_parse_quoted_path(value, pbuf, sizeof(pbuf)) != 0) {
        audit_set_err(errbuf, errcap,
                      "%s:%lu: expected quoted path for %s", path,
                      (unsigned long)lineno, key);
        rc = -2;
        break;
      }
      int prc = strcmp(key, "waivers_file") == 0
                    ? lang_audit_policy_set_waivers_file(policy, pbuf)
                    : lang_audit_policy_set_inventory_file(policy, pbuf);
      if (prc != 0) {
        audit_set_err(errbuf, errcap, "out of memory");
        rc = -1;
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
  lang_waiver_registry_init(&report.registry);
  int config_error = 0;
  if (effective->waivers_file != NULL) {
    char werr[512];
    werr[0] = '\0';
    int wr = lang_waiver_registry_load(effective->waivers_file,
                                       &report.registry, werr, sizeof(werr));
    if (wr != 0) {
      char msg[768];
      (void)snprintf(msg, sizeof(msg), "%s: %s", effective->waivers_file,
                     werr[0] != '\0' ? werr : "invalid waiver registry");
      audit_error_add(&report.errors, effective->waivers_file, "E0346", msg,
                      1u, 1u);
      if (!json) {
        fprintf(stderr, "audit: %s [E0346]\n", msg);
      }
      config_error = 1;
    } else {
      report.have_registry = 1;
    }
  }
  if (!config_error && effective->inventory_file != NULL) {
    char ierr[512];
    ierr[0] = '\0';
    int ir = audit_inventory_load(effective->inventory_file, &report.inventory,
                                  ierr, sizeof(ierr));
    if (ir != 0) {
      char msg[768];
      (void)snprintf(msg, sizeof(msg), "%s: %s", effective->inventory_file,
                     ierr[0] != '\0' ? ierr : "invalid safety inventory");
      audit_error_add(&report.errors, effective->inventory_file, "E0346", msg,
                      1u, 1u);
      if (!json) {
        fprintf(stderr, "audit: %s [E0346]\n", msg);
      }
      config_error = 1;
    } else {
      report.have_inventory = 1;
    }
  }

  int io_error = 0;
  if (!config_error) {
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
      if (report.sites.oom || report.errors.oom || report.violations.oom ||
          report.apis.oom || report.source_waivers.oom) {
        fprintf(stderr, "lang: error: out of memory\n");
        break;
      }
    }
  }

  if (report.sites.count > 1) {
    qsort(report.sites.items, report.sites.count,
          sizeof(report.sites.items[0]), audit_site_cmp);
  }

  /* Bind every waiver-registry entry to a real site or audited API; stale or
   * unknown entries fail closed. */
  if (!config_error && report.have_registry) {
    for (size_t i = 0; i < report.registry.count; i++) {
      const char *id = report.registry.items[i].id;
      if (audit_report_site_by_id(&report, id) == NULL &&
          audit_report_api_by_id(&report, id) == NULL) {
        char msg[640];
        (void)snprintf(msg, sizeof(msg),
                       "waiver ID '%s' does not bind to any discovered site or "
                       "API (unknown or stale waiver)",
                       id);
        audit_report_violation(&report, "waiver_unknown", "E0346",
                               effective->waivers_file, 1u, 1u, msg);
      }
    }
  }

  /* Validate the machine-readable safety inventory against discovered stdlib
   * APIs and unsafe sites. */
  if (!config_error && report.have_inventory) {
    for (size_t i = 0; i < report.inventory.count; i++) {
      const AuditInvEntry *e = &report.inventory.items[i];
      int is_site = audit_report_site_by_id(&report, e->id) != NULL;
      int is_api = audit_report_api_by_id(&report, e->id) != NULL;
      if (!is_site && !is_api) {
        char msg[640];
        (void)snprintf(msg, sizeof(msg),
                       "inventory entry '%s' does not match any discovered "
                       "site or stdlib API (unknown or stale entry)",
                       e->id);
        audit_report_violation(&report, "inventory_unknown", "E0346",
                               effective->inventory_file, 1u, 1u, msg);
      }
      int known_status = strcmp(e->status, "proved") == 0 ||
                         strcmp(e->status, "audited") == 0 ||
                         strcmp(e->status, "waived") == 0;
      if (!known_status) {
        char msg[640];
        (void)snprintf(msg, sizeof(msg),
                       "inventory entry '%s' has invalid status '%s' "
                       "(expected proved|audited|waived)",
                       e->id, e->status);
        audit_report_violation(&report, "inventory_status", "E0346",
                               effective->inventory_file, 1u, 1u, msg);
      }
      if (!e->has_reason || e->reason[0] == '\0') {
        char msg[640];
        (void)snprintf(msg, sizeof(msg),
                       "inventory entry '%s' requires a non-empty reason",
                       e->id);
        audit_report_violation(&report, "inventory_reason", "E0346",
                               effective->inventory_file, 1u, 1u, msg);
      }
      if ((strcmp(e->status, "proved") == 0 ||
           strcmp(e->status, "audited") == 0) &&
          (!e->has_evidence || e->evidence[0] == '\0')) {
        char msg[640];
        (void)snprintf(msg, sizeof(msg),
                       "inventory entry '%s' (%s) requires non-empty evidence",
                       e->id, e->status);
        audit_report_violation(&report, "inventory_evidence", "E0346",
                               effective->inventory_file, 1u, 1u, msg);
      }
      if (strcmp(e->status, "waived") == 0 &&
          (!report.have_registry ||
           lang_waiver_registry_find(&report.registry, e->id) == NULL)) {
        char msg[640];
        (void)snprintf(msg, sizeof(msg),
                       "inventory entry '%s' is waived but has no matching "
                       "waiver-registry entry with a documented reason",
                       e->id);
        audit_report_violation(&report, "inventory_waiver_missing", "E0346",
                               effective->inventory_file, 1u, 1u, msg);
      }
    }
    for (size_t i = 0; i < report.apis.count; i++) {
      const AuditApi *a = &report.apis.items[i];
      if (audit_inventory_find(&report.inventory, a->id) == NULL) {
        char msg[768];
        (void)snprintf(msg, sizeof(msg),
                       "stdlib API '%s' (%s:%lu) touches runtime/unsafe "
                       "internals but has no safety-inventory entry",
                       a->id, a->file, (unsigned long)a->line);
        audit_report_violation(&report, "inventory_missing", "E0346",
                               a->file, a->line, a->column, msg);
      }
    }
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
    audit_report_violation(&report, "waiver_budget", "E0346", path, 1u, 1u,
                           msg);
  }
  int unchecked_denied = report.unjustified > 0 &&
                         effective->require_justifications != 0 &&
                         effective->allow_unproved_unchecked == 0;
  int other_denied = report.unjustified_other > 0 &&
                     effective->require_justifications != 0;
  if (unchecked_denied || other_denied) {
    char msg[256];
    (void)snprintf(msg, sizeof(msg),
                   "%lu unsafe site(s) lack justification (%lu unchecked, "
                   "%lu other)",
                   (unsigned long)(report.unjustified +
                                   report.unjustified_other),
                   (unsigned long)report.unjustified,
                   (unsigned long)report.unjustified_other);
    audit_report_violation(&report, "require_justifications", "E0346", path,
                           1u, 1u, msg);
  }
  if (report.violations.oom || report.errors.oom) {
    fprintf(stderr, "lang: error: out of memory\n");
  }
  int ok = !config_error && !io_error && !unchecked_denied && !other_denied &&
           report.malformed_waivers == 0 && report.errors.count == 0 &&
           report.violations.count == 0 && !report.sites.oom &&
           !report.errors.oom && !report.violations.oom && !report.apis.oom &&
           !report.source_waivers.oom;
  if (json) {
    audit_emit_json(&report, ok);
  } else {
    audit_emit_human(&report, ok);
  }
  int rc;
  if (config_error || io_error || report.sites.oom || report.errors.oom ||
      report.violations.oom) {
    rc = 2;
  } else {
    rc = ok ? 0 : 1;
  }
  audit_sites_free(&report.sites);
  audit_apis_free(&report.apis);
  audit_errors_free(&report.errors);
  audit_violations_free(&report.violations);
  audit_source_waivers_free(&report.source_waivers);
  audit_inventory_free(&report.inventory);
  lang_waiver_registry_free(&report.registry);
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
