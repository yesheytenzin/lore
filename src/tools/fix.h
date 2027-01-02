#ifndef LANG_TOOLS_FIX_H
#define LANG_TOOLS_FIX_H

#include "lint.h"

#include <stddef.h>

/* A byte-range edit produced by the unused-value fixer. */
typedef struct LangFixEdit {
  size_t start;
  size_t end;
} LangFixEdit;

/* Compute the merged, ascending statement-removal edits for the given W0101
 * lint findings. Returns 0 on success (with *out NULL and *out_count 0 when
 * no edits are produced), or -1 on allocation failure. Free *out with
 * lang_fix_edits_free. */
int lang_fix_unused_value_edits(const char *src, size_t len,
                                const LangLintFinding *findings, size_t count,
                                LangFixEdit **out, size_t *out_count);
void lang_fix_edits_free(LangFixEdit *edits);

/* Apply deterministic fixes to one file.
 *
 * rule: "unused-value" removes statements flagged by W0101 (pure expression
 *       statements whose value is discarded), preserving comments and
 *       surrounding layout as much as possible;
 *       "unused-local" removes W0102 local declarations with pure/no
 *       initializer (findings without a safe structured fix are left alone);
 *       "unreachable" removes statements flagged by W0104;
 *       "unused-import" removes unused alias/wildcard import declarations
 *       flagged by W0105;
 *       "redundant-cast" removes W0106 casts whose resolved operand and target
 *       types are identical, parenthesizing non-atomic operands;
 *       "deprecated" (alias "migration") applies the replacement named by
 *       `@deprecated(NAME)` on W0200 reference sites, including references to
 *       imported declarations and replacements resolved across imports;
 *       "lint" applies all structured lint fixes above (iterated to a fixed
 *       point, bounded at 8 passes) without formatting;
 *       "whitespace" or "format" applies the canonical formatter;
 *       "all" (or NULL) applies all structured lint fixes then formatting.
 *
 * check: if non-zero, do not write; return 1 when a fix would change the file
 *        and 0 when nothing would change.
 * write: if non-zero (and check is zero), atomically replace the file
 *        (temp file + rename); return 0.
 * json: emit a schema_version 1 object to stdout:
 *         {"schema_version":1,"command":"fix","ok":bool,"changed":bool,
 *          "rule":"...","files":[{"path":"...","changed":bool}]}
 *
 * Returns 0 on success/unchanged, 1 when a checked file would change or a
 * source diagnostic was produced, and 2 on I/O or usage errors (including an
 * unknown rule). */
int lang_fix_file(const char *path, const char *rule, int check, int write,
                  int json);

#endif /* LANG_TOOLS_FIX_H */
