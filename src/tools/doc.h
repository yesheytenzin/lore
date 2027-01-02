#ifndef LANG_TOOLS_DOC_H
#define LANG_TOOLS_DOC_H

#include <stddef.h>

/* Documentation tooling for Lang source files.
 *
 * Doc comments are line comments whose text begins with `///` (own line,
 * attached to the immediately following top-level item) or `//!` (module
 * documentation).  A block of consecutive `///` lines attaches to a top-level
 * item when the last line of the block is the line immediately before the
 * item's first token.  One optional leading space after the marker is
 * stripped from each line; trailing horizontal whitespace is stripped.
 *
 * Check policy: every `pub` top-level item MUST have a non-empty `///` doc
 * block.  Private items are optional.  Undocumented or empty-doc `pub` items
 * make `lang_doc_check_file` return 1 (and JSON `ok:false`); all other scan
 * successes return 0.
 */

/* Validate documentation on one .lore file, or a docs tree when `path` is a
 * directory or Markdown file.
 *
 * For a .lore file, with json != 0 writes one schema_version 1 JSON document:
 *   {"schema_version":1,"command":"doc","ok":bool,"module_doc":"...",
 *    "items":[{"name":"...","kind":"fn","is_pub":bool,"line":N,
 *              "has_docs":bool,"doc":"..."}]}
 * Otherwise undocumented `pub` items are reported on stderr.
 *
 * For a docs tree (e.g. `docs` or the repository root) validates docs index
 * coverage, Markdown link targets, diagnostic code references, IR opcode
 * references, tool paths, CLI flags/commands, and Make targets. With json != 0
 * writes a schema_version 1 `doc-check` document with summary counts and
 * `E0352` diagnostics; otherwise reports `file:line: error: E0352: [rule] ...`
 * on stderr.
 *
 * Returns 0 when clean, 1 on a source diagnostic or documentation/freshness
 * check failure, and 2 on I/O/usage errors. */
int lang_doc_check_file(const char *path, int json);

/* Extract deterministic Markdown documentation from an in-memory source
 * buffer.  The result is a newly allocated NUL-terminated string (free with
 * free()), or NULL on a lex/parse diagnostic or allocation failure.  Output
 * contains no host paths or timestamps; items are sorted by (kind, name, line).
 * *out_items receives the total top-level item count and *out_documented the
 * count with non-empty docs when non-NULL. */
char *lang_doc_extract_source(const char *src, size_t len, const char *path,
                              size_t *out_len, int *out_items,
                              int *out_documented);

/* Generate documentation for one file.
 *
 * With json == 0 prints deterministic Markdown to stdout.  With json != 0
 * prints a schema_version 1 JSON document to stdout containing module_doc and
 * items (including `signature`).
 *
 * Returns 0 on success, 1 on a source diagnostic/limit error, and 2 on I/O or
 * usage errors. */
int lang_doc_file(const char *path, int json);

/* Generate a deterministic Markdown reference tree under out_dir.
 * Produces index.md, one <module>.md page per input file, and one
 * <module>.<kind>.<name>.md page per top-level item.  Existing files are only
 * overwritten when they start with the lang doc generated-file marker;
 * unrelated files in out_dir are left untouched.  The input may be a .lore
 * file or a directory scanned recursively for .lore files in sorted order.
 * Returns 0 on success, 1 on source/limit errors, and 2 on I/O/usage errors. */
int lang_doc_reference_tree(const char *path, const char *out_dir);

/* Extract and run fenced doc-tests from `///` doc comments.
 * Recognized fences are tagged `lang-doc-test` (or `lore-doc-test`) with an
 * optional mode: check (default), compile, run, expect-fail/fail, or
 * ignore/skip.  Unsupported fences are skipped.  Human output reports one
 * deterministic line per test plus a summary; with json != 0 a schema_version
 * 1 document is printed.  Returns 0 when all tests pass, 1 on test failures
 * or source diagnostics, and 2 on I/O/usage errors. */
int lang_doc_test_path(const char *path, int json);

#endif /* LANG_TOOLS_DOC_H */
