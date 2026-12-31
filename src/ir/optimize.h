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
 * deleted by folding/DCE/store cleanup (it is 0 when other passes add more
 * instructions than they delete); `inline_instrs_added` counts net
 * instructions added by inlining (sum of argument stores plus copied callee
 * instructions), and optional -O2/-O3 loop hoisting adds one temporary local
 * plus a store/load pair per hoisted expression, so either transform may
 * increase `instrs_after` relative to `instrs_before`. */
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
  size_t dead_local_stores;        /* CFG-dead stores lowered to POP */
  size_t branch_folds;             /* literal conditional branches folded */
  size_t jumps_threaded;           /* jumps retargeted past empty trampolines */
  size_t dead_blocks_removed;      /* unreachable instructions removed */
  size_t algebraic_simplifications;/* safe identity strength reductions */
  size_t branch_inversions;        /* NOT feeding JZ/JNZ removed */
  size_t cross_block_constants;    /* LOAD_LOCAL folded via cross-block facts */
  size_t cross_block_copies;       /* LOAD_LOCAL rewritten via cross-block copy */
  size_t strength_reductions;      /* provably safe arithmetic/check rewrites */
  size_t checks_elided;            /* trapping checks removed by proof (R0002/R0003,
                                      plus range-proven assert/contract checks) */
  size_t loops_unrolled;           /* small counted loops unrolled (-O2+) */
  size_t loop_unrolled_iterations; /* total cloned loop-body iterations */
  size_t loop_unroll_instrs_added; /* net instructions added at unroll time */
  size_t loops_partially_unrolled; /* counted loops 2x-unrolled (-O2+) */
  size_t loop_partial_unroll_pairs; /* pair bodies cloned by 2x unrolling */
  size_t loop_partial_unroll_instrs_added; /* net instrs added by 2x unroll */
  size_t loop_invariant_hoisted;   /* pure non-trapping exprs hoisted (-O2+) */
  size_t scalar_replacements;      /* non-escaping local struct/array aggregates
                                      (including nested fields) split into fields */
  size_t scalar_locals_added;      /* scalar locals created by replacement */
} LangIrOptimizeStats;

/* Zero-initialize an optimizer stats record. Safe on NULL. */
void lang_ir_optimize_stats_init(LangIrOptimizeStats *stats);

/* Run verified optimizer passes on `mod` and optionally report counters.
 *
 * opt_level <= 0 is a no-op (the -O0 path). At opt_level >= 1 per-function
 * deterministic fixpoint passes run: constant folding, basic-block local copy
 * propagation (rewriting loads of copied locals to their source), bounded
 * cross-block CFG constant/copy propagation (LOAD_LOCAL rewritten to a literal
 * push or source local when every reachable predecessor agrees; skipped when
 * the analysis budget or fixpoint iteration cap is reached), redundant
 * local-store lowering to POP, CFG liveness-based dead local-store lowering to
 * POP, safe algebraic identity cleanup (x+0, x*1, x&~0, DUP-fed self-ops
 * such as x&x/x-x/x==x, ...), dead
 * pure-instruction elimination, NOT-feed conditional-branch inversion,
 * constant conditional-branch folding, proof-backed strength reduction /
 * check elision (unsigned div/mod by literal power-of-two to shift/mask,
 * integer x*0 and x%1 to literal zero, same-kind cast removal), jump
 * threading through label-only trampolines, and unreachable-block cleanup.
 * At opt_level >= 2 a deterministic small-function inlining pass, a bounded
 * counted-loop unroller (canonical straight-line loops with literal initial
 * value and at most 8 statically proven non-trapping iterations; rejected if
 * any increment can trap or the trip count is not bounded), and a safe
 * loop-invariant pure-expression hoisting pass (only provably non-trapping
 * expressions over locals not written in the loop, hoisted to a preheader
 * temporary) additionally run between cleanup fixpoints. It inlines non-extern
 * callees with at most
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
