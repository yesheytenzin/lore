#ifndef LANG_FRONTEND_AST_CODEC_H
#define LANG_FRONTEND_AST_CODEC_H

#include "ast.h"

#include <stddef.h>

/* Deterministic binary codec for a parser-produced LangModule AST.
 *
 * The encoding covers every parse-time field used by the loader, type
 * checker, ownership checker, and backends. The module path is deliberately
 * not encoded: callers pass the canonical source path on decode so cached
 * payloads are independent of the build/checkout location. */

/* Encode `mod`. Returns 0 on success and writes a malloc'd buffer to *out /
 * *out_len (caller frees). Returns -1 on allocation failure. */
int lang_ast_serialize_module(const LangModule *mod, unsigned char **out,
                              size_t *out_len);

/* Strictly decode an encoded module. Returns a freshly parsed-shape module
 * (caller frees with lang_module_free) with `mod->path` set to `path`, or
 * NULL on malformed/truncated/unsupported input. Never accepts trailing
 * bytes or out-of-range enum/flag/count values. */
LangModule *lang_ast_deserialize_module(const char *path,
                                        const unsigned char *data,
                                        size_t len);

#endif /* LANG_FRONTEND_AST_CODEC_H */
