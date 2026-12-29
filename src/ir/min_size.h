#ifndef LANG_IR_MIN_SIZE_H
#define LANG_IR_MIN_SIZE_H

#include "ir.h"

/* Deterministic IR-level `--min-size` pass.
 *
 * Consumes a verified LangIrModule before native emission and performs:
 *
 *   1. reachability / dead-function GC from the non-extern `main` function
 *      (and the synthesised global initializer when `mod->has_init` is set);
 *   2. dead-global elimination: a global with no reachable `LOAD_GLOBAL` is
 *      unobservable, so every store to it is rewritten to a stack-balanced
 *      `POP` (preserving evaluation and side effects) and the global entry is
 *      removed from the table and renumbering the remaining globals;
 *   3. dead-string removal and exact duplicate-string merging (length +
 *      bytes), remapping `PUSH_STR` operands to dense canonical indexes;
 *   4. identical function folding (ICF) over reachable defined functions:
 *      functions with equal signatures, local layouts, labels and canonical
 *      instruction streams (calls resolved by greatest-fixed-point partition
 *      refinement, line/column metadata ignored) are folded into one
 *      representative. The `main` function always remains the representative
 *      of its class so native backends can still find the entry symbol;
 *      `mod->init_func` is rewritten when the initializer folds or moves.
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
  size_t instrs_before;
  size_t instrs_after;
  size_t instrs_removed;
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
