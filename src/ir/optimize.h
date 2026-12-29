#ifndef LANG_IR_OPTIMIZE_H
#define LANG_IR_OPTIMIZE_H

#include "ir.h"

/* Deterministic inlining budgets (enabled at -O2 and -O3). */
#define LANG_IR_INLINE_MAX_CALLEE_INSTRS 24u
#define LANG_IR_INLINE_MAX_SITES 64u
#define LANG_IR_INLINE_MAX_ADDED 512u
#define LANG_IR_INLINE_MAX_DEPTH 2

/* Deterministic counters published by the optimizer.
 *
 * All fields are zeroed before each run and populated only on success. The
 * optimizer never removes functions. `instrs_removed` counts net instructions
 * deleted by folding/DCE/store cleanup; `inline_instrs_added` counts net
 * instructions added by inlining (sum of argument stores plus copied callee
 * instructions) and may exceed `instrs_removed` on inlining-heavy programs. */
typedef struct LangIrOptimizeStats {
  size_t instrs_before;
  size_t instrs_after;
  size_t instrs_removed;
  size_t inline_sites;
  size_t inline_instrs_added;      /* net instructions added by inlining */
  size_t inline_rejected_recursive;
  size_t inline_rejected_budget;
  size_t inline_rejected_depth;
  size_t copy_propagations;        /* LOAD_LOCAL rewritten to source local */
  size_t constants_folded;         /* ops/loads replaced by literal pushes */
  size_t redundant_local_stores;   /* self/duplicate stores lowered to POP */
  size_t dead_local_stores;        /* overwritten stores lowered to POP */
} LangIrOptimizeStats;

/* Zero-initialize an optimizer stats record. Safe on NULL. */
void lang_ir_optimize_stats_init(LangIrOptimizeStats *stats);

/* Run verified optimizer passes on `mod` and optionally report counters.
 *
 * opt_level <= 0 is a no-op (the -O0 path). At opt_level >= 1 per-function
 * deterministic fixpoint passes run: constant folding, basic-block local copy
 * propagation (rewriting loads of copied locals to their source), redundant
 * local-store lowering to POP, dead pure-instruction elimination and trivial
 * jump/branch/unreachable cleanup.
 * At opt_level >= 2 a deterministic small-function inlining pass additionally
 * runs between cleanup fixpoints. It inlines non-extern callees with at most
 * LANG_IR_INLINE_MAX_CALLEE_INSTRS instructions, at most
 * LANG_IR_INLINE_MAX_SITES sites and LANG_IR_INLINE_MAX_ADDED added
 * instructions per module, and nesting depth at most LANG_IR_INLINE_MAX_DEPTH.
 * Callees that participate in a call-graph cycle are rejected. Argument
 * evaluation order, source line/column metadata and the relative order of all
 * tracing/trapping operations are preserved; copied callee return points
 * become jumps to a fresh continuation label.
 * The verifier runs before and after each pass; any invalid IR fails closed
 * with deterministic E0000 issues appended to `issues` (which must be
 * initialised by the caller). Returns 0 on success, 1 on verification or
 * allocation failure. `stats` may be NULL; when non-NULL it is zeroed on
 * entry and published only on success. */
int lang_ir_optimize_module_stats(LangIrModule *mod, int opt_level,
                                  LangIrIssueList *issues,
                                  LangIrOptimizeStats *stats);

/* Backwards-compatible wrapper around lang_ir_optimize_module_stats(). */
int lang_ir_optimize_module(LangIrModule *mod, int opt_level,
                            LangIrIssueList *issues);

#endif /* LANG_IR_OPTIMIZE_H */
