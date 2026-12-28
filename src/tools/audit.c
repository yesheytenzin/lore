#include "audit.h"

#include "../frontend/diag.h"
#include "../frontend/lexer.h"

#include <dirent.h>
#include <errno.h>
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

typedef struct AuditReport {
  AuditSiteList sites;
  AuditErrorList errors;
  size_t unjustified;
  size_t malformed_waivers;
} AuditReport;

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

static int audit_is_primitive_type(LangTokenKind k) {
  switch (k) {
    case LANG_TOK_KW_VOID:
    case LANG_TOK_KW_BOOL:
    case LANG_TOK_KW_I8:
    case LANG_TOK_KW_I16:
    case LANG_TOK_KW_I32:
    case LANG_TOK_KW_I64:
    case LANG_TOK_KW_U8:
    case LANG_TOK_KW_U16:
    case LANG_TOK_KW_U32:
    case LANG_TOK_KW_U64:
    case LANG_TOK_KW_ISIZE:
    case LANG_TOK_KW_USIZE:
    case LANG_TOK_KW_F32:
    case LANG_TOK_KW_F64:
    case LANG_TOK_KW_STR:
    case LANG_TOK_KW_FN:
      return 1;
    default:
      return 0;
  }
}

static int audit_is_type_start(const LangToken *tok) {
  if (tok->kind == LANG_TOK_IDENT) {
    return 1;
  }
  return audit_is_primitive_type(tok->kind);
}

static int audit_is_expr_end(const LangToken *tok) {
  if (tok == NULL) {
    return 0;
  }
  switch (tok->kind) {
    case LANG_TOK_IDENT:
    case LANG_TOK_INT:
    case LANG_TOK_FLOAT:
    case LANG_TOK_STRING:
    case LANG_TOK_RPAREN:
    case LANG_TOK_RBRACKET:
    case LANG_TOK_RBRACE:
    case LANG_TOK_KW_TRUE:
    case LANG_TOK_KW_FALSE:
      return 1;
    default:
      return 0;
  }
}

static int audit_is_strong_type_prev(const LangToken *tok) {
  if (tok == NULL) {
    return 0;
  }
  switch (tok->kind) {
    case LANG_TOK_COLON:
    case LANG_TOK_ARROW:
    case LANG_TOK_KW_AS:
      return 1;
    default:
      return 0;
  }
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

static int audit_tok_is_primitive_name(const char *src, size_t len,
                                       const LangToken *tok) {
  if (tok == NULL || tok->kind != LANG_TOK_IDENT) {
    return 0;
  }
  static const char *const names[] = {
      "void", "bool", "i8", "i16", "i32", "i64", "u8", "u16",
      "u32", "u64", "isize", "usize", "f32", "f64", "str", "fn"};
  size_t off = (size_t)tok->offset;
  size_t n = (size_t)tok->length;
  if (off > len || n > len - off) {
    return 0;
  }
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (strlen(names[i]) == n && memcmp(src + off, names[i], n) == 0) {
      return 1;
    }
  }
  return 0;
}

/* Raw pointer heuristic: `*` followed by `mut <type>`, a primitive builtin
 * type, or a PascalCase type name in non-expression position; lowercase named
 * types are accepted after strong type position tokens (`:`, `->`, `as`). */
static int audit_raw_ptr_at(const char *src, size_t len,
                            const LangToken *tokens, size_t n_tokens,
                            size_t i, int *out_is_mut, size_t *out_type_idx) {
  if (i + 1u >= n_tokens) {
    return 0;
  }
  const LangToken *prev = i > 0 ? &tokens[i - 1u] : NULL;
  const LangToken *next = &tokens[i + 1u];
  if (next->kind == LANG_TOK_KW_MUT) {
    size_t ti = i + 2u;
    if (ti < n_tokens && audit_is_type_start(&tokens[ti])) {
      *out_is_mut = 1;
      *out_type_idx = ti;
      return 1;
    }
    return 0;
  }
  if (next->kind == LANG_TOK_STAR) {
    if (audit_is_expr_end(prev)) {
      return 0;
    }
    size_t ti = i + 2u;
    if (ti < n_tokens &&
        (audit_is_type_start(&tokens[ti]) ||
         tokens[ti].kind == LANG_TOK_KW_MUT)) {
      *out_is_mut = 0;
      *out_type_idx = i + 1u;
      return 1;
    }
    return 0;
  }
  if (audit_is_primitive_type(next->kind)) {
    *out_is_mut = 0;
    *out_type_idx = i + 1u;
    return 1;
  }
  if (next->kind != LANG_TOK_IDENT) {
    return 0;
  }
  if (audit_tok_is_primitive_name(src, len, next)) {
    *out_is_mut = 0;
    *out_type_idx = i + 1u;
    return 1;
  }
  unsigned char c0 = (unsigned char)src[next->offset];
  int upper = c0 >= 'A' && c0 <= 'Z';
  if (upper && !audit_is_expr_end(prev)) {
    *out_is_mut = 0;
    *out_type_idx = i + 1u;
    return 1;
  }
  if (audit_is_strong_type_prev(prev)) {
    *out_is_mut = 0;
    *out_type_idx = i + 1u;
    return 1;
  }
  return 0;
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
      size_t type_idx = 0;
      if (audit_raw_ptr_at(src, len, tokens, n_tokens, i, &is_mut,
                           &type_idx)) {
        char detail[128];
        char type_text[80];
        type_text[0] = '\0';
        if (type_idx < n_tokens && tokens[type_idx].kind != LANG_TOK_EOF) {
          audit_token_slice_text(src, len, &tokens[type_idx], type_text,
                                 sizeof(type_text));
        }
        if (is_mut) {
          (void)snprintf(detail, sizeof(detail), "*mut %s", type_text);
        } else if (tokens[i + 1u].kind == LANG_TOK_STAR) {
          (void)snprintf(detail, sizeof(detail), "**%s", type_text);
        } else {
          (void)snprintf(detail, sizeof(detail), "*%s", type_text);
        }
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
  fprintf(stderr,
          "audit: unchecked=%lu extern=%lu raw_ptr=%lu waivers=%lu (%s)\n",
          (unsigned long)n_unchecked, (unsigned long)n_extern,
          (unsigned long)n_raw, (unsigned long)n_waivers,
          ok ? "ok" : "failed");
}

/* ---- public API -------------------------------------------------------- */

int lang_audit_file(const char *path, int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input path for 'audit'\n");
    return 2;
  }
  struct stat st;
  if (stat(path, &st) != 0) {
    fprintf(stderr, "lang: error: cannot access '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  PathList paths;
  memset(&paths, 0, sizeof(paths));
  if (S_ISDIR(st.st_mode)) {
    if (!audit_collect_dir(path, 0, &paths) || paths.oom) {
      fprintf(stderr, "lang: error: cannot scan directory '%s': %s\n", path,
              strerror(errno));
      pathlist_free(&paths);
      return 2;
    }
    qsort(paths.items, paths.count, sizeof(paths.items[0]), audit_path_cmp);
  } else if (S_ISREG(st.st_mode)) {
    pathlist_push(&paths, path);
    if (paths.oom) {
      fprintf(stderr, "lang: error: out of memory\n");
      pathlist_free(&paths);
      return 2;
    }
  } else {
    fprintf(stderr, "lang: error: '%s' is not a regular file or directory\n",
            path);
    return 2;
  }

  AuditReport report;
  memset(&report, 0, sizeof(report));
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
    if (report.sites.oom || report.errors.oom) {
      fprintf(stderr, "lang: error: out of memory\n");
      break;
    }
  }

  if (report.sites.count > 1) {
    qsort(report.sites.items, report.sites.count,
          sizeof(report.sites.items[0]), audit_site_cmp);
  }
  int ok = !io_error && report.unjustified == 0 &&
           report.malformed_waivers == 0 && report.errors.count == 0 &&
           !report.sites.oom && !report.errors.oom;
  if (json) {
    audit_emit_json(&report, ok);
  } else {
    audit_emit_human(&report, ok);
  }
  int rc;
  if (io_error || report.sites.oom || report.errors.oom) {
    rc = 2;
  } else {
    rc = ok ? 0 : 1;
  }
  audit_sites_free(&report.sites);
  audit_errors_free(&report.errors);
  pathlist_free(&paths);
  return rc;
}
