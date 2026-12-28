#ifndef LANG_TOOLS_LINT_H
#define LANG_TOOLS_LINT_H

#include "../frontend/diag.h"

#include <stddef.h>

/* A single lint finding produced from the parsed AST.
 *
 * offset/length are the byte range of the whole offending statement (used by
 * the fixer); span is the primary expression span used for diagnostics. */
typedef struct LangLintFinding {
  size_t offset;
  size_t length;
  LangSpan span;
  const char *code;
  const char *message;
} LangLintFinding;

/* Lint a source buffer, returning all findings (caller frees with
 * lang_lint_findings_free).  Only W0101 (unused_value) is emitted.
 *
 * Suppression directives are line comments (or block comments) containing
 * `@allow(W0101)` (also `@suppress(...)`, or a W0199 comment naming W0101);
 * a directive on line L suppresses warnings on line L and line L+1.
 * Multiple codes may be comma-separated, an optional reason may follow, and
 * `*` suppresses all warnings.
 *
 * Returns 0 on success (even when findings are produced; check *out_count),
 * or 1 on a lex/parse diagnostic (filled into out_diag). */
int lang_lint_findings(const char *src, size_t len, const char *path,
                       LangLintFinding **out, size_t *out_count,
                       LangDiag *out_diag);
void lang_lint_findings_free(LangLintFinding *findings);

/* Lint one file.
 *
 * Returns 0 when no warnings were produced, 1 when warnings (or a source
 * diagnostic) were produced, and 2 on I/O or usage errors.  With json != 0 a
 * schema_version 1 document is written to stdout:
 *   {"schema_version":1,"diagnostics":[
 *      {"code":"W0101","message":"...","file":"...","line":N,"column":N,
 *       "end_line":N,"end_column":N,"severity":"warning"}]}
 * Human diagnostics are written to stderr. */
int lang_lint_file(const char *path, int json);

#endif /* LANG_TOOLS_LINT_H */
