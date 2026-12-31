#ifndef LANG_IR_MIN_SIZE_H
#define LANG_IR_MIN_SIZE_H

#include "ir.h"

/* Deterministic IR-level `--min-size` pass.
 *
 * Consumes a verified LangIrModule before native emission and performs:
 *
 *   1. deterministic unreachable-instruction/block removal within every
 *      defined function (CFG reachability from instruction 0, with dense
 *      label renumbering);
 *   2. safe dead-stack-expression cleanup: self-contained pure stack segments
 *      produced only to be consumed by `POP` are removed when every operation
 *      is side-effect-free and provably non-trapping (literal pushes/loads/
 *      DUP/POP/bitwise/boolean/numeric comparisons, and constant arithmetic
 *      proven not to trap). Any expression that could call, trap, write
 *      memory/locals/globals, or depends on unknown operands for a trapping
 *      op is kept;
 *   3. dead-global elimination: a global with no reachable `LOAD_GLOBAL` is
 *      unobservable, so every store to it is rewritten to a stack-balanced
 *      `POP` (preserving evaluation and side effects) and the global entry is
 *      removed with remaining globals renumbered;
 *   4. dead-string removal and exact duplicate-string merging (length +
 *      bytes), remapping `PUSH_STR` operands to dense canonical indexes;
 *   5. unused-local compaction: non-parameter locals never referenced by
 *      `LOAD_LOCAL`/`STORE_LOCAL` are removed and remaining local indexes
 *      are densely renumbered (parameters keep their indexes and order);
 *   6. reachability / dead-function GC from the non-extern `main` function
 *      (and the synthesised global initializer when `mod->has_init` is set)
 *      and identical function folding (ICF) over reachable defined
 *      functions: functions with equal signatures, local layouts, labels and
 *      canonical instruction streams (calls resolved by greatest-fixed-point
 *      partition refinement, line/column metadata ignored) are folded into
 *      one representative. The `main` function always remains the
 *      representative of its class so native backends can still find the
 *      entry symbol; `mod->init_func` is rewritten when the initializer folds
 *      or moves;
 *   7. unused-type compaction: non-primitive aggregate types unreachable from
 *      surviving globals, function signatures/locals and instructions
 *      (transitively through array element/struct field/enum payload types)
 *      are removed and all type references are densely renumbered. Primitive
 *      types 0..LANG_IR_PRIM_COUNT-1 keep their fixed indexes.
 *
 * The global/string/dead-store stages run to a deterministic fixed point with
 * dead-stack cleanup so that removing a dead store or dead expression frees
 * any globals/strings only referenced by it, and a single pass reaches the
 * same state as repeated passes (idempotence).
 *
 * The pass is deterministic: a pure function of the input IR, with no
 * timestamps, pointer ordering, randomness or host dependence. It preserves
 * verifier validity and language semantics. Anything that is not provably
 * safe (e.g. a global that is loaded, an extern declaration, a function whose
 * calls differ) is left alone or kept.
 *
 * Dead-global visibility assumption: LangIr has no linkage/export attribute
 * on LangIrGlobal, and no IR op takes a global's address or lets code
 * outside the module name a module global (extern declarations are bodyless
 * functions, verified to have zero instructions, and every backend emits
 * globals with internal/local names). The pass therefore treats globals as
 * module-private: only reachable `LIR_LOAD_GLOBAL` operations keep a global
 * alive. A future IR export/linkage flag or address-of-global operation must
 * mark such globals as GC roots (see `global_externally_visible` in
 * min_size.c) before they can be removed.
 *
 * Failure behaviour: `mod` is verified before and after the pass. Invalid IR
 * fails closed with deterministic E0000 issues appended to `issues` and a
 * nonzero return; unsupported/missing `main` also fails closed. `stats` is
 * zeroed on entry and only populated on success, so a failed call never
 * publishes partial/stale statistics. Each stage allocates and validates
 * before mutating, so a failing stage leaves that stage's input intact. A
 * nonzero return means the caller must not consume the module further (on
 * pre-pass validation failure the module is untouched; later OOM/failure may
 * leave a semantically equivalent partially optimised module from stages
 * that already committed).
 */

typedef struct LangIrMinSizeStats {
  size_t functions_before;
  size_t functions_after;
  size_t functions_removed; /* total decrease: dead + folded */
  size_t functions_dead;    /* unreachable functions removed */
  size_t functions_folded;  /* duplicate reachable bodies folded */
  size_t globals_before;
  size_t globals_after;
  size_t globals_removed;
  size_t dead_global_stores; /* STORE_GLOBAL rewritten to POP */
  size_t strings_before;
  size_t strings_after;
  size_t strings_removed; /* total decrease: dead + deduped */
  size_t strings_dead;    /* referenced only from removed code */
  size_t strings_deduped; /* duplicate live strings merged */
  size_t types_before;
  size_t types_after;
  size_t types_removed;   /* unused non-primitive types compacted away */
  size_t locals_before;   /* total local-table entries (incl. params) */
  size_t locals_after;
  size_t locals_removed;  /* total decrease: dead/folded + pruned locals */
  size_t instrs_before;
  size_t instrs_after;
  size_t instrs_removed;   /* net reduction (0 when layout added labels) */
  size_t instrs_added;     /* synthetic cold-layout label instructions */
  size_t jumps_threaded;     /* jumps retargeted past trampoline labels */
  size_t jumps_removed;      /* unconditional jumps dropped (fallthrough) */
  size_t conditionals_folded;/* conditional branch-to-fallthrough -> POP */
  size_t branches_inverted;  /* NOT;JZ/JNZ -> inverted branch, NOT removed */
  size_t cold_blocks_moved;  /* cold RET/JMP blocks laid out after hot code */
  size_t cold_branch_inversions; /* hot fallthrough branches retargeted cold */
  size_t cold_instrs_moved;  /* instructions relocated by cold layout */
  size_t peepholes_applied;  /* local size-oriented peephole rewrites */
  size_t peephole_estimated_bytes_saved; /* deterministic size estimate */
} LangIrMinSizeStats;

/* Zero-initialize a stats record. Safe on NULL. */
void lang_ir_min_size_stats_init(LangIrMinSizeStats *stats);

/* Run the deterministic IR-level min-size pass on `mod`.
 *
 * `issues` must be initialized by the caller. `stats` may be NULL; when
 * non-NULL it is zeroed on entry and populated only on success. Instruction
 * totals and report subtractions are overflow-checked. Returns 0 on success,
 * nonzero on invalid IR / allocation failure / internal error.
 */
int lang_ir_min_size_module(LangIrModule *mod, LangIrMinSizeStats *stats,
                            LangIrIssueList *issues);

#endif /* LANG_IR_MIN_SIZE_H */
