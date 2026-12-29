#ifndef LANG_CODEGEN_EMIT_LLVM_H
#define LANG_CODEGEN_EMIT_LLVM_H

#include "../ir/ir.h"

/* Emit deterministic textual LLVM IR for a verified stack IR module.
 *
 * The emitted module is self-contained: aggregate types, string constants,
 * runtime helper functions (traps/bounds/checked arithmetic/strings/print)
 * and a C ABI `main` wrapper are included. `opt_level` is recorded in the
 * module header comment; IR-level optimization is performed by
 * lang_ir_optimize_module before emission.
 *
 * Returns 0 on success, 1 when diagnostics were added to `issues` (invalid
 * IR, missing main function, unsupported construct or allocation failure).
 */
int lang_emit_llvm(const LangIrModule *mod, FILE *out, int opt_level,
                   LangIrIssueList *issues);

#endif /* LANG_CODEGEN_EMIT_LLVM_H */
