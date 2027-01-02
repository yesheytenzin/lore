#ifndef LANG_FRONTEND_MONO_H
#define LANG_FRONTEND_MONO_H

#include "ast.h"
#include "diag.h"

/* Instantiate every reachable generic function/struct/enum use in a checked
 * module into concrete, mangled items and rewrite references to them.
 * Idempotent: a module that has already been monomorphized creates no new
 * items. Returns 0 on success, 1 on diagnostic (out diag). `out_created` (when
 * non-NULL) receives the number of newly created concrete items. */
int lang_monomorphize_module(LangModule *module, int rewrite_str_ops,
                             size_t *out_created, LangDiag *diag);

/* Deep-clone a trait default method body into `module`'s arena, substituting
 * trait generic parameters and associated-type names with `impl`'s bindings.
 * Used by sema so per-impl type checking does not alias the trait body. */
LangBlock *lang_mono_clone_trait_default_block(LangModule *module,
                                               const LangBlock *b,
                                               const LangItem *trait,
                                               const LangItem *impl);

#endif /* LANG_FRONTEND_MONO_H */
