#ifndef LANG_FRONTEND_PARSER_H
#define LANG_FRONTEND_PARSER_H

#include "ast.h"
#include "diag.h"
#include "lexer.h"

#include <stddef.h>

/* Parse a token stream into a LangModule. `src` is the original source buffer
 * the tokens reference; identifiers and string literals are copied into the
 * module arena, so the source buffer may be released after this returns.
 * Returns 0 on success, 1 on a diagnostic (out_diag). */
int lang_parse_tokens(const char *path, const char *src,
                      const LangToken *tokens, size_t n_tokens,
                      LangModule **out_module, LangDiag *out_diag);

/* Convenience: lex + parse a source buffer. */
int lang_parse_source(const char *path, const char *src, size_t len,
                      LangModule **out_module, LangDiag *out_diag);

/* Cancellable variants: return 0 on success, 1 on a diagnostic, and 2 when
 * cancelled (no diagnostic, *out_cancelled set, no module produced). */
int lang_parse_tokens_cancellable(const char *path, const char *src,
                                  const LangToken *tokens, size_t n_tokens,
                                  LangModule **out_module, LangDiag *out_diag,
                                  LangCancelFn cancel, void *cancel_ud,
                                  int *out_cancelled);
int lang_parse_source_cancellable(const char *path, const char *src,
                                  size_t len, LangModule **out_module,
                                  LangDiag *out_diag, LangCancelFn cancel,
                                  void *cancel_ud, int *out_cancelled);

void lang_module_free(LangModule *mod);

#endif /* LANG_FRONTEND_PARSER_H */
