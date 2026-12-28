#ifndef LANG_FRONTEND_SEMA_H
#define LANG_FRONTEND_SEMA_H

#include "ast.h"
#include "diag.h"

/* Type-check a parsed module in place. Returns 0 on success, 1 when a
 * diagnostic was stored in diag (or in a local diagnostics sink if NULL). */
int lang_check_module(LangModule *module, LangDiag *diag);

#endif /* LANG_FRONTEND_SEMA_H */
