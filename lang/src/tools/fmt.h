#ifndef LANG_TOOLS_FMT_H
#define LANG_TOOLS_FMT_H

#include <stddef.h>

/* Format a Lang source buffer in memory.
 *
 * Returns a newly allocated, NUL-terminated canonical source string on
 * success (caller frees with free()), or NULL when the input cannot be lexed
 * or parsed (syntax error / invalid UTF-8).  *out_len receives the byte length
 * of the result when non-NULL.  *changed receives 1 when the result differs
 * from the input, 0 when the input was already formatted (non-NULL required
 * safe to pass NULL).
 *
 * Formatting is token-stream driven: tokens and string/character literals are
 * emitted verbatim, comments are preserved, and no semantic change is made.
 * The function is deterministic and idempotent:
 *   lang_fmt_source(lang_fmt_source(x)) == lang_fmt_source(x). */
char *lang_fmt_source(const char *src, size_t len, size_t *out_len,
                      int *changed);

/* Format one file.
 *
 * check:  if non-zero, do not write; return 1 when the file would change and
 *         0 when it is already formatted.
 * write:  if non-zero (and check is zero), atomically replace the file with
 *         its formatted form via a temporary file + rename; return 0.
 * json:   emit a schema_version 1 JSON object to stdout:
 *           {"schema_version":1,"command":"fmt","ok":bool,
 *            "changed":bool,"files":[{"path":"...","changed":bool}]}
 *         otherwise human messages go to stderr.
 *
 * Returns 0 on success/unchanged, 1 when a checked file would change or a
 * source diagnostic was produced, and 2 on I/O or usage errors. */
int lang_fmt_file(const char *path, int check, int write, int json);

#endif /* LANG_TOOLS_FMT_H */
