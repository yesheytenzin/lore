#ifndef LANG_TOOLS_LINT_H
#define LANG_TOOLS_LINT_H

#include "../frontend/diag.h"
#include "../frontend/loader.h"

#include <stddef.h>

/* A single lint finding produced from the parsed AST.
 *
 * offset/length are the byte range of the offending statement (used by the
 * fixer); span is the primary diagnostic span.  When has_fix is non-zero the
 * finding carries one deterministic byte-range edit: [fix_start, fix_end) is
 * replaced by fix_replacement_len bytes from fix_replacement (empty/NULL means
 * deletion).  fix_replacement is heap-owned by the finding and freed by
 * lang_lint_findings_free. */
typedef struct LangLintFinding {
  size_t offset;
  size_t length;
  LangSpan span;
  const char *code;
  char *message;
  int has_fix;
  const char *fix_label;
  size_t fix_start;
  size_t fix_end;
  char *fix_replacement;
  size_t fix_replacement_len;
} LangLintFinding;

/* Compute the deterministic whole-line/statement removal byte range for a
 * statement starting at offset with byte length.  Returns 1 and fills
 * out_start/out_end when a non-empty edit exists, 0 otherwise. */
int lang_lint_statement_removal_range(const char *src, size_t len,
                                      size_t offset, size_t length,
                                      size_t *out_start, size_t *out_end);

/* Lint a source buffer, returning all findings (caller frees with
 * lang_lint_findings_free).  Registered rules:
 *   W0101 unused_value      ignored pure expression result
 *   W0102 unused_local      local binding never referenced (or `_`-prefixed)
 *   W0103 unused_parameter  function/test parameter never referenced
 *   W0104 unreachable_code  statement after guarantee-terminating statement
 *   W0200 deprecated        reference to `@deprecated` declaration
 *   W0106 redundant_cast    explicit cast whose resolved source and target
 *                           types are identical (requires semantic analysis)
 *
 * Suppression directives are line comments (or block comments) containing
 * `@allow(CODE[, CODE...])` or `@suppress(...)` (also an alternate comment
 * naming W0199 together with the suppressed code).  A directive on line L
 * suppresses matching warnings on line L and line L+1.  `*` or `all`
 * suppresses all lint codes, and an optional reason may follow the codes.
 *
 * Returns 0 on success (even when findings are produced; check *out_count),
 * or 1 on a lex/parse diagnostic (filled into out_diag). */
int lang_lint_findings(const char *src, size_t len, const char *path,
                       LangLintFinding **out, size_t *out_count,
                       LangDiag *out_diag);

/* Same, consulting `overlays` (first match wins) when loading imported
 * modules instead of reading their filesystem contents. Type-aware rules use
 * the merged program's semantic analysis when it succeeds; unresolved
 * semantic state simply yields no type-aware finding, never a guessed one. */
int lang_lint_findings_overlay(const char *src, size_t len, const char *path,
                               const LangOverlay *overlays,
                               size_t n_overlays, LangLintFinding **out,
                               size_t *out_count, LangDiag *out_diag);

/* Cancellable lint: returns 0 on success, 1 on syntax/lexer diagnostic, and
 * 2 when `cancel` requested cancellation (no findings, no diagnostic). */
int lang_lint_findings_overlay_cancellable(const char *src, size_t len,
                                           const char *path,
                                           const LangOverlay *overlays,
                                           size_t n_overlays,
                                           LangLintFinding **out,
                                           size_t *out_count,
                                           LangDiag *out_diag,
                                           LangCancelFn cancel,
                                           void *cancel_ud);
void lang_lint_findings_free(LangLintFinding *findings, size_t count);

/* Lint one file.
 *
 * Returns 0 when no warnings were produced, 1 when warnings (or a source
 * diagnostic) were produced, and 2 on I/O or usage errors.  With json != 0 a
 * schema_version 1 document is written to stdout:
 *   {"schema_version":1,"diagnostics":[
 *      {"code":"W0101","message":"...","file":"...","line":N,"column":N,
 *       "end_line":N,"end_column":N,"severity":"warning",
 *       "fix":{"label":"...","edits":[
 *         {"start":N,"end":N,"replacement":"..."}]}}],
 *    "suppressed":N  (only present when N > 0)}
 * Human diagnostics are written to stderr. */
int lang_lint_file(const char *path, int json);

/* Activate/deactivate the process source query graph used by lint/fix so
 * imported modules are read once through the persistent store graph instead
 * of being re-read from disk on every pass. Nested calls are reference
 * counted; deactivation flushes and frees the graph. */
void lang_lint_source_cache_begin(void);
void lang_lint_source_cache_end(void);

#endif /* LANG_TOOLS_LINT_H */
