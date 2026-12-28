#ifndef LANG_IR_VERIFY_H
#define LANG_IR_VERIFY_H

#include "ir.h"

/* Verify module IR invariants: table/type indices, labels, jump targets,
 * function/builtin arity and signatures, abstract operand stack typing and
 * local initialization. Appends deterministic E0000 issues on failure.
 * Returns 0 when valid, 1 when issues were added. */
int lang_ir_verify_module(const LangIrModule *mod, LangIrIssueList *issues);

#endif /* LANG_IR_VERIFY_H */
