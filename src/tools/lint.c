#include "lint.h"

#include "../frontend/ast.h"
#include "../frontend/lexer.h"
#include "../frontend/loader.h"
#include "../frontend/parser.h"
#include "../frontend/sema.h"
#include "../query/source_graph.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINT_MAX_FINDINGS 100000u
#define LINT_MAX_MESSAGE 512

typedef enum LintCodeIndex {
  LINT_CODE_W0101 = 0,
  LINT_CODE_W0102 = 1,
  LINT_CODE_W0103 = 2,
  LINT_CODE_W0104 = 3,
  LINT_CODE_W0105 = 4,
  LINT_CODE_W0106 = 5,
  LINT_CODE_W0107 = 6,
  LINT_CODE_W0200 = 7,
  LINT_CODE_COUNT = 8
} LintCodeIndex;

static const char *const k_lint_codes[LINT_CODE_COUNT] = {
    "W0101", "W0102", "W0103", "W0104", "W0105", "W0106", "W0107",
    "W0200"};

typedef struct LintBinding {
  const char *name;
  LangSpan span;
  int used;
  int report_code; /* 0 none, LINT_CODE_W0102 or LINT_CODE_W0103 */
  int has_fix;
  size_t fix_start;
  size_t fix_end;
} LintBinding;

typedef struct LintDeprecation {
  const char *name;
  const char *kind;
  const char *replacement;
} LintDeprecation;

typedef struct LintCastInfo {
  size_t offset;
  size_t length;
  const LangType *operand_type;
  const LangType *cast_type;
} LintCastInfo;

typedef struct LintCtx {
  const char *src;
  size_t len;
  const LangModule *mod;
  uint32_t *suppressed;
  size_t suppressed_cap;
  size_t suppressed_count;
  LangLintFinding *list;
  size_t count;
  size_t cap;
  LintBinding *bindings;
  size_t n_bindings;
  size_t cap_bindings;
  LintDeprecation *deps;
  size_t n_deps;
  size_t cap_deps;
  LintCastInfo *casts;
  size_t n_casts;
  size_t cap_casts;
  int loaded_analysis;
  int oom;
  LangCancelFn cancel;
  void *cancel_ud;
  int cancelled;
} LintCtx;

static void walk_block(LintCtx *ctx, const LangBlock *blk);
static void walk_stmt(LintCtx *ctx, const LangStmt *st);
static void walk_expr(LintCtx *ctx, const LangExpr *e);
static void walk_item(LintCtx *ctx, const LangItem *item);
static void walk_type(LintCtx *ctx, const LangType *t);
static void bind_pattern(LintCtx *ctx, const LangPattern *p);

static int lint_cancel_poll(LintCtx *ctx) {
  if (!ctx->cancelled && ctx->cancel != NULL &&
      ctx->cancel(ctx->cancel_ud)) {
    ctx->cancelled = 1;
  }
  return ctx->cancelled;
}

/* ---- small helpers ---------------------------------------------------- */

static char *dup_bytes(const char *s, size_t n) {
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

static int ident_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

static int code_index(const char *code) {
  for (int i = 0; i < LINT_CODE_COUNT; i++) {
    if (strcmp(code, k_lint_codes[i]) == 0) {
      return i;
    }
  }
  return -1;
}

/* ---- comment suppression directives ---------------------------------- */

/* Skip separators between directive tokens (code names, '*', 'all', reason). */
static void skip_directive_separators(const char *s, size_t len, size_t *i) {
  while (*i < len && (s[*i] == ',' || s[*i] == ' ' || s[*i] == '\t' ||
                      s[*i] == '\n' || s[*i] == '\r')) {
    (*i)++;
  }
}

static int contains_code_token(const char *s, size_t len, const char *code) {
  size_t clen = strlen(code);
  size_t i = 0;
  while (i < len) {
    skip_directive_separators(s, len, &i);
    if (i >= len) {
      break;
    }
    if (s[i] == '*') {
      return 1;
    }
    if (ident_char((unsigned char)s[i])) {
      size_t start = i;
      while (i < len && ident_char((unsigned char)s[i])) {
        i++;
      }
      size_t n = i - start;
      if (n == clen && memcmp(s + start, code, clen) == 0) {
        return 1;
      }
      if (n == 3u && memcmp(s + start, "all", 3u) == 0) {
        return 1;
      }
      continue;
    }
    /* Skip quoted reasons or other unrecognized token text without treating
     * characters such as '*' inside them as wildcard code selectors. */
    if (s[i] == '"') {
      i++;
      while (i < len) {
        if (s[i] == '\\' && i + 1u < len) {
          i += 2u;
          continue;
        }
        if (s[i] == '"') {
          i++;
          break;
        }
        i++;
      }
      continue;
    }
    while (i < len && s[i] != ',' && s[i] != ' ' && s[i] != '\t' &&
           s[i] != '\n' && s[i] != '\r') {
      i++;
    }
  }
  return 0;
}

static int comment_allows_code(const char *text, size_t len,
                               const char *code) {
  size_t clen = strlen(code);
  int has_w0199 = 0;
  int has_code = 0;
  for (size_t i = 0; i + 5u <= len; i++) {
    if (memcmp(text + i, "W0199", 5u) == 0) {
      has_w0199 = 1;
    }
  }
  if (clen > 0) {
    for (size_t i = 0; i + clen <= len; i++) {
      if (memcmp(text + i, code, clen) == 0) {
        has_code = 1;
        break;
      }
    }
  }
  if (has_w0199 && has_code) {
    return 1;
  }
  for (size_t i = 0; i < len; i++) {
    if (text[i] != '@') {
      continue;
    }
    size_t j = i + 1u;
    size_t kw_len = 0;
    if (j + 5u <= len && memcmp(text + j, "allow", 5u) == 0) {
      kw_len = 5u;
    } else if (j + 8u <= len && memcmp(text + j, "suppress", 8u) == 0) {
      kw_len = 8u;
    } else {
      continue;
    }
    j += kw_len;
    while (j < len && (text[j] == ' ' || text[j] == '\t')) {
      j++;
    }
    if (j < len && (text[j] == ':' || text[j] == '=')) {
      j++;
      while (j < len && (text[j] == ' ' || text[j] == '\t')) {
        j++;
      }
    }
    size_t spec_start = j;
    size_t spec_end = len;
    if (j < len && text[j] == '(') {
      spec_start = j + 1u;
      spec_end = spec_start;
      while (spec_end < len && text[spec_end] != ')' &&
             text[spec_end] != '\n' && text[spec_end] != '\r') {
        spec_end++;
      }
    } else {
      while (spec_end > spec_start &&
             (text[spec_end - 1u] == '\n' || text[spec_end - 1u] == '\r')) {
        spec_end--;
      }
    }
    if (contains_code_token(text + spec_start, spec_end - spec_start, code)) {
      return 1;
    }
    i = spec_end;
  }
  return 0;
}

static uint32_t comment_suppression_mask(const char *text, size_t len) {
  uint32_t mask = 0;
  for (int i = 0; i < LINT_CODE_COUNT; i++) {
    if (comment_allows_code(text, len, k_lint_codes[i])) {
      mask |= (uint32_t)1u << (unsigned)i;
    }
  }
  return mask;
}

static void mark_suppression(LintCtx *ctx, uint32_t line, uint32_t mask) {
  if (ctx->suppressed == NULL) {
    return;
  }
  if ((size_t)line < ctx->suppressed_cap) {
    ctx->suppressed[line] |= mask;
  }
  if ((size_t)line + 1u < ctx->suppressed_cap) {
    ctx->suppressed[line + 1u] |= mask;
  }
}

/* Scan a gap between tokens for comments carrying suppression directives. */
static void scan_directive_gap(const char *src, size_t end, size_t *pos_io,
                               uint32_t *line_io, LintCtx *ctx) {
  size_t i = *pos_io;
  uint32_t line = *line_io;
  while (i < end) {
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
      uint32_t mask = comment_suppression_mask(src + start, i - start);
      if (mask != 0) {
        mark_suppression(ctx, sl, mask);
      }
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
      uint32_t mask = comment_suppression_mask(src + start, i - start);
      if (mask != 0) {
        mark_suppression(ctx, sl, mask);
      }
      continue;
    }
    i++;
  }
  *pos_io = i;
  *line_io = line;
}

static int is_suppressed(const LintCtx *ctx, uint32_t line, const char *code) {
  int idx = code_index(code);
  if (idx < 0 || ctx->suppressed == NULL) {
    return 0;
  }
  if ((size_t)line >= ctx->suppressed_cap) {
    return 0;
  }
  return (ctx->suppressed[line] & ((uint32_t)1u << (unsigned)idx)) != 0;
}

/* ---- statement removal range (shared with fixer) ---------------------- */

static int is_space_or_tab(char c) { return c == ' ' || c == '\t'; }

int lang_lint_statement_removal_range(const char *src, size_t len,
                                      size_t offset, size_t length,
                                      size_t *out_start, size_t *out_end) {
  if (src == NULL || offset > len || length > len - offset ||
      out_start == NULL || out_end == NULL) {
    return 0;
  }
  size_t start = offset;
  size_t end = offset + length;
  if (start > len || end > len || start > end) {
    return 0;
  }
  size_t line_start = start;
  while (line_start > 0 && src[line_start - 1u] != '\n' &&
         src[line_start - 1u] != '\r') {
    line_start--;
  }
  size_t line_end = end;
  while (line_end < len && src[line_end] != '\n' && src[line_end] != '\r') {
    line_end++;
  }
  int prefix_ws = 1;
  for (size_t p = line_start; p < start; p++) {
    if (!is_space_or_tab(src[p])) {
      prefix_ws = 0;
      break;
    }
  }
  int suffix_ws = 1;
  for (size_t p = end; p < line_end; p++) {
    if (!is_space_or_tab(src[p])) {
      suffix_ws = 0;
      break;
    }
  }
  if (prefix_ws && suffix_ws) {
    start = line_start;
    end = line_end;
    if (end < len) {
      if (src[end] == '\r') {
        end++;
        if (end < len && src[end] == '\n') {
          end++;
        }
      } else if (src[end] == '\n') {
        end++;
      }
    }
  } else if (start > 0 && end < len && src[start - 1u] == ' ' &&
             src[end] == ' ') {
    end++;
  }
  if (end <= start) {
    return 0;
  }
  *out_start = start;
  *out_end = end;
  return 1;
}

/* ---- findings --------------------------------------------------------- */

static void add_finding_v(LintCtx *ctx, const char *code, LangSpan span,
                          size_t offset, size_t length, int has_fix,
                          size_t fix_start, size_t fix_end,
                          const char *fix_replacement,
                          const char *fix_label,
                          uint32_t extra_suppress_line,
                          const char *fmt, va_list ap) {
  if (is_suppressed(ctx, span.line, code) ||
      (extra_suppress_line != 0 &&
       is_suppressed(ctx, extra_suppress_line, code))) {
    ctx->suppressed_count++;
    return;
  }
  if (ctx->count >= LINT_MAX_FINDINGS) {
    return;
  }
  char msg[LINT_MAX_MESSAGE];
  int n = vsnprintf(msg, sizeof(msg), fmt, ap);
  if (n < 0) {
    msg[0] = '\0';
  } else if ((size_t)n >= sizeof(msg)) {
    msg[sizeof(msg) - 1u] = '\0';
  }
  char *owned_msg = dup_bytes(msg, strlen(msg));
  if (owned_msg == NULL) {
    ctx->oom = 1;
    return;
  }
  char *owned_replacement = NULL;
  size_t replacement_len = 0;
  if (has_fix && fix_replacement != NULL) {
    replacement_len = strlen(fix_replacement);
    owned_replacement = dup_bytes(fix_replacement, replacement_len);
    if (owned_replacement == NULL) {
      free(owned_msg);
      ctx->oom = 1;
      return;
    }
  }
  if (ctx->count == ctx->cap) {
    size_t cap = ctx->cap == 0 ? 16u : ctx->cap * 2u;
    if (cap > LINT_MAX_FINDINGS) {
      cap = LINT_MAX_FINDINGS;
    }
    LangLintFinding *grown =
        (LangLintFinding *)realloc(ctx->list, cap * sizeof(*grown));
    if (grown == NULL) {
      free(owned_msg);
      free(owned_replacement);
      ctx->oom = 1;
      return;
    }
    ctx->list = grown;
    ctx->cap = cap;
  }
  LangLintFinding *f = &ctx->list[ctx->count++];
  memset(f, 0, sizeof(*f));
  f->offset = offset;
  f->length = length;
  f->span = span;
  f->code = code;
  f->message = owned_msg;
  f->has_fix = has_fix;
  f->fix_label = fix_label;
  f->fix_start = fix_start;
  f->fix_end = fix_end;
  f->fix_replacement = owned_replacement;
  f->fix_replacement_len = replacement_len;
}

static void add_finding(LintCtx *ctx, const char *code, LangSpan span,
                        size_t offset, size_t length, int has_fix,
                        size_t fix_start, size_t fix_end,
                        const char *fix_replacement, const char *fix_label,
                        uint32_t extra_suppress_line, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  add_finding_v(ctx, code, span, offset, length, has_fix, fix_start, fix_end,
                fix_replacement, fix_label, extra_suppress_line, fmt, ap);
  va_end(ap);
}

/* ---- deprecation table ------------------------------------------------ */

static const char *item_kind_name(LangItemKind kind) {
  switch (kind) {
    case LANG_ITEM_FN:
    case LANG_ITEM_EXTERN:
      return "function";
    case LANG_ITEM_STRUCT:
      return "struct";
    case LANG_ITEM_ENUM:
      return "enum";
    case LANG_ITEM_TRAIT:
      return "trait";
    case LANG_ITEM_TYPE:
      return "type";
    case LANG_ITEM_CONST:
      return "const";
    case LANG_ITEM_GLOBAL:
      return "global";
    case LANG_ITEM_SERVICE:
      return "service";
    case LANG_ITEM_PROVIDER:
      return "provider";
    case LANG_ITEM_IMPL:
    case LANG_ITEM_DROP:
    case LANG_ITEM_TEST:
      return "item";
  }
  return "item";
}

static void collect_deprecations(LintCtx *ctx, const LangModule *mod) {
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || !it->deprecated || it->name == NULL) {
      continue;
    }
    if (ctx->n_deps == ctx->cap_deps) {
      size_t cap = ctx->cap_deps == 0 ? 8u : ctx->cap_deps * 2u;
      LintDeprecation *grown = (LintDeprecation *)realloc(
          ctx->deps, cap * sizeof(*grown));
      if (grown == NULL) {
        ctx->oom = 1;
        return;
      }
      ctx->deps = grown;
      ctx->cap_deps = cap;
    }
    LintDeprecation *d = &ctx->deps[ctx->n_deps++];
    d->name = it->name;
    d->kind = item_kind_name(it->kind);
    d->replacement = it->deprecated_replacement;
  }
}

static const LintDeprecation *find_deprecation(const LintCtx *ctx,
                                                const char *name) {
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < ctx->n_deps; i++) {
    if (strcmp(ctx->deps[i].name, name) == 0) {
      return &ctx->deps[i];
    }
  }
  return NULL;
}

static int module_declares_name(const LintCtx *ctx, const char *name) {
  if (ctx->mod == NULL || name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < ctx->mod->n_items; i++) {
    const LangItem *it = ctx->mod->items[i];
    if (it != NULL && it->name != NULL && strcmp(it->name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static void check_deprecated_name(LintCtx *ctx, const char *name,
                                  LangSpan span, int can_fix,
                                  const char *fix_label) {
  if (ctx->loaded_analysis) {
    return;
  }
  const LintDeprecation *d = find_deprecation(ctx, name);
  if (d == NULL) {
    return;
  }
  const char *repl =
      can_fix && module_declares_name(ctx, d->replacement) ? d->replacement
                                                           : NULL;
  if (repl != NULL) {
    add_finding(ctx, "W0200", span, (size_t)span.offset,
                (size_t)span.length, 1, (size_t)span.offset,
                (size_t)span.offset + (size_t)span.length, repl, fix_label, 0,
                "use of deprecated %s '%s'; use '%s' instead", d->kind, name,
                repl);
  } else if (d->replacement != NULL) {
    add_finding(ctx, "W0200", span, (size_t)span.offset,
                (size_t)span.length, 0, 0, 0, NULL, NULL, 0,
                "use of deprecated %s '%s'; use '%s' instead", d->kind, name,
                d->replacement);
  } else {
    add_finding(ctx, "W0200", span, (size_t)span.offset,
                (size_t)span.length, 0, 0, 0, NULL, NULL, 0,
                "use of deprecated %s '%s'", d->kind, name);
  }
}

static void check_deprecated_path(LintCtx *ctx, const LangNamePath *path,
                                  int allow_fix) {
  if (ctx->loaded_analysis) {
    return;
  }
  if (path == NULL || path->count == 0 || path->parts == NULL) {
    return;
  }
  const char *name = path->parts[0];
  const LintDeprecation *d = find_deprecation(ctx, name);
  if (d == NULL) {
    return;
  }
  int can_fix = allow_fix && path->count == 1 &&
                d->replacement != NULL &&
                module_declares_name(ctx, d->replacement);
  if (can_fix) {
    add_finding(ctx, "W0200", path->span, (size_t)path->span.offset,
                (size_t)path->span.length, 1, (size_t)path->span.offset,
                (size_t)path->span.offset + (size_t)path->span.length,
                d->replacement, "Apply deprecated replacement", 0,
                "use of deprecated %s '%s'; use '%s' instead", d->kind, name,
                d->replacement);
  } else if (d->replacement != NULL) {
    add_finding(ctx, "W0200", path->span, (size_t)path->span.offset,
                (size_t)path->span.length, 0, 0, 0, NULL, NULL, 0,
                "use of deprecated %s '%s'; use '%s' instead", d->kind, name,
                d->replacement);
  } else {
    add_finding(ctx, "W0200", path->span, (size_t)path->span.offset,
                (size_t)path->span.length, 0, 0, 0, NULL, NULL, 0,
                "use of deprecated %s '%s'", d->kind, name);
  }
}

/* Locate the identifier component a deprecation fix should rewrite inside a
 * reference span. from_end selects from the final component (0) or the enum
 * component preceding a variant path (1). */
static int find_ref_component_range(const char *src, size_t len,
                                    LangSpan span, unsigned from_end,
                                    size_t *out_start, size_t *out_end) {
  size_t off = (size_t)span.offset;
  size_t end = off + (size_t)span.length;
  if (span.length == 0 || off > len || end > len || end < off) {
    return 0;
  }
  for (unsigned k = 0; k <= from_end; k++) {
    while (end > off && !ident_char((unsigned char)src[end - 1u])) {
      end--;
    }
    if (end == off) {
      return 0;
    }
    size_t id_end = end;
    while (end > off && ident_char((unsigned char)src[end - 1u])) {
      end--;
    }
    if (k == from_end) {
      *out_start = end;
      *out_end = id_end;
      return 1;
    }
  }
  return 0;
}

/* Add cross-module deprecation references and unused-import findings from the
 * linked program's root analysis. */
static void apply_program_analysis(LintCtx *ctx, const LangProgram *prog) {
  size_t nd = lang_program_deprecation_ref_count(prog);
  for (size_t i = 0; i < nd; i++) {
    const LangDeprecationRef *d = lang_program_deprecation_ref(prog, i);
    if (d == NULL || d->name == NULL) {
      continue;
    }
    const char *kind = d->kind != NULL ? d->kind : "declaration";
    const char *name = d->name;
    const char *repl = d->replacement;
    size_t fs = 0;
    size_t fe = 0;
    int has_fix = 0;
    if (d->has_fix && repl != NULL &&
        find_ref_component_range(ctx->src, ctx->len, d->span,
                                 d->fix_part_from_end, &fs, &fe)) {
      has_fix = 1;
    }
    if (repl != NULL) {
      add_finding(ctx, "W0200", d->span, (size_t)d->span.offset,
                  (size_t)d->span.length, has_fix, fs, fe,
                  has_fix ? repl : NULL, "Apply deprecated replacement", 0,
                  "use of deprecated %s '%s'; use '%s' instead", kind, name,
                  repl);
    } else {
      add_finding(ctx, "W0200", d->span, (size_t)d->span.offset,
                  (size_t)d->span.length, 0, 0, 0, NULL, NULL, 0,
                  "use of deprecated %s '%s'", kind, name);
    }
  }
  size_t ni = lang_program_import_ref_count(prog);
  for (size_t i = 0; i < ni; i++) {
    const LangImportRef *imp = lang_program_import_ref(prog, i);
    if (imp == NULL || imp->is_pub || imp->is_used ||
        (!imp->is_wildcard && !imp->has_explicit_alias)) {
      continue;
    }
    size_t fs = 0;
    size_t fe = 0;
    int has_fix = lang_lint_statement_removal_range(
        ctx->src, ctx->len, (size_t)imp->span.offset,
        (size_t)imp->span.length, &fs, &fe);
    const char *display = imp->display != NULL ? imp->display : "";
    if (imp->is_wildcard) {
      add_finding(ctx, "W0105", imp->span, (size_t)imp->span.offset,
                  (size_t)imp->span.length, has_fix, fs, fe, NULL,
                  "Remove unused import", 0, "unused wildcard import '%s'",
                  display);
    } else if (imp->alias != NULL) {
      add_finding(ctx, "W0105", imp->span, (size_t)imp->span.offset,
                  (size_t)imp->span.length, has_fix, fs, fe, NULL,
                  "Remove unused import", 0, "unused import alias '%s'",
                  imp->alias);
    }
  }
}

/* ---- binding scopes --------------------------------------------------- */

static void push_binding(LintCtx *ctx, const char *name, LangSpan span,
                         int report_code, int has_fix, size_t fix_start,
                         size_t fix_end) {
  if (name == NULL) {
    return;
  }
  if (ctx->n_bindings == ctx->cap_bindings) {
    size_t cap = ctx->cap_bindings == 0 ? 16u : ctx->cap_bindings * 2u;
    LintBinding *grown =
        (LintBinding *)realloc(ctx->bindings, cap * sizeof(*grown));
    if (grown == NULL) {
      ctx->oom = 1;
      return;
    }
    ctx->bindings = grown;
    ctx->cap_bindings = cap;
  }
  LintBinding *b = &ctx->bindings[ctx->n_bindings++];
  memset(b, 0, sizeof(*b));
  b->name = name;
  b->span = span;
  b->report_code = name[0] == '_' ? 0 : report_code;
  b->has_fix = has_fix;
  b->fix_start = fix_start;
  b->fix_end = fix_end;
}

static void mark_binding_used(LintCtx *ctx, const char *name) {
  if (name == NULL || ctx->n_bindings == 0) {
    return;
  }
  for (size_t i = ctx->n_bindings; i > 0; i--) {
    LintBinding *b = &ctx->bindings[i - 1u];
    if (strcmp(b->name, name) == 0) {
      b->used = 1;
      return;
    }
  }
}

static void report_bindings_from(LintCtx *ctx, size_t mark) {
  for (size_t i = mark; i < ctx->n_bindings; i++) {
    LintBinding *b = &ctx->bindings[i];
    if (b->used || b->report_code == 0) {
      continue;
    }
    if (b->report_code == LINT_CODE_W0102) {
      add_finding(ctx, "W0102", b->span, (size_t)b->span.offset,
                  (size_t)b->span.length, b->has_fix, b->fix_start, b->fix_end,
                  NULL, "Remove unused local", 0,
                  "unused local variable '%s'", b->name);
    } else if (b->report_code == LINT_CODE_W0103) {
      add_finding(ctx, "W0103", b->span, (size_t)b->span.offset,
                  (size_t)b->span.length, 0, 0, 0, NULL, NULL, 0,
                  "unused parameter '%s'", b->name);
    }
  }
  ctx->n_bindings = mark;
}

/* ---- semantic cast table (W0106) ------------------------------------- */

static int lint_type_equal(const LangType *a, const LangType *b) {
  if (a == b) {
    return 1;
  }
  if (a == NULL || b == NULL) {
    return 0;
  }
  if (a->kind != b->kind || a->is_view != b->is_view ||
      a->view_mut != b->view_mut || a->is_dyn != b->is_dyn ||
      a->is_box != b->is_box || a->is_ptr != b->is_ptr) {
    return 0;
  }
  if (a->kind == LANG_TYPE_NAMED) {
    if (a->path.count != b->path.count) {
      return 0;
    }
    for (size_t i = 0; i < a->path.count; i++) {
      const char *ap = a->path.parts[i];
      const char *bp = b->path.parts[i];
      if (ap == NULL || bp == NULL || strcmp(ap, bp) != 0) {
        return 0;
      }
    }
  }
  if (a->array_len != b->array_len) {
    return 0;
  }
  if (!lint_type_equal(a->elem, b->elem)) {
    return 0;
  }
  if (a->n_generic_args != b->n_generic_args) {
    return 0;
  }
  for (size_t i = 0; i < a->n_generic_args; i++) {
    if (!lint_type_equal(a->generic_args[i], b->generic_args[i])) {
      return 0;
    }
  }
  return 1;
}

static void add_cast_info(LintCtx *ctx, const LangExpr *e) {
  if (ctx == NULL || e == NULL || e->kind != LANG_EXPR_CAST ||
      e->as.cast.operand == NULL || e->as.cast.operand->type == NULL ||
      e->as.cast.type == NULL) {
    return;
  }
  if (ctx->n_casts == ctx->cap_casts) {
    size_t cap = ctx->cap_casts == 0 ? 16u : ctx->cap_casts * 2u;
    LintCastInfo *grown =
        (LintCastInfo *)realloc(ctx->casts, cap * sizeof(*grown));
    if (grown == NULL) {
      ctx->oom = 1;
      return;
    }
    ctx->casts = grown;
    ctx->cap_casts = cap;
  }
  LintCastInfo *info = &ctx->casts[ctx->n_casts++];
  info->offset = (size_t)e->span.offset;
  info->length = (size_t)e->span.length;
  info->operand_type = e->as.cast.operand->type;
  info->cast_type = e->as.cast.type;
}

static void collect_casts_expr(LintCtx *ctx, const LangExpr *e);
static void collect_casts_block(LintCtx *ctx, const LangBlock *blk);

static void collect_casts_pattern(LintCtx *ctx, const LangPattern *p) {
  if (p == NULL) {
    return;
  }
  for (size_t i = 0; i < p->n_subpatterns; i++) {
    collect_casts_pattern(ctx, &p->subpatterns[i]);
  }
}

static void collect_casts_stmt(LintCtx *ctx, const LangStmt *st) {
  if (st == NULL) {
    return;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      collect_casts_expr(ctx, st->as.local.init);
      break;
    case LANG_STMT_EXPR:
      collect_casts_expr(ctx, st->as.expr_stmt.expr);
      break;
    case LANG_STMT_IF:
      collect_casts_expr(ctx, st->as.if_stmt.cond);
      collect_casts_block(ctx, st->as.if_stmt.then_block);
      collect_casts_stmt(ctx, st->as.if_stmt.else_if);
      collect_casts_block(ctx, st->as.if_stmt.else_block);
      break;
    case LANG_STMT_WHILE:
      collect_casts_expr(ctx, st->as.while_stmt.cond);
      collect_casts_block(ctx, st->as.while_stmt.body);
      break;
    case LANG_STMT_FOR:
      collect_casts_expr(ctx, st->as.for_stmt.iter);
      collect_casts_block(ctx, st->as.for_stmt.body);
      break;
    case LANG_STMT_LOOP:
      collect_casts_block(ctx, st->as.loop_stmt.body);
      break;
    case LANG_STMT_RETURN:
      collect_casts_expr(ctx, st->as.return_stmt.value);
      break;
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      break;
    case LANG_STMT_DEFER:
      collect_casts_block(ctx, st->as.defer_stmt.body);
      break;
    case LANG_STMT_UNCHECKED:
      collect_casts_expr(ctx, st->as.unchecked_stmt.requires);
      collect_casts_block(ctx, st->as.unchecked_stmt.body);
      break;
    case LANG_STMT_SCOPE:
      collect_casts_block(ctx, st->as.scope_stmt.body);
      break;
    case LANG_STMT_MATCH:
      collect_casts_expr(ctx, st->as.match_stmt.scrutinee);
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        collect_casts_pattern(ctx, &arm->pattern);
        collect_casts_expr(ctx, arm->guard);
        collect_casts_block(ctx, arm->block);
        collect_casts_expr(ctx, arm->expr);
      }
      break;
  }
}

static void collect_casts_block(LintCtx *ctx, const LangBlock *blk) {
  if (blk == NULL) {
    return;
  }
  for (size_t i = 0; i < blk->count; i++) {
    collect_casts_stmt(ctx, blk->stmts[i]);
  }
}

static void collect_casts_callable(LintCtx *ctx, const LangParam *params,
                                   size_t n_params, const LangType *ret,
                                   const LangContractClause *contracts,
                                   size_t n_contracts,
                                   const LangBlock *body) {
  (void)params;
  (void)n_params;
  (void)ret;
  for (size_t i = 0; i < n_contracts; i++) {
    collect_casts_expr(ctx, contracts[i].expr);
  }
  collect_casts_block(ctx, body);
}

static void collect_casts_item(LintCtx *ctx, const LangItem *item) {
  if (item == NULL) {
    return;
  }
  switch (item->kind) {
    case LANG_ITEM_FN:
      collect_casts_callable(ctx, item->as.fn.params, item->as.fn.n_params,
                             item->as.fn.return_type, item->as.fn.contracts,
                             item->as.fn.n_contracts, item->as.fn.body);
      break;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      collect_casts_expr(ctx, item->as.const_decl.init);
      break;
    case LANG_ITEM_DROP:
      collect_casts_block(ctx, item->as.drop_decl.body);
      break;
    case LANG_ITEM_TEST:
      collect_casts_callable(ctx, item->as.test_decl.params,
                             item->as.test_decl.n_params,
                             item->as.test_decl.return_type, NULL, 0,
                             item->as.test_decl.body);
      break;
    case LANG_ITEM_IMPL:
      for (size_t i = 0; i < item->as.methods.n_methods; i++) {
        collect_casts_item(ctx, item->as.methods.methods[i]);
      }
      break;
    case LANG_ITEM_TRAIT:
      for (size_t i = 0; i < item->as.methods.n_methods; i++) {
        collect_casts_item(ctx, item->as.methods.methods[i]);
      }
      break;
    default:
      break;
  }
}

static void collect_casts_expr(LintCtx *ctx, const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  if (e->kind == LANG_EXPR_CAST) {
    add_cast_info(ctx, e);
  }
  switch (e->kind) {
    case LANG_EXPR_UNARY:
      collect_casts_expr(ctx, e->as.unary.operand);
      break;
    case LANG_EXPR_BINARY:
      collect_casts_expr(ctx, e->as.binary.lhs);
      collect_casts_expr(ctx, e->as.binary.rhs);
      break;
    case LANG_EXPR_ASSIGN:
      collect_casts_expr(ctx, e->as.assign.target);
      collect_casts_expr(ctx, e->as.assign.value);
      break;
    case LANG_EXPR_CALL:
      collect_casts_expr(ctx, e->as.call.callee);
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        collect_casts_expr(ctx, e->as.call.args[i]);
      }
      break;
    case LANG_EXPR_INDEX:
      collect_casts_expr(ctx, e->as.index.base);
      collect_casts_expr(ctx, e->as.index.index);
      break;
    case LANG_EXPR_FIELD:
      collect_casts_expr(ctx, e->as.field.base);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        collect_casts_expr(ctx, e->as.array.elems[i]);
      }
      break;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        collect_casts_expr(ctx, e->as.tuple.elems[i]);
      }
      break;
    case LANG_EXPR_BLOCK:
      collect_casts_block(ctx, e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      collect_casts_expr(ctx, e->as.cast.operand);
      break;
    case LANG_EXPR_TRY:
      collect_casts_expr(ctx, e->as.try_expr.operand);
      break;
    case LANG_EXPR_COALESCE:
      collect_casts_expr(ctx, e->as.coalesce.lhs);
      collect_casts_expr(ctx, e->as.coalesce.rhs);
      break;
    case LANG_EXPR_SPAWN:
      collect_casts_expr(ctx, e->as.spawn.delay);
      collect_casts_expr(ctx, e->as.spawn.call);
      break;
    case LANG_EXPR_TIMER:
      collect_casts_expr(ctx, e->as.timer.call);
      break;
    default:
      break;
  }
}

static void collect_program_casts(LintCtx *ctx, const LangProgram *prog) {
  const LangModule *merged = lang_program_module(prog);
  const char *root = lang_program_path(prog);
  if (merged == NULL || root == NULL) {
    return;
  }
  for (size_t i = 0; i < merged->n_items; i++) {
    const LangItem *it = merged->items[i];
    if (it == NULL || it->src_path == NULL ||
        strcmp(it->src_path, root) != 0) {
      continue;
    }
    collect_casts_item(ctx, it);
  }
}

static void check_redundant_cast(LintCtx *ctx, const LangExpr *e) {
  if (ctx == NULL || e == NULL || e->kind != LANG_EXPR_CAST) {
    return;
  }
  const LintCastInfo *info = NULL;
  for (size_t i = 0; i < ctx->n_casts; i++) {
    if (ctx->casts[i].offset == (size_t)e->span.offset &&
        ctx->casts[i].length == (size_t)e->span.length) {
      info = &ctx->casts[i];
      break;
    }
  }
  if (info == NULL || info->operand_type == NULL || info->cast_type == NULL ||
      !lint_type_equal(info->operand_type, info->cast_type)) {
    return;
  }
  const LangExpr *operand = e->as.cast.operand;
  if (operand == NULL) {
    return;
  }
  size_t cast_start = (size_t)e->span.offset;
  size_t cast_end = cast_start + (size_t)e->span.length;
  size_t op_end = (size_t)operand->span.offset + (size_t)operand->span.length;
  if (cast_end > ctx->len || op_end < cast_start || op_end > cast_end ||
      cast_end <= op_end) {
    return;
  }
  /* Locate the `as` keyword between the operand and the end of the cast so
   * only the cast suffix is deleted; any source parentheses around the
   * operand/cast stay balanced and the expression is evaluated unchanged. */
  size_t as_pos = SIZE_MAX;
  for (size_t i = op_end; i + 2u <= cast_end; i++) {
    if (ctx->src[i] == 'a' && ctx->src[i + 1u] == 's' &&
        (i == 0 || !ident_char((unsigned char)ctx->src[i - 1u])) &&
        (i + 2u >= ctx->len ||
         !ident_char((unsigned char)ctx->src[i + 2u]))) {
      as_pos = i;
      break;
    }
  }
  if (as_pos == SIZE_MAX) {
    return;
  }
  size_t start = as_pos;
  while (start > op_end &&
         is_space_or_tab(ctx->src[start - 1u])) {
    start--;
  }
  char from[128];
  char to[128];
  lang_type_format(info->operand_type, from, sizeof(from));
  lang_type_format(info->cast_type, to, sizeof(to));
  add_finding(ctx, "W0106", e->span, cast_start, (size_t)e->span.length, 1,
              start, cast_end, "", "Remove redundant cast", 0,
              "redundant cast from '%s' to '%s'", from, to);
}

/* ---- expression/type walking ----------------------------------------- */

static int is_pure_expr(const LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
    case LANG_EXPR_PATH:
      return 1;
    case LANG_EXPR_UNARY:
      return is_pure_expr(e->as.unary.operand);
    case LANG_EXPR_BINARY:
      return is_pure_expr(e->as.binary.lhs) &&
             is_pure_expr(e->as.binary.rhs);
    case LANG_EXPR_FIELD:
      return is_pure_expr(e->as.field.base);
    case LANG_EXPR_CAST:
      return is_pure_expr(e->as.cast.operand);
    case LANG_EXPR_ARRAY: {
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (!is_pure_expr(e->as.array.elems[i])) {
          return 0;
        }
      }
      return 1;
    }
    case LANG_EXPR_TUPLE: {
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        if (!is_pure_expr(e->as.tuple.elems[i])) {
          return 0;
        }
      }
      return 1;
    }
    case LANG_EXPR_COALESCE:
      return is_pure_expr(e->as.coalesce.lhs) &&
             is_pure_expr(e->as.coalesce.rhs);
    case LANG_EXPR_TRY:
    case LANG_EXPR_ASSIGN:
    case LANG_EXPR_CALL:
    case LANG_EXPR_INDEX:
    case LANG_EXPR_BLOCK:
    case LANG_EXPR_SPAWN:
    case LANG_EXPR_TIMER:
      return 0;
  }
  return 0;
}

static void walk_bound(LintCtx *ctx, const LangBound *b) {
  check_deprecated_path(ctx, &b->path, 1);
  for (size_t i = 0; i < b->n_type_args; i++) {
    walk_type(ctx, b->type_args[i]);
  }
}

static void walk_generics(LintCtx *ctx, const LangGenericParam *generics,
                          size_t n_generics) {
  for (size_t i = 0; i < n_generics; i++) {
    for (size_t j = 0; j < generics[i].n_bounds; j++) {
      walk_bound(ctx, &generics[i].bounds[j]);
    }
  }
}

static void walk_type(LintCtx *ctx, const LangType *t) {
  if (t == NULL) {
    return;
  }
  switch (t->kind) {
    case LANG_TYPE_NAMED:
      check_deprecated_path(ctx, &t->path, 1);
      for (size_t i = 0; i < t->n_generic_args; i++) {
        walk_type(ctx, t->generic_args[i]);
      }
      for (size_t i = 0; i < t->n_assoc_bindings; i++) {
        walk_type(ctx, t->assoc_bindings[i].type);
      }
      break;
    case LANG_TYPE_ARRAY:
      walk_type(ctx, t->elem);
      break;
    case LANG_TYPE_FN:
      for (size_t i = 0; i < t->n_param_types; i++) {
        walk_type(ctx, t->param_types[i]);
      }
      walk_type(ctx, t->return_type);
      break;
    default:
      break;
  }
}

static void walk_match_arm(LintCtx *ctx, const LangMatchArm *arm) {
  size_t mark = ctx->n_bindings;
  bind_pattern(ctx, &arm->pattern);
  if (arm->guard != NULL) {
    walk_expr(ctx, arm->guard);
  }
  if (arm->block != NULL) {
    walk_block(ctx, arm->block);
  }
  if (arm->expr != NULL) {
    walk_expr(ctx, arm->expr);
  }
  report_bindings_from(ctx, mark);
}

static void bind_pattern(LintCtx *ctx, const LangPattern *p) {
  if (p == NULL) {
    return;
  }
  switch (p->kind) {
    case LANG_PAT_IDENT:
      if (p->name != NULL && strcmp(p->name, "_") != 0) {
        push_binding(ctx, p->name, p->span, LINT_CODE_W0102, 0, 0, 0);
      }
      break;
    case LANG_PAT_PATH:
      check_deprecated_path(ctx, &p->path, 0);
      break;
    case LANG_PAT_STRUCT:
      check_deprecated_name(ctx, p->name, p->span, 0, NULL);
      break;
    case LANG_PAT_WILD:
    case LANG_PAT_INT:
    case LANG_PAT_FLOAT:
    case LANG_PAT_BOOL:
    case LANG_PAT_STRING:
    case LANG_PAT_TUPLE:
      break;
  }
  for (size_t i = 0; i < p->n_subpatterns; i++) {
    bind_pattern(ctx, &p->subpatterns[i]);
  }
}

static int stmt_terminates(const LangStmt *st);
static int block_terminates(const LangBlock *blk);

static int expr_block_terminates(const LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  if (e->kind == LANG_EXPR_BLOCK) {
    return block_terminates(e->as.block.block);
  }
  return 0;
}

static int stmt_terminates(const LangStmt *st) {
  if (st == NULL) {
    return 0;
  }
  switch (st->kind) {
    case LANG_STMT_RETURN:
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      return 1;
    case LANG_STMT_IF: {
      if (!block_terminates(st->as.if_stmt.then_block)) {
        return 0;
      }
      if (st->as.if_stmt.else_if != NULL) {
        return stmt_terminates(st->as.if_stmt.else_if);
      }
      return st->as.if_stmt.else_block != NULL &&
             block_terminates(st->as.if_stmt.else_block);
    }
    case LANG_STMT_UNCHECKED:
      return block_terminates(st->as.unchecked_stmt.body);
    case LANG_STMT_SCOPE:
      return block_terminates(st->as.scope_stmt.body);
    case LANG_STMT_MATCH: {
      if (st->as.match_stmt.n_arms == 0) {
        return 0;
      }
      for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[a];
        if (arm->guard != NULL) {
          return 0;
        }
        if (arm->block != NULL) {
          if (!block_terminates(arm->block)) {
            return 0;
          }
        } else if (arm->expr != NULL) {
          if (!expr_block_terminates(arm->expr)) {
            return 0;
          }
        } else {
          return 0;
        }
      }
      return 1;
    }
    default:
      return 0;
  }
}

static int block_terminates(const LangBlock *blk) {
  if (blk == NULL) {
    return 0;
  }
  for (size_t i = 0; i < blk->count; i++) {
    if (stmt_terminates(blk->stmts[i])) {
      return 1;
    }
  }
  return 0;
}

/* ---- statement/expression traversal ---------------------------------- */

static void walk_block(LintCtx *ctx, const LangBlock *blk) {
  if (blk == NULL) {
    return;
  }
  size_t mark = ctx->n_bindings;
  int unreachable = 0;
  for (size_t i = 0; i < blk->count; i++) {
    if (lint_cancel_poll(ctx)) {
      break;
    }
    const LangStmt *st = blk->stmts[i];
    if (st == NULL) {
      continue;
    }
    if (unreachable) {
      size_t rs = 0;
      size_t re = 0;
      int has_fix = lang_lint_statement_removal_range(
          ctx->src, ctx->len, (size_t)st->span.offset,
          (size_t)st->span.length, &rs, &re);
      add_finding(ctx, "W0104", st->span, (size_t)st->span.offset,
                  (size_t)st->span.length, has_fix, rs, re, NULL,
                  "Remove unreachable statement", 0, "unreachable statement");
      continue;
    }
    walk_stmt(ctx, st);
    if (stmt_terminates(st)) {
      unreachable = 1;
    }
  }
  report_bindings_from(ctx, mark);
}

static void walk_stmt(LintCtx *ctx, const LangStmt *st) {
  if (st == NULL) {
    return;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL: {
      walk_type(ctx, st->as.local.type);
      if (st->as.local.init != NULL) {
        walk_expr(ctx, st->as.local.init);
      }
      size_t fs = 0;
      size_t fe = 0;
      int has_fix = 0;
      if (st->as.local.init == NULL || is_pure_expr(st->as.local.init)) {
        has_fix = lang_lint_statement_removal_range(
            ctx->src, ctx->len, (size_t)st->span.offset,
            (size_t)st->span.length, &fs, &fe);
      }
      push_binding(ctx, st->as.local.name, st->as.local.name_span,
                   LINT_CODE_W0102, has_fix, fs, fe);
      break;
    }
    case LANG_STMT_EXPR: {
      const LangExpr *e = st->as.expr_stmt.expr;
      if (e != NULL && e->kind == LANG_EXPR_ASSIGN &&
          e->as.assign.target != NULL && e->as.assign.value != NULL &&
          e->as.assign.target->kind == LANG_EXPR_IDENT &&
          e->as.assign.value->kind == LANG_EXPR_IDENT &&
          e->as.assign.target->as.ident.name != NULL &&
          e->as.assign.value->as.ident.name != NULL &&
          strcmp(e->as.assign.target->as.ident.name,
                 e->as.assign.value->as.ident.name) == 0) {
        size_t fs = 0;
        size_t fe = 0;
        int has_fix = lang_lint_statement_removal_range(
            ctx->src, ctx->len, (size_t)st->span.offset,
            (size_t)st->span.length, &fs, &fe);
        add_finding(ctx, "W0107", e->span, (size_t)st->span.offset,
                    (size_t)st->span.length, has_fix, fs, fe, NULL,
                    "Remove self-assignment", 0,
                    "self-assignment of '%s' has no effect",
                    e->as.assign.target->as.ident.name);
      } else if (is_pure_expr(e)) {
        size_t fs = 0;
        size_t fe = 0;
        int has_fix = lang_lint_statement_removal_range(
            ctx->src, ctx->len, (size_t)st->span.offset,
            (size_t)st->span.length, &fs, &fe);
        add_finding(ctx, "W0101", e->span, (size_t)st->span.offset,
                    (size_t)st->span.length, has_fix, fs, fe, NULL,
                    "Remove unused value", st->span.line,
                    "unused value: expression result is ignored");
      }
      walk_expr(ctx, st->as.expr_stmt.expr);
      break;
    }
    case LANG_STMT_IF:
      walk_expr(ctx, st->as.if_stmt.cond);
      walk_block(ctx, st->as.if_stmt.then_block);
      if (st->as.if_stmt.else_if != NULL) {
        walk_stmt(ctx, st->as.if_stmt.else_if);
      }
      walk_block(ctx, st->as.if_stmt.else_block);
      break;
    case LANG_STMT_WHILE:
      walk_expr(ctx, st->as.while_stmt.cond);
      walk_block(ctx, st->as.while_stmt.body);
      break;
    case LANG_STMT_FOR: {
      walk_expr(ctx, st->as.for_stmt.iter);
      size_t mark = ctx->n_bindings;
      push_binding(ctx, st->as.for_stmt.var, st->as.for_stmt.var_span,
                   LINT_CODE_W0102, 0, 0, 0);
      walk_block(ctx, st->as.for_stmt.body);
      report_bindings_from(ctx, mark);
      break;
    }
    case LANG_STMT_LOOP:
      walk_block(ctx, st->as.loop_stmt.body);
      break;
    case LANG_STMT_RETURN:
      if (st->as.return_stmt.value != NULL) {
        walk_expr(ctx, st->as.return_stmt.value);
      }
      break;
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      break;
    case LANG_STMT_DEFER:
      walk_block(ctx, st->as.defer_stmt.body);
      break;
    case LANG_STMT_UNCHECKED:
      walk_expr(ctx, st->as.unchecked_stmt.requires);
      walk_block(ctx, st->as.unchecked_stmt.body);
      break;
    case LANG_STMT_SCOPE:
      walk_block(ctx, st->as.scope_stmt.body);
      break;
    case LANG_STMT_MATCH:
      walk_expr(ctx, st->as.match_stmt.scrutinee);
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        walk_match_arm(ctx, &st->as.match_stmt.arms[i]);
      }
      break;
  }
}

static void walk_expr(LintCtx *ctx, const LangExpr *e) {
  if (e == NULL || lint_cancel_poll(ctx)) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_IDENT:
      mark_binding_used(ctx, e->as.ident.name);
      check_deprecated_name(ctx, e->as.ident.name, e->span, 1,
                            "Apply deprecated replacement");
      break;
    case LANG_EXPR_PATH:
      if (e->as.path.path.count == 1 && e->as.path.path.parts != NULL) {
        mark_binding_used(ctx, e->as.path.path.parts[0]);
      }
      check_deprecated_path(ctx, &e->as.path.path, 1);
      break;
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
      break;
    case LANG_EXPR_UNARY:
      walk_expr(ctx, e->as.unary.operand);
      break;
    case LANG_EXPR_BINARY:
      walk_expr(ctx, e->as.binary.lhs);
      walk_expr(ctx, e->as.binary.rhs);
      break;
    case LANG_EXPR_ASSIGN:
      walk_expr(ctx, e->as.assign.target);
      walk_expr(ctx, e->as.assign.value);
      break;
    case LANG_EXPR_CALL:
      walk_expr(ctx, e->as.call.callee);
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        walk_expr(ctx, e->as.call.args[i]);
      }
      break;
    case LANG_EXPR_INDEX:
      walk_expr(ctx, e->as.index.base);
      walk_expr(ctx, e->as.index.index);
      break;
    case LANG_EXPR_FIELD:
      walk_expr(ctx, e->as.field.base);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        walk_expr(ctx, e->as.array.elems[i]);
      }
      break;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        walk_expr(ctx, e->as.tuple.elems[i]);
      }
      break;
    case LANG_EXPR_BLOCK:
      walk_block(ctx, e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      check_redundant_cast(ctx, e);
      walk_expr(ctx, e->as.cast.operand);
      break;
    case LANG_EXPR_TRY:
      walk_expr(ctx, e->as.try_expr.operand);
      break;
    case LANG_EXPR_COALESCE:
      walk_expr(ctx, e->as.coalesce.lhs);
      walk_expr(ctx, e->as.coalesce.rhs);
      break;
    case LANG_EXPR_SPAWN:
      walk_expr(ctx, e->as.spawn.delay);
      walk_expr(ctx, e->as.spawn.call);
      break;
    case LANG_EXPR_TIMER:
      walk_expr(ctx, e->as.timer.call);
      break;
  }
}

static void walk_callable(LintCtx *ctx, const LangParam *params,
                          size_t n_params, const LangType *ret,
                          const LangContractClause *contracts,
                          size_t n_contracts, const LangBlock *body) {
  for (size_t i = 0; i < n_params; i++) {
    walk_type(ctx, params[i].type);
  }
  walk_type(ctx, ret);
  if (body == NULL) {
    for (size_t i = 0; i < n_contracts; i++) {
      walk_expr(ctx, contracts[i].expr);
    }
    return;
  }
  size_t mark = ctx->n_bindings;
  for (size_t i = 0; i < n_params; i++) {
    push_binding(ctx, params[i].name, params[i].span,
                 LINT_CODE_W0103, 0, 0, 0);
  }
  for (size_t i = 0; i < n_contracts; i++) {
    walk_expr(ctx, contracts[i].expr);
  }
  walk_block(ctx, body);
  report_bindings_from(ctx, mark);
}

static void walk_item(LintCtx *ctx, const LangItem *item) {
  if (item == NULL || lint_cancel_poll(ctx)) {
    return;
  }
  switch (item->kind) {
    case LANG_ITEM_FN:
      walk_generics(ctx, item->generics, item->n_generics);
      walk_callable(ctx, item->as.fn.params, item->as.fn.n_params,
                    item->as.fn.return_type, item->as.fn.contracts,
                    item->as.fn.n_contracts, item->as.fn.body);
      break;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      walk_type(ctx, item->as.const_decl.type);
      walk_expr(ctx, item->as.const_decl.init);
      break;
    case LANG_ITEM_DROP:
      walk_type(ctx, item->as.drop_decl.type);
      walk_block(ctx, item->as.drop_decl.body);
      break;
    case LANG_ITEM_TEST:
      walk_generics(ctx, item->generics, item->n_generics);
      walk_callable(ctx, item->as.test_decl.params,
                    item->as.test_decl.n_params,
                    item->as.test_decl.return_type, NULL, 0,
                    item->as.test_decl.body);
      break;
    case LANG_ITEM_IMPL:
      walk_generics(ctx, item->generics, item->n_generics);
      walk_type(ctx, item->as.methods.for_type);
      for (size_t i = 0; i < item->as.methods.n_trait_args; i++) {
        walk_type(ctx, item->as.methods.trait_args[i]);
      }
      for (size_t i = 0; i < item->as.methods.n_assoc; i++) {
        walk_type(ctx, item->as.methods.assoc[i].type);
      }
      for (size_t i = 0; i < item->as.methods.n_methods; i++) {
        walk_item(ctx, item->as.methods.methods[i]);
      }
      break;
    case LANG_ITEM_STRUCT:
      walk_generics(ctx, item->generics, item->n_generics);
      for (size_t i = 0; i < item->as.struct_decl.n_fields; i++) {
        walk_type(ctx, item->as.struct_decl.fields[i].type);
      }
      break;
    case LANG_ITEM_ENUM:
      walk_generics(ctx, item->generics, item->n_generics);
      for (size_t i = 0; i < item->as.enum_decl.n_variants; i++) {
        for (size_t j = 0; j < item->as.enum_decl.variants[i].n_payload;
             j++) {
          walk_type(ctx, item->as.enum_decl.variants[i].payload[j]);
        }
      }
      break;
    case LANG_ITEM_TRAIT:
      walk_generics(ctx, item->generics, item->n_generics);
      for (size_t i = 0; i < item->n_supertraits; i++) {
        walk_bound(ctx, &item->supertraits[i]);
      }
      for (size_t i = 0; i < item->as.methods.n_assoc; i++) {
        walk_type(ctx, item->as.methods.assoc[i].type);
      }
      for (size_t i = 0; i < item->as.methods.n_methods; i++) {
        walk_item(ctx, item->as.methods.methods[i]);
      }
      break;
    case LANG_ITEM_TYPE:
      walk_generics(ctx, item->generics, item->n_generics);
      walk_type(ctx, item->as.type_decl.type);
      break;
    case LANG_ITEM_EXTERN:
      for (size_t i = 0; i < item->as.extern_decl.n_params; i++) {
        walk_type(ctx, item->as.extern_decl.params[i].type);
      }
      walk_type(ctx, item->as.extern_decl.return_type);
      break;
    case LANG_ITEM_SERVICE:
      for (size_t i = 0; i < item->as.service_decl.n_methods; i++) {
        walk_item(ctx, item->as.service_decl.methods[i]);
      }
      break;
    case LANG_ITEM_PROVIDER:
      for (size_t i = 0; i < item->as.provider_decl.n_methods; i++) {
        walk_item(ctx, item->as.provider_decl.methods[i]);
      }
      break;
  }
}

static int cmp_findings(const void *a, const void *b) {
  const LangLintFinding *fa = (const LangLintFinding *)a;
  const LangLintFinding *fb = (const LangLintFinding *)b;
  if (fa->span.line != fb->span.line) {
    return fa->span.line < fb->span.line ? -1 : 1;
  }
  if (fa->span.column != fb->span.column) {
    return fa->span.column < fb->span.column ? -1 : 1;
  }
  if (fa->offset != fb->offset) {
    return fa->offset < fb->offset ? -1 : 1;
  }
  int c = strcmp(fa->code, fb->code);
  if (c != 0) {
    return c < 0 ? -1 : 1;
  }
  if (fa->message != NULL && fb->message != NULL) {
    c = strcmp(fa->message, fb->message);
    if (c != 0) {
      return c < 0 ? -1 : 1;
    }
  }
  return 0;
}

static size_t count_lines(const char *src, size_t len) {
  size_t lines = 1;
  size_t i = 0;
  while (i < len) {
    if (src[i] == '\r') {
      i++;
      if (i < len && src[i] == '\n') {
        i++;
      }
      lines++;
    } else if (src[i] == '\n') {
      i++;
      lines++;
    } else {
      i++;
    }
  }
  return lines;
}

static int lint_findings_impl(const char *src, size_t len, const char *path,
                              const LangOverlay *overlays,
                              size_t n_overlays, LangLintFinding **out,
                              size_t *out_count, size_t *out_suppressed,
                              LangDiag *out_diag, LangCancelFn cancel,
                              void *cancel_ud) {
  LangDiag local_diag;
  LangDiag *diag = out_diag != NULL ? out_diag : &local_diag;
  lang_diag_init(diag);
  if (out != NULL) {
    *out = NULL;
  }
  if (out_count != NULL) {
    *out_count = 0;
  }
  if (out_suppressed != NULL) {
    *out_suppressed = 0;
  }
  if (src == NULL && len != 0) {
    return 1;
  }
  if (src == NULL) {
    src = "";
  }
  const char *p = path != NULL ? path : "<input>";

  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_buffer(src, len, p, &tokens, &n_tokens, diag) != 0) {
    lang_tokens_free(tokens);
    return 1;
  }
  LangModule *mod = NULL;
  if (lang_parse_tokens(p, src, tokens, n_tokens, &mod, diag) != 0) {
    lang_tokens_free(tokens);
    return 1;
  }

  size_t total_lines = count_lines(src, len);
  LintCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.cancel = cancel;
  ctx.cancel_ud = cancel_ud;
  ctx.src = src;
  ctx.len = len;
  ctx.mod = mod;
  ctx.suppressed_cap = total_lines + 4u;
  ctx.suppressed = (uint32_t *)calloc(ctx.suppressed_cap, sizeof(uint32_t));
  if (ctx.suppressed == NULL) {
    lang_module_free(mod);
    lang_tokens_free(tokens);
    return 1;
  }

  /* Scan comments between tokens for suppression directives. */
  size_t pos = 0;
  uint32_t line = 1;
  for (size_t i = 0; i < n_tokens; i++) {
    if (tokens[i].kind == LANG_TOK_EOF) {
      break;
    }
    size_t off = (size_t)tokens[i].offset;
    if (off < pos || off > len) {
      break;
    }
    scan_directive_gap(src, off, &pos, &line, &ctx);
    pos = off + (size_t)tokens[i].length;
    line = tokens[i].end_line;
  }
  scan_directive_gap(src, len, &pos, &line, &ctx);

  collect_deprecations(&ctx, mod);
  LangProgram *prog = NULL;
  LangDiag loader_diag;
  lang_diag_init(&loader_diag);
  if (lang_program_load_source_overlays(p, src, len, overlays, n_overlays,
                                        1u, &prog, &loader_diag) == 0 &&
      prog != NULL) {
    ctx.loaded_analysis = 1;
    apply_program_analysis(&ctx, prog);
    LangDiag sema_diag;
    lang_diag_init(&sema_diag);
    (void)lang_check_module(lang_program_module(prog), &sema_diag);
    if (!ctx.oom) {
      collect_program_casts(&ctx, prog);
    }
  }
  if (!ctx.oom) {
    for (size_t i = 0; i < mod->n_items; i++) {
      if (lint_cancel_poll(&ctx)) {
        break;
      }
      walk_item(&ctx, mod->items[i]);
      if (ctx.oom || ctx.cancelled) {
        break;
      }
    }
  }
  if (prog != NULL) {
    lang_program_free(prog);
  }

  lang_module_free(mod);
  lang_tokens_free(tokens);

  if (ctx.oom || ctx.cancelled) {
    for (size_t i = 0; i < ctx.count; i++) {
      free(ctx.list[i].message);
      free(ctx.list[i].fix_replacement);
    }
    free(ctx.list);
    free(ctx.bindings);
    free(ctx.deps);
    free(ctx.casts);
    free(ctx.suppressed);
    return ctx.cancelled && !ctx.oom ? 2 : 1;
  }
  if (ctx.count > 1) {
    qsort(ctx.list, ctx.count, sizeof(*ctx.list), cmp_findings);
  }
  free(ctx.bindings);
  free(ctx.deps);
  free(ctx.casts);
  free(ctx.suppressed);
  if (out != NULL) {
    *out = ctx.list;
  } else {
    for (size_t i = 0; i < ctx.count; i++) {
      free(ctx.list[i].message);
      free(ctx.list[i].fix_replacement);
    }
    free(ctx.list);
  }
  if (out_count != NULL) {
    *out_count = ctx.count;
  }
  if (out_suppressed != NULL) {
    *out_suppressed = ctx.suppressed_count;
  }
  return 0;
}

int lang_lint_findings(const char *src, size_t len, const char *path,
                       LangLintFinding **out, size_t *out_count,
                       LangDiag *out_diag) {
  return lint_findings_impl(src, len, path, NULL, 0, out, out_count, NULL,
                            out_diag, NULL, NULL);
}

int lang_lint_findings_overlay(const char *src, size_t len, const char *path,
                               const LangOverlay *overlays,
                               size_t n_overlays, LangLintFinding **out,
                               size_t *out_count, LangDiag *out_diag) {
  return lint_findings_impl(src, len, path, overlays, n_overlays, out,
                            out_count, NULL, out_diag, NULL, NULL);
}

int lang_lint_findings_overlay_cancellable(const char *src, size_t len,
                                           const char *path,
                                           const LangOverlay *overlays,
                                           size_t n_overlays,
                                           LangLintFinding **out,
                                           size_t *out_count,
                                           LangDiag *out_diag,
                                           LangCancelFn cancel,
                                           void *cancel_ud) {
  return lint_findings_impl(src, len, path, overlays, n_overlays, out,
                            out_count, NULL, out_diag, cancel, cancel_ud);
}

void lang_lint_findings_free(LangLintFinding *findings, size_t count) {
  if (findings == NULL) {
    return;
  }
  for (size_t i = 0; i < count; i++) {
    free(findings[i].message);
    free(findings[i].fix_replacement);
  }
  free(findings);
}

/* ---- file / JSON output ----------------------------------------------- */

static void print_json_string(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s;
       p != NULL && *p != '\0'; p++) {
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

static void emit_diag_json_item(FILE *out, const char *code,
                                const char *message, const char *file,
                                const LangSpan *span, const char *severity) {
  fputs("{\"code\":", out);
  print_json_string(out, code);
  fputs(",\"message\":", out);
  print_json_string(out, message);
  fputs(",\"file\":", out);
  print_json_string(out, file);
  fprintf(out, ",\"line\":%lu,\"column\":%lu,\"end_line\":%lu,"
               "\"end_column\":%lu,\"severity\":",
          (unsigned long)span->line, (unsigned long)span->column,
          (unsigned long)span->end_line, (unsigned long)span->end_column);
  print_json_string(out, severity);
  fputc('}', out);
}

static void emit_finding_json_item(FILE *out, const LangLintFinding *f,
                                   const char *file, const char *src,
                                   size_t len) {
  fputs("{\"code\":", out);
  print_json_string(out, f->code);
  fputs(",\"message\":", out);
  print_json_string(out, f->message != NULL ? f->message : "");
  fputs(",\"file\":", out);
  print_json_string(out, file);
  fprintf(out, ",\"line\":%lu,\"column\":%lu,\"end_line\":%lu,"
               "\"end_column\":%lu,\"severity\":",
          (unsigned long)f->span.line, (unsigned long)f->span.column,
          (unsigned long)f->span.end_line,
          (unsigned long)f->span.end_column);
  print_json_string(out, "warning");
  if (f->has_fix) {
    fputs(",\"fix\":{\"label\":", out);
    print_json_string(out, f->fix_label != NULL ? f->fix_label : "Apply fix");
    fputs(",\"edits\":[{\"start\":", out);
    fprintf(out, "%lu,\"end\":%lu,\"replacement\":",
            (unsigned long)f->fix_start, (unsigned long)f->fix_end);
    if (f->fix_replacement != NULL && f->fix_replacement_len > 0) {
      char *repl = dup_bytes(f->fix_replacement, f->fix_replacement_len);
      if (repl != NULL) {
        print_json_string(out, repl);
        free(repl);
      } else {
        print_json_string(out, "");
      }
    } else {
      print_json_string(out, "");
    }
    fputs("}]}", out);
  }
  fputc('}', out);
  (void)src;
  (void)len;
}

static void find_line_bounds(const char *src, size_t len, uint32_t line,
                             size_t *out_start, size_t *out_end) {
  size_t start = 0;
  size_t pos = 0;
  uint32_t cur = 1;
  while (cur < line && pos < len) {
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
  size_t end = start;
  while (end < len && src[end] != '\n' && src[end] != '\r') {
    end++;
  }
  *out_start = start;
  *out_end = end;
}

static void render_warning_human(FILE *out, const char *src, size_t len,
                                 const char *file, const char *code,
                                 const char *message, const LangSpan *span) {
  fprintf(out, "%s:%lu:%lu: warning: %s [%s]\n", file,
          (unsigned long)span->line, (unsigned long)span->column, message,
          code);
  size_t start = 0;
  size_t end = 0;
  find_line_bounds(src, len, span->line, &start, &end);
  if (start >= end || start >= len) {
    return;
  }
  size_t line_len = end - start;
  if (line_len > 1000u) {
    line_len = 1000u;
  }
  fputs("  ", out);
  fwrite(src + start, 1, line_len, out);
  fputc('\n', out);
  uint32_t col = span->column > 0 ? span->column - 1u : 0u;
  if (col > 500u) {
    col = 500u;
  }
  fputs("  ", out);
  for (uint32_t i = 0; i < col; i++) {
    fputc(' ', out);
  }
  fputs("^\n", out);
}

static LangSourceGraph *g_lint_source_graph = NULL;
static int g_lint_source_depth = 0;

void lang_lint_source_cache_begin(void) {
  if (g_lint_source_depth++ > 0) {
    return;
  }
  const char *store_dir = getenv("LANG_STORE");
  if (store_dir == NULL || store_dir[0] == '\0') {
    store_dir = ".lang/store";
  }
  g_lint_source_graph = lang_sgraph_new(store_dir, "source-v1");
  if (g_lint_source_graph != NULL) {
    lang_sgraph_activate(g_lint_source_graph);
  }
}

void lang_lint_source_cache_end(void) {
  if (g_lint_source_depth == 0 || --g_lint_source_depth > 0) {
    return;
  }
  if (g_lint_source_graph != NULL) {
    LangSourceGraph *g = g_lint_source_graph;
    g_lint_source_graph = NULL;
    if (lang_sgraph_active() == g) {
      lang_sgraph_deactivate();
    } else {
      lang_sgraph_free(g);
    }
  }
}

/* Returns 0 ok, -1 I/O error, -2 too large. Reads flow through the active
 * source query graph (or directly when none is configured). */
static int read_whole_file(const char *path, char **out_buf, size_t *out_len) {
  return lang_sgraph_read_active(path, out_buf, out_len);
}

int lang_lint_file(const char *path, int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file for 'lint'\n");
    return 2;
  }
  lang_lint_source_cache_begin();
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
    if (json) {
      fputs("{\"schema_version\":1,\"diagnostics\":[", stdout);
      emit_diag_json_item(stdout, d.code, d.message, d.file, &d.span,
                          "error");
      fputs("]}\n", stdout);
    } else {
      lang_diag_render_human(stderr, &d, NULL, 0);
    }
    lang_lint_source_cache_end();
    return 1;
  }
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    lang_lint_source_cache_end();
    return 2;
  }

  LangLintFinding *findings = NULL;
  size_t count = 0;
  size_t suppressed = 0;
  LangDiag diag;
  lang_diag_init(&diag);
  if (lint_findings_impl(src, len, path, NULL, 0, &findings, &count,
                         &suppressed, &diag, NULL, NULL) != 0) {
    if (diag.has_error) {
      if (json) {
        fputs("{\"schema_version\":1,\"diagnostics\":[", stdout);
        emit_diag_json_item(stdout, diag.code, diag.message, diag.file,
                            &diag.span, "error");
        fputs("]}\n", stdout);
      } else {
        lang_diag_render_human(stderr, &diag, src, len);
      }
    } else {
      fprintf(stderr, "lang: error: failed to lint '%s'\n", path);
    }
    free(src);
    lang_lint_source_cache_end();
    return 1;
  }

  if (json) {
    fputs("{\"schema_version\":1,\"diagnostics\":[", stdout);
    for (size_t i = 0; i < count; i++) {
      if (i > 0) {
        fputc(',', stdout);
      }
      emit_finding_json_item(stdout, &findings[i], path, src, len);
    }
    fputc(']', stdout);
    if (suppressed > 0) {
      fprintf(stdout, ",\"suppressed\":%lu",
              (unsigned long)suppressed);
    }
    fputs("}\n", stdout);
  } else {
    for (size_t i = 0; i < count; i++) {
      render_warning_human(stderr, src, len, path, findings[i].code,
                           findings[i].message, &findings[i].span);
    }
  }

  lang_lint_findings_free(findings, count);
  free(src);
  lang_lint_source_cache_end();
  return count > 0 ? 1 : 0;
}
