#ifndef LANG_CODEGEN_EMIT_LLVM_H
#define LANG_CODEGEN_EMIT_LLVM_H

#include "../ir/ir.h"

/* Emit options for `lang_emit_llvm_ex`. */
typedef enum LangLlvmEmitFlags {
  LANG_LLVM_EMIT_NONE = 0u,
  /* Attach DWARF debug metadata (DICompileUnit/DIFile/DISubprogram and per
   * instruction DILocations) so backends emit a `.debug_line` table. */
  LANG_LLVM_EMIT_DEBUG_INFO = 1u << 0,
  /* Emit an explicit target triple independent of the host compiler:
   * x86_64-pc-linux-gnu or aarch64-unknown-linux-gnu respectively. When
   * neither target bit is set, the legacy host-detected triple is used. */
  LANG_LLVM_EMIT_TARGET_X86_64 = 1u << 1,
  LANG_LLVM_EMIT_TARGET_AARCH64 = 1u << 2,
  /* Emit a library module: no `main` function is required and no C ABI
   * `@main` wrapper is emitted, so several emitted modules can be compiled
   * to objects and linked into one executable. `__lang_bt_meta` is emitted
   * with weak linkage in every module so multiple modules can coexist. */
  LANG_LLVM_EMIT_LIBRARY = 1u << 3
} LangLlvmEmitFlags;

/* Emit deterministic textual LLVM IR for a verified stack IR module.
 *
 * The emitted module is self-contained: aggregate types, string constants,
 * runtime helper functions (traps/bounds/checked arithmetic/strings/print)
 * and a C ABI `main` wrapper are included. `opt_level` is recorded in the
 * module header comment; IR-level optimization is performed by
 * lang_ir_optimize_module before emission.
 *
 * When `flags` contains `LANG_LLVM_EMIT_DEBUG_INFO` the module additionally
 * carries deterministic DWARF metadata: a DICompileUnit, a DIFile with the
 * full source directory + leaf file name, one DISubprogram per function,
 * DIBasicType/DIDerivedType/DICompositeType nodes for parameter and local
 * types (primitives, strings as pointer types, structs, arrays, enums),
 * DILocalVariable + `llvm.dbg.declare` for every named parameter/local, and
 * per-instruction DILocations.
 *
 * Returns 0 on success, 1 when diagnostics were added to `issues` (invalid
 * IR, missing main function, unsupported construct or allocation failure).
 */
int lang_emit_llvm_ex(const LangIrModule *mod, FILE *out, int opt_level,
                      unsigned flags, LangIrIssueList *issues);

/* Emit deterministic textual LLVM IR for a verified stack IR module with
 * default options (`LANG_LLVM_EMIT_DEBUG_INFO`).
 *
 * Returns 0 on success, 1 when diagnostics were added to `issues` (invalid
 * IR, missing main function, unsupported construct or allocation failure).
 */
int lang_emit_llvm(const LangIrModule *mod, FILE *out, int opt_level,
                   LangIrIssueList *issues);

#endif /* LANG_CODEGEN_EMIT_LLVM_H */
