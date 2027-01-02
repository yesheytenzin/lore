#ifndef LANG_FRONTEND_EFFECTS_H
#define LANG_FRONTEND_EFFECTS_H

#include "ast.h"
#include "diag.h"

/* Lower compile-time effect providers in a parsed/merged module before
 * checking or execution. Provider declarations are flattened into ordinary
 * top-level functions and service operation calls in declarations with a
 * matching `provide { Service = Provider }` binding are rewritten to those
 * provider functions. Idempotent; returns 0 on success and 1 on OOM. */
int lang_effects_prepare(LangModule *mod, LangDiag *diag);

#endif /* LANG_FRONTEND_EFFECTS_H */
