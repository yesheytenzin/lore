#ifndef LANG_BUILD_C_HEADER_H
#define LANG_BUILD_C_HEADER_H

#include "../frontend/ast.h"
#include "../ir/ir.h"

#include <stdio.h>

/* Emit a deterministic C header for the checked module's `extern "C"`
 * declarations and `@repr(c)` (plus referenced) aggregate types. Returns 0
 * on success; on failure records an E0200 issue in `issues` and returns -1. */
int lang_c_header_emit_module(const LangModule *mod, FILE *out,
                              LangIrIssueList *issues);

#endif /* LANG_BUILD_C_HEADER_H */
