#ifndef LANG_CODEGEN_EMIT_C_H
#define LANG_CODEGEN_EMIT_C_H

#include "../ir/ir.h"

/* Emit deterministic C11 for a verified IR module. Returns 0 on success, 1
 * when diagnostics were added to `issues` (e.g. missing main or OOM). */
int lang_emit_c(const LangIrModule *mod, FILE *out, LangIrIssueList *issues);

#endif /* LANG_CODEGEN_EMIT_C_H */
