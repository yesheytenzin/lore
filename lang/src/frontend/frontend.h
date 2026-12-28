#ifndef LANG_FRONTEND_FRONTEND_H
#define LANG_FRONTEND_FRONTEND_H

#include "ast.h"
#include "diag.h"
#include "lexer.h"
#include "parser.h"
#include "sema.h"

#include <stddef.h>
#include <stdio.h>

/* Run lexer -> parser -> sema on one source file.
 *
 * Returns 0 when the file checks cleanly, 1 when a diagnostic was produced,
 * and 2 on a usage or I/O error. Human diagnostics go to stderr with the
 * offending source line and a caret; with json != 0 a schema_version 1 JSON
 * document goes to stdout instead (an empty diagnostics array on success). */
int lang_check_file(const char *path, int json);

/* Same pipeline for an in-memory buffer. Returns 0 (ok) or 1 (diagnostic);
 * out_diag receives the error when returning 1. */
int lang_check_source(const char *path, const char *src, size_t len,
                      LangDiag *out_diag);

/* Lex a buffer into a token array (terminated by LANG_TOK_EOF). Returns 0 on
 * success, 1 on a diagnostic (stored in out_diag). Free with
 * lang_tokens_free. */
int lang_lex_all(const char *src, size_t len, const char *path,
                 LangToken **out_tokens, size_t *out_count, LangDiag *out_diag);

/* Read, lex and parse a file into a module. Returns 0 on success, 1 on a
 * source diagnostic (out_diag), 2 on I/O error (out_diag left with no
 * error). Free the module with lang_module_free. */
int lang_parse_file(const char *path, LangModule **out_module,
                    LangDiag *out_diag);

/* Render a diagnostic (human or JSON) to the given stream. */
void lang_diag_print(FILE *out, const LangDiag *d, const char *src,
                     size_t src_len, int json);

#endif /* LANG_FRONTEND_FRONTEND_H */
