#ifndef LANG_IR_OPTIMIZE_H
#define LANG_IR_OPTIMIZE_H

#include "ir.h"

/* Run verified per-function optimizer passes on `mod`.
 *
 * opt_level <= 0 is a no-op (the -O0 path). At opt_level >= 1 the passes run
 * in a deterministic fixpoint loop: constant folding / propagation, trivial
 * jump and empty-block cleanup, and dead pure-instruction elimination.
 * The verifier runs before and after each pass; any invalid IR fails closed
 * with deterministic E0000 issues appended to `issues` (which must be
 * initialised by the caller). Returns 0 on success, 1 on verification or
 * allocation failure. */
int lang_ir_optimize_module(LangIrModule *mod, int opt_level,
                            LangIrIssueList *issues);

#endif /* LANG_IR_OPTIMIZE_H */
