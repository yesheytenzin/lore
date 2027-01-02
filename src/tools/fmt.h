#ifndef LANG_TOOLS_FMT_H
#define LANG_TOOLS_FMT_H

#include <stddef.h>

/* Formatter style/configuration options.
 *
 * Defaults preserve the historical canonical style: 4-space indentation,
 * LF line endings, a single trailing newline, and no soft line wrapping.
 * line_width == 0 disables soft wrapping; positive values wrap at safe
 * token boundaries (after commas / binary operators). */
typedef struct LangFmtOptions {
  int line_width;
  int indent_width;
  int organize_imports;
  int trailing_newline;
} LangFmtOptions;

/* Initialize *opts to defaults (safe when opts is NULL). */
void lang_fmt_options_init(LangFmtOptions *opts);

/* Parse a strict, simple config file (`.langfmt.toml` / `langfmt.toml`).
 *
 * Supported keys: line_width (alias width), indent (alias indent_width),
 * organize_imports (bool), trailing_newline (bool). `#` comments and blank
 * lines are ignored; an optional `[fmt]` or `[format]` section header is
 * accepted. Unknown keys/sections, duplicate keys, and malformed values are
 * rejected deterministically. On success opts is updated and 0 returned; on
 * parse error -1 is returned and `err` (when non-NULL) receives a message. */
int lang_fmt_parse_config(const char *text, size_t len, LangFmtOptions *opts,
                          char *err, size_t err_cap);

/* Load and parse a config file. Returns 0 on success, -1 on I/O error, and
 * -2 on parse error or an oversized config file. `err` receives details. */
int lang_fmt_load_config(const char *path, LangFmtOptions *opts, char *err,
                         size_t err_cap);

/* Format a Lang source buffer in memory with explicit options.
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
 *   lang_fmt_source_with_options(x) ==
 *   lang_fmt_source_with_options(lang_fmt_source_with_options(x)). */
char *lang_fmt_source_with_options(const char *src, size_t len,
                                   const LangFmtOptions *opts,
                                   size_t *out_len, int *changed);

/* Cooperative-cancellation variant: `cancel` is polled at safe token/item
 * checkpoints with `ud`; when it returns nonzero formatting stops early,
 * returns NULL, and sets *out_cancelled to 1 (when non-NULL). *out_cancelled
 * is otherwise set to 0. Parse/lex calls remain indivisible checkpoints. */
typedef int (*LangFmtCancelFn)(void *ud);
char *lang_fmt_source_cancellable(const char *src, size_t len,
                                  size_t *out_len, int *changed,
                                  int *out_cancelled, LangFmtCancelFn cancel,
                                  void *ud);

/* Format a Lang source buffer in memory using default options.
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

/* Format one file with explicit options.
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
int lang_fmt_file_with_options(const char *path, int check, int write, int json,
                               const LangFmtOptions *opts);

/* Format one file using default options. See lang_fmt_file_with_options. */
int lang_fmt_file(const char *path, int check, int write, int json);

#endif /* LANG_TOOLS_FMT_H */
