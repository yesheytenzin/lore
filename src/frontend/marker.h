#ifndef LANG_FRONTEND_MARKER_H
#define LANG_FRONTEND_MARKER_H

#include "ast.h"

/* Built-in concurrency marker traits checked structurally and through
 * generic marker impls. */
typedef enum LangMarker {
  LANG_MARKER_SEND = 0,
  LANG_MARKER_SHARE = 1
} LangMarker;

typedef struct LangMarkerCallbacks {
  void *ctx;
  /* Return 1 when `t` is a generic parameter in the current owner scope and
   * write whether its declared bounds imply `marker` to `out`. Return 0 when
   * `t` is not a generic parameter. */
  int (*generic_param)(void *ctx, LangType *t, LangMarker marker, int *out);
  /* Resolve a named nominal type to its declaration and type arguments.
   * Returns 1 for a user struct/enum/type declaration, 0 when unresolved. */
  int (*lookup_nominal)(void *ctx, LangType *t, const LangItem **out_item,
                        LangType ***out_args, size_t *out_n_args);
  /* Substitute `item`'s generic parameters with `args` in `t`. */
  LangType *(*subst)(void *ctx, LangType *t, const LangItem *item,
                     LangType **args, size_t n_args);
  /* Return 1 when a validated `unchecked impl` for `marker` applies to `t`
   * (its generic bounds, if any, must be satisfied; `depth` guards cycles). */
  int (*explicit_impl)(void *ctx, LangType *t, LangMarker marker,
                       unsigned depth);
} LangMarkerCallbacks;

const char *lang_marker_name(LangMarker marker);
/* Parse a marker trait name (`Send`/`Share`); returns 1 and sets *out. */
int lang_marker_name_kind(const char *name, LangMarker *out);
/* True when trait `trait_name` is `marker` or has a supertrait chain that
 * reaches `marker`. */
int lang_marker_trait_implies(const LangModule *mod, const char *trait_name,
                              LangMarker marker, unsigned depth);

/* Structural marker check with cycle assumption through active nominal
 * types; fails closed on unknown names, views, function types, raw pointers,
 * trait objects, and unbounded generic parameters. */
int lang_marker_satisfied(const LangMarkerCallbacks *cb, LangType *t,
                          LangMarker marker);

#endif /* LANG_FRONTEND_MARKER_H */
