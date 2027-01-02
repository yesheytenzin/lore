#include "sema.h"
#include "effects.h"
#include "marker.h"
#include "mono.h"
#include "parser.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum SemaSymKind {
  SYM_FN,
  SYM_STRUCT,
  SYM_ENUM,
  SYM_TRAIT,
  SYM_TYPE_ALIAS,
  SYM_CONST,
  SYM_GLOBAL,
  SYM_VAR,
  SYM_GENERIC_PARAM,
  SYM_ASSOC_TYPE,
  SYM_SERVICE,
  SYM_PROVIDER
} SemaSymKind;

typedef struct SemaSymbol {
  const char *name;
  SemaSymKind kind;
  LangSpan span;
  LangItem *item;
  LangType *type;
  unsigned depth;
  LangType *resolved_type;
  int resolving_alias;
} SemaSymbol;

typedef struct Sema {
  LangModule *mod;
  LangDiag *diag;
  LangArena *arena;
  int failed;
  SemaSymbol *syms;
  size_t n_syms;
  size_t cap_syms;
  unsigned scope_depth;
  unsigned loop_depth;
  const char *loop_labels[LANG_MAX_NESTING_DEPTH];
  unsigned n_loop_labels;
  unsigned defer_depth;
  unsigned drop_depth;
  LangType *cur_drop_type;
  LangItem *cur_fn;
  LangItem *cur_impl;
  LangType *cur_return;
  const LangNamePath *cur_needs;
  size_t n_cur_needs;
  unsigned unchecked_depth;
  const LangEffectProvide *cur_provides;
  size_t n_cur_provides;
  const char *cur_path;
  LangType *prims[LANG_TYPE_NAMED];
} Sema;

static LangType *check_expr(Sema *s, LangExpr *e, LangType *expected);
static LangType *sema_check_indirect_call(Sema *s, LangExpr *e,
                                          LangType *ft,
                                          LangType *expected);
static LangItem *sema_find_drop_decl(Sema *s, const LangType *t);
static int sema_type_contains_drop(Sema *s, const LangType *t,
                                   unsigned depth);
static int check_block(Sema *s, LangBlock *blk, int enter_new_scope);
static LangType *sema_resolve_type(Sema *s, LangType *t);
static int sema_type_is_send(Sema *s, LangType *t, unsigned depth);
static int sema_type_is_share(Sema *s, LangType *t, unsigned depth);
static int sema_type_is_chan_elem(Sema *s, LangType *t);
static int sema_type_is_integer_kind(const LangType *t);
static int sema_type_stores_view(const LangType *t);
static LangType *sema_check_concurrency_call(Sema *s, LangExpr *e,
                                             const char *name,
                                             LangType *expected);
static LangType *sema_check_box_call(Sema *s, LangExpr *e, const char *name,
                                     LangType *expected);
static LangType *sema_special_named(Sema *s, const char *name, LangType *arg,
                                    LangSpan span);
static int sema_contract_expr_pure(const LangExpr *e);
static int sema_method_has_self(const LangItem *m);
static LangItem *sema_find_method_named(LangItem *owner, const char *name);
static LangItem *sema_trait_find_method_owner(
    Sema *s, LangItem *trait, LangType **targs, size_t ntargs,
    const char *mname, LangItem **out_method, LangType ***out_args,
    size_t *out_n_args, unsigned depth);

static void sema_fix_span(LangSpan *span) {
  if (span->line == 0) {
    span->line = 1;
    span->column = 1;
    if (span->end_line == 0) {
      span->end_line = 1;
    }
    if (span->end_column == 0) {
      span->end_column = 1;
    }
  }
}

static void sema_error(Sema *s, LangSpan span, const char *code,
                       const char *fmt, ...) {
  if (s->failed) {
    return;
  }
  s->failed = 1;
  sema_fix_span(&span);
  char buf[LANG_DIAG_MAX_MESSAGE];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) {
    buf[0] = '\0';
  } else if ((size_t)n >= sizeof(buf)) {
    buf[sizeof(buf) - 1u] = '\0';
  }
  const char *file = s->cur_path != NULL ? s->cur_path : s->mod->path;
  (void)lang_diag_set(s->diag, code, file, span, "%s", buf);
}

/* If `name` is not declared locally but was exposed by a wildcard import
 * while remaining private in its defining module, report E0371 (private)
 * instead of E0100 (undefined). */
static int sema_private_import_error(Sema *s, const char *name, LangSpan span,
                                     const char *kind) {
  if (s == NULL || s->mod == NULL || name == NULL ||
      s->mod->private_imports == NULL) {
    return 0;
  }
  for (size_t i = 0; i < s->mod->n_private_imports; i++) {
    const LangPrivateImport *p = &s->mod->private_imports[i];
    if (p->name == NULL || strcmp(p->name, name) != 0) {
      continue;
    }
    if (p->src_path != NULL && s->cur_path != NULL &&
        strcmp(p->src_path, s->cur_path) != 0) {
      continue;
    }
    sema_error(s, span, "E0371", "%s '%s' is private in module '%s'", kind,
               name, p->module != NULL ? p->module : "?");
    return 1;
  }
  return 0;
}

static void sema_oom(Sema *s) {
  LangSpan sp;
  memset(&sp, 0, sizeof(sp));
  sp.line = 1;
  sp.column = 1;
  sp.end_line = 1;
  sp.end_column = 1;
  sema_error(s, sp, "E0001", "out of memory");
}

/* Function values are plain 64-bit non-capturing code pointers.  Their
 * signatures accept scalar/str/f64/void values plus owning aggregate values
 * (named structs/enums/tuples, generic type parameters, and fixed arrays),
 * which the IR and native ABIs already represent as one pointer-sized value.
 * Views, trait objects, raw pointers, generated type parameters, Box/linear
 * values, and nested function types remain explicitly unsupported. */
static int sema_fn_value_type_ok_depth(const LangType *t, int allow_void,
                                       unsigned depth) {
  if (t == NULL || depth > 16u) {
    return 0;
  }
  if (t->is_view || t->is_dyn || t->is_linear || t->is_ptr || t->is_box) {
    return 0;
  }
  switch (t->kind) {
    case LANG_TYPE_BOOL:
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
    case LANG_TYPE_F32:
    case LANG_TYPE_F64:
    case LANG_TYPE_STR:
      return 1;
    case LANG_TYPE_NAMED:
      /* Owning named aggregates and generic type parameters lower to an
       * opaque pointer-sized value.  Tuple types are also LANG_TYPE_NAMED. */
      return 1;
    case LANG_TYPE_ARRAY:
      return t->elem != NULL && t->array_len >= 0 &&
             sema_fn_value_type_ok_depth(t->elem, 0, depth + 1u);
    case LANG_TYPE_FN:
      if (t->n_param_types > LANG_FN_VALUE_MAX_PARAMS) {
        return 0;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        if (!sema_fn_value_type_ok_depth(t->param_types[i], 0, depth + 1u)) {
          return 0;
        }
      }
      if (t->return_type == NULL) {
        return 1;
      }
      return sema_fn_value_type_ok_depth(t->return_type, 0, depth + 1u);
    case LANG_TYPE_VOID:
      return allow_void;
    default:
      return 0;
  }
}

static int sema_fn_value_type_ok(const LangType *t, int allow_void) {
  return sema_fn_value_type_ok_depth(t, allow_void, 0u);
}

static int sema_validate_fn_value_sig(Sema *s, const LangType *t,
                                      LangSpan span, const char *owner) {
  if (t->n_param_types > LANG_FN_VALUE_MAX_PARAMS) {
    sema_error(s, span, "E0200",
               "function type%s%s has %zu parameters; at most %u are "
               "supported",
               owner != NULL ? " for '" : "", owner != NULL ? owner : "",
               t->n_param_types, (unsigned)LANG_FN_VALUE_MAX_PARAMS);
    return 0;
  }
  for (size_t i = 0; i < t->n_param_types; i++) {
    const LangType *pt = t->param_types[i];
    if (!sema_fn_value_type_ok(pt, 0)) {
      char tb[128];
      lang_type_format(pt, tb, sizeof(tb));
      sema_error(s, span, "E0200",
                 "unsupported function value parameter type '%s'; only "
                 "scalars, str, and owning aggregate values are supported",
                 tb);
      return 0;
    }
  }
  if (t->return_type != NULL && t->return_type->kind != LANG_TYPE_VOID &&
      !sema_fn_value_type_ok(t->return_type, 0)) {
    char tb[128];
    lang_type_format(t->return_type, tb, sizeof(tb));
    sema_error(s, span, "E0200",
               "unsupported function value return type '%s'; only scalars, "
               "str, owning aggregate values, and void returns are supported",
               tb);
    return 0;
  }
  return 1;
}

static void *sema_alloc(Sema *s, size_t size) {
  if (s->failed) {
    return NULL;
  }
  void *ptr = lang_arena_alloc(s->arena, size);
  if (ptr == NULL) {
    sema_oom(s);
  }
  return ptr;
}

static LangType *sema_prim(Sema *s, LangTypeKind kind) {
  if (kind < LANG_TYPE_NAMED) {
    if (s->prims[kind] == NULL) {
      LangType *t = (LangType *)lang_arena_alloc(s->arena, sizeof(LangType));
      if (t == NULL) {
        sema_oom(s);
        return NULL;
      }
      t->kind = kind;
      t->array_len = -1;
      s->prims[kind] = t;
    }
    return s->prims[kind];
  }
  return NULL;
}

static void format_path_lang(const LangNamePath *p, char *buf, size_t cap) {
  if (cap == 0) {
    return;
  }
  buf[0] = '\0';
  size_t used = 0;
  for (size_t i = 0; i < p->count && used + 1u < cap; i++) {
    const char *part = p->parts[i] != NULL ? p->parts[i] : "?";
    int n = snprintf(buf + used, cap - used, "%s%s", i == 0 ? "" : "::",
                     part);
    if (n > 0) {
      size_t add = (size_t)n;
      used = used + add < cap ? used + add : cap - 1u;
    }
  }
}

static int sema_path_effect_equal(const LangNamePath *a,
                                    const LangNamePath *b) {
  if (a == NULL || b == NULL || a->count != b->count) {
    return 0;
  }
  for (size_t i = 0; i < a->count; i++) {
    const char *pa = a->parts != NULL ? a->parts[i] : NULL;
    const char *pb = b->parts != NULL ? b->parts[i] : NULL;
    if (pa == NULL || pb == NULL || strcmp(pa, pb) != 0) {
      return 0;
    }
  }
  return 1;
}

static int sema_effect_available(const Sema *s, const LangNamePath *need) {
  for (size_t i = 0; i < s->n_cur_needs; i++) {
    if (sema_path_effect_equal(&s->cur_needs[i], need)) {
      return 1;
    }
  }
  for (size_t i = 0; i < s->n_cur_provides; i++) {
    if (sema_path_effect_equal(&s->cur_provides[i].service, need)) {
      return 1;
    }
  }
  return 0;
}

static int sema_effect_name_available(const Sema *s, const char *name) {
  if (name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < s->n_cur_needs; i++) {
    const LangNamePath *p = &s->cur_needs[i];
    if (p->count == 1u && p->parts != NULL && p->parts[0] != NULL &&
        strcmp(p->parts[0], name) == 0) {
      return 1;
    }
  }
  for (size_t i = 0; i < s->n_cur_provides; i++) {
    const LangNamePath *p = &s->cur_provides[i].service;
    if (p->count == 1u && p->parts != NULL && p->parts[0] != NULL &&
        strcmp(p->parts[0], name) == 0) {
      return 1;
    }
  }
  return 0;
}

static LangItem *sema_find_effect_item(Sema *s, LangItemKind kind,
                                       const char *name) {
  if (s == NULL || s->mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it != NULL && it->kind == kind && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

/* Resolve an effect path to a declared service item. Loader module
 * resolution collapses imported service paths to a single mangled name. */
static LangItem *sema_resolve_service_path(Sema *s, const LangNamePath *path) {
  if (path == NULL || path->parts == NULL || path->count != 1u ||
      path->parts[0] == NULL) {
    return NULL;
  }
  return sema_find_effect_item(s, LANG_ITEM_SERVICE, path->parts[0]);
}

static LangItem *sema_resolve_provider_path(Sema *s,
                                            const LangNamePath *path) {
  if (path == NULL || path->parts == NULL || path->count != 1u ||
      path->parts[0] == NULL) {
    return NULL;
  }
  return sema_find_effect_item(s, LANG_ITEM_PROVIDER, path->parts[0]);
}

static void sema_format_path_buf(const LangNamePath *p, char *buf,
                                 size_t cap) {
  if (buf == NULL || cap == 0) {
    return;
  }
  format_path_lang(p, buf, cap);
}

static const LangEffectProvide *sema_find_provider_binding(
    Sema *s, const char *service_name, const LangItem **out_provider) {
  const LangEffectProvide *found = NULL;
  const LangItem *prov = NULL;
  for (size_t i = 0; i < s->n_cur_provides; i++) {
    const LangEffectProvide *pv = &s->cur_provides[i];
    if (pv->service.count != 1u || pv->service.parts == NULL ||
        pv->service.parts[0] == NULL || service_name == NULL ||
        strcmp(pv->service.parts[0], service_name) != 0) {
      continue;
    }
    found = pv;
    if (pv->has_provider && pv->provider.count == 1u &&
        pv->provider.parts != NULL && pv->provider.parts[0] != NULL) {
      prov = sema_find_effect_item(s, LANG_ITEM_PROVIDER,
                                   pv->provider.parts[0]);
    }
    break;
  }
  if (out_provider != NULL) {
    *out_provider = prov;
  }
  return found;
}

static void sema_check_call_effects(Sema *s, const LangItem *fn_item,
                                    LangSpan span) {
  if (s == NULL || fn_item == NULL || fn_item->kind != LANG_ITEM_FN) {
    return;
  }
  for (size_t i = 0; i < fn_item->as.fn.n_needs; i++) {
    const LangNamePath *need = &fn_item->as.fn.needs[i];
    if (sema_effect_available(s, need)) {
      continue;
    }
    char eff[160];
    format_path_lang(need, eff, sizeof(eff));
    const char *caller =
        s->cur_fn != NULL && s->cur_fn->name != NULL ? s->cur_fn->name
                                                     : "<top-level>";
    const char *callee =
        fn_item->name != NULL ? fn_item->name : "<anonymous>";
    sema_error(s, span, "E0370",
               "call to '%s' requires effect '%s' not declared in 'needs' or "
               "'provide' of '%s'",
               callee, eff, caller);
    return;
  }
}

static int sym_is_value(SemaSymKind kind) {
  return kind == SYM_FN || kind == SYM_CONST || kind == SYM_GLOBAL ||
         kind == SYM_VAR;
}

static int sym_is_type(SemaSymKind kind) {
  return kind == SYM_STRUCT || kind == SYM_ENUM || kind == SYM_TYPE_ALIAS ||
         kind == SYM_GENERIC_PARAM || kind == SYM_ASSOC_TYPE;
}

static int sym_is_effect(SemaSymKind kind) {
  return kind == SYM_SERVICE || kind == SYM_PROVIDER;
}

static int sema_push_symbol(Sema *s, const char *name, SemaSymKind kind,
                            LangSpan span, LangItem *item, LangType *type) {
  if (s->failed) {
    return 0;
  }
  unsigned depth = s->scope_depth;
  for (size_t i = s->n_syms; i > 0; i--) {
    SemaSymbol *ex = &s->syms[i - 1u];
    if (ex->depth != depth) {
      continue;
    }
    if (strcmp(ex->name, name) == 0) {
      int same_ns = (sym_is_type(ex->kind) && sym_is_type(kind)) ||
                    (sym_is_value(ex->kind) && sym_is_value(kind)) ||
                    (sym_is_effect(ex->kind) && sym_is_effect(kind));
      if (depth == 0u || same_ns) {
        sema_error(s, span, "E0100", "duplicate declaration of '%s'", name);
        return 0;
      }
    }
  }
  if (s->n_syms == s->cap_syms) {
    size_t nc = s->cap_syms == 0 ? 64 : s->cap_syms * 2u;
    if (nc > SIZE_MAX / sizeof(SemaSymbol)) {
      sema_oom(s);
      return 0;
    }
    SemaSymbol *grown =
        (SemaSymbol *)realloc(s->syms, nc * sizeof(SemaSymbol));
    if (grown == NULL) {
      sema_oom(s);
      return 0;
    }
    s->syms = grown;
    s->cap_syms = nc;
  }
  SemaSymbol *sym = &s->syms[s->n_syms++];
  memset(sym, 0, sizeof(*sym));
  sym->name = name;
  sym->kind = kind;
  sym->span = span;
  sym->item = item;
  sym->type = type;
  sym->depth = depth;
  return 1;
}

static void sema_enter_scope(Sema *s) { s->scope_depth++; }

static void sema_leave_scope(Sema *s) {
  if (s->scope_depth == 0) {
    return;
  }
  while (s->n_syms > 0 && s->syms[s->n_syms - 1u].depth >= s->scope_depth) {
    s->n_syms--;
  }
  s->scope_depth--;
}

static SemaSymbol *find_value_symbol(Sema *s, const char *name) {
  for (size_t i = s->n_syms; i > 0; i--) {
    SemaSymbol *sym = &s->syms[i - 1u];
    if (!sym_is_value(sym->kind)) {
      continue;
    }
    if (strcmp(sym->name, name) == 0) {
      return sym;
    }
  }
  return NULL;
}

static SemaSymbol *find_type_symbol(Sema *s, const char *name) {
  for (size_t i = s->n_syms; i > 0; i--) {
    SemaSymbol *sym = &s->syms[i - 1u];
    if (!sym_is_type(sym->kind)) {
      continue;
    }
    if (strcmp(sym->name, name) == 0) {
      return sym;
    }
  }
  return NULL;
}

static const char *sema_named_last_part(const LangType *t) {
  if (t == NULL || t->kind != LANG_TYPE_NAMED || t->path.count == 0 ||
      t->path.parts == NULL) {
    return NULL;
  }
  return t->path.parts[t->path.count - 1u];
}

/* Resolve the nominal declaration named by `t` (struct/enum/type alias),
 * checking lexical type symbols first and then module items so imported
 * declarations rewritten by the loader resolve consistently. */
static LangItem *sema_lookup_nominal_item(Sema *s, const LangType *t) {
  const char *name = sema_named_last_part(t);
  if (s == NULL || s->mod == NULL || name == NULL) {
    return NULL;
  }
  SemaSymbol *sym = find_type_symbol(s, name);
  if (sym != NULL && sym->item != NULL &&
      (sym->item->kind == LANG_ITEM_STRUCT ||
       sym->item->kind == LANG_ITEM_ENUM ||
       sym->item->kind == LANG_ITEM_TYPE)) {
    return sym->item;
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it != NULL && it->name != NULL && strcmp(it->name, name) == 0 &&
        (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
         it->kind == LANG_ITEM_TYPE)) {
      return it;
    }
  }
  return NULL;
}

static int sema_named_type_has_derive_eq(Sema *s, const LangType *t,
                                         unsigned depth) {
  if (s == NULL || t == NULL || depth > 64u ||
      t->kind != LANG_TYPE_NAMED || t->is_ptr || t->is_box || t->is_view ||
      t->is_dyn || lang_tuple_type_arity(t) > 0) {
    return 0;
  }
  LangItem *it = sema_lookup_nominal_item(s, t);
  if (it == NULL) {
    return 0;
  }
  if (it->kind == LANG_ITEM_TYPE) {
    if (it->as.type_decl.type == NULL) {
      return 0;
    }
    return sema_named_type_has_derive_eq(s, it->as.type_decl.type,
                                         depth + 1u);
  }
  return (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM) &&
         it->derive_eq;
}

static LangType *sema_copy_type(Sema *s, const LangType *src) {
  LangType *t = (LangType *)sema_alloc(s, sizeof(LangType));
  if (t == NULL) {
    return NULL;
  }
  *t = *src;
  return t;
}

static int sema_path_equal(const LangNamePath *a, const LangNamePath *b) {
  if (a->count != b->count) {
    return 0;
  }
  for (size_t i = 0; i < a->count; i++) {
    const char *pa = a->parts[i] != NULL ? a->parts[i] : "";
    const char *pb = b->parts[i] != NULL ? b->parts[i] : "";
    if (strcmp(pa, pb) != 0) {
      return 0;
    }
  }
  return 1;
}

/* Built-in marker/std traits whose names are always valid in bounds even
 * when no explicit trait declaration is present in the module. */
static int sema_builtin_trait_name(const char *name) {
  if (name == NULL) {
    return 0;
  }
  static const char *const names[] = {
      "Copy", "Send", "Share", "Eq", "Ord", "From", "Display", "Debug",
      "Read", "Write"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (strcmp(name, names[i]) == 0) {
      return 1;
    }
  }
  return 0;
}

static LangItem *sema_find_trait_item(Sema *s, const char *name) {
  if (s == NULL || s->mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_TRAIT && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static int sema_trait_declares_assoc(Sema *s, LangItem *trait,
                                     const char *assoc);

static const char *sema_bound_trait_name(const LangBound *b) {
  if (b == NULL || b->path.count == 0 || b->path.parts == NULL) {
    return NULL;
  }
  return b->path.parts[b->path.count - 1u];
}

/* Type equality. Views are accepted as their underlying type in this minimal
 * checker (the ownership/origin phase refines them later). */
static int sema_type_equal_depth(const LangType *a, const LangType *b,
                                 unsigned depth) {
  if (a == NULL || b == NULL) {
    return a == b;
  }
  if (depth > 64u) {
    return 0;
  }
  if (a->kind != b->kind || a->is_view != b->is_view ||
      (a->is_view && a->view_mut != b->view_mut) ||
      a->is_dyn != b->is_dyn) {
    return 0;
  }
  switch (a->kind) {
    case LANG_TYPE_VOID:
    case LANG_TYPE_BOOL:
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
    case LANG_TYPE_F32:
    case LANG_TYPE_F64:
    case LANG_TYPE_STR:
    case LANG_TYPE_ERROR:
      return 1;
    case LANG_TYPE_NAMED: {
      if (sema_path_equal(&a->path, &b->path)) {
        if (a->n_generic_args != b->n_generic_args) {
          return 0;
        }
        for (size_t i = 0; i < a->n_generic_args; i++) {
          if (!sema_type_equal_depth(a->generic_args[i], b->generic_args[i],
                                     depth + 1u)) {
            return 0;
          }
        }
        if (a->n_assoc_bindings != b->n_assoc_bindings) {
          return 0;
        }
        for (size_t i = 0; i < a->n_assoc_bindings; i++) {
          const char *an = a->assoc_bindings[i].name;
          int matched = 0;
          for (size_t j = 0; j < b->n_assoc_bindings; j++) {
            if (an != NULL && b->assoc_bindings[j].name != NULL &&
                strcmp(an, b->assoc_bindings[j].name) == 0 &&
                sema_type_equal_depth(a->assoc_bindings[i].type,
                                      b->assoc_bindings[j].type,
                                      depth + 1u)) {
              matched = 1;
              break;
            }
          }
          if (!matched) {
            return 0;
          }
        }
        if ((a->dyn_proj_assoc == NULL) != (b->dyn_proj_assoc == NULL)) {
          return 0;
        }
        if (a->dyn_proj_assoc != NULL &&
            strcmp(a->dyn_proj_assoc, b->dyn_proj_assoc) != 0) {
          return 0;
        }
        return 1;
      }
      const LangType *mono = a->mono_template != NULL
                                 ? a
                                 : (b->mono_template != NULL ? b : NULL);
      if (mono == NULL) {
        return 0;
      }
      const LangType *plain = mono == a ? b : a;
      if (plain->mono_template == NULL) {
        const char *pn = plain->path.count > 0 && plain->path.parts != NULL
                             ? plain->path.parts[plain->path.count - 1u]
                             : NULL;
        if (pn == NULL || strcmp(mono->mono_template, pn) != 0 ||
            mono->n_mono_args != plain->n_generic_args) {
          return 0;
        }
        for (size_t i = 0; i < mono->n_mono_args; i++) {
          if (!sema_type_equal_depth(mono->mono_args[i],
                                     plain->generic_args[i], depth + 1u)) {
            return 0;
          }
        }
        return mono->n_assoc_bindings == plain->n_assoc_bindings &&
               mono->n_assoc_bindings == 0;
      }
      if (a->mono_template == NULL || b->mono_template == NULL ||
          strcmp(a->mono_template, b->mono_template) != 0 ||
          a->n_mono_args != b->n_mono_args) {
        return 0;
      }
      for (size_t i = 0; i < a->n_mono_args; i++) {
        if (!sema_type_equal_depth(a->mono_args[i], b->mono_args[i],
                                   depth + 1u)) {
          return 0;
        }
      }
      return a->n_assoc_bindings == b->n_assoc_bindings &&
             a->n_assoc_bindings == 0;
    }
    case LANG_TYPE_ARRAY:
      /* `view [T]` is an unsized slice view that matches any sized view of
       * the same element type (arrays and slices are bounds-checked at use). */
      if (a->array_len != b->array_len) {
        if (!(a->is_view && b->is_view &&
              (a->array_len < 0 || b->array_len < 0))) {
          return 0;
        }
      }
      return sema_type_equal_depth(a->elem, b->elem, depth + 1u);
    case LANG_TYPE_FN: {
      if (a->n_param_types != b->n_param_types) {
        return 0;
      }
      for (size_t i = 0; i < a->n_param_types; i++) {
        if (!sema_type_equal_depth(a->param_types[i], b->param_types[i], depth + 1u)) {
          return 0;
        }
      }
      if (a->return_type == NULL || b->return_type == NULL) {
        return a->return_type == b->return_type;
      }
      return sema_type_equal_depth(a->return_type, b->return_type, depth + 1u);
    }
  }
  return 0;
}

static int sema_type_equal(const LangType *a, const LangType *b) {
  return sema_type_equal_depth(a, b, 0);
}


static LangType *sema_make_named(Sema *s, const char *name, LangSpan span) {
  LangType *t = (LangType *)sema_alloc(s, sizeof(LangType));
  if (t == NULL) {
    return NULL;
  }
  const char **parts = (const char **)sema_alloc(s, sizeof(const char *));
  if (parts == NULL) {
    return NULL;
  }
  parts[0] = name;
  t->kind = LANG_TYPE_NAMED;
  t->span = span;
  t->path.parts = parts;
  t->path.count = 1;
  t->path.span = span;
  t->array_len = -1;
  return t;
}

static LangType *sema_resolve_alias_symbol(Sema *s, SemaSymbol *sym) {
  if (sym->resolved_type != NULL) {
    return sym->resolved_type;
  }
  if (sym->resolving_alias) {
    sema_error(s, sym->span, "E0200", "cyclic type alias '%s'", sym->name);
    return NULL;
  }
  if (sym->item == NULL || sym->item->kind != LANG_ITEM_TYPE) {
    sema_error(s, sym->span, "E0100", "undefined type '%s'", sym->name);
    return NULL;
  }
  sym->resolving_alias = 1;
  LangType *res = sema_resolve_type(s, sym->item->as.type_decl.type);
  sym->resolving_alias = 0;
  if (res == NULL) {
    return NULL;
  }
  sym->resolved_type = res;
  return res;
}

static int sema_user_declares_box(Sema *s) {
  if (s == NULL || s->mod == NULL) {
    return 0;
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it != NULL && it->name != NULL && strcmp(it->name, "Box") == 0 &&
        (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
         it->kind == LANG_ITEM_TYPE)) {
      return 1;
    }
  }
  return 0;
}

static int sema_trait_check_dyn_safe(Sema *s, LangItem *trait, const char *root_tn,
                                     const LangType *dyn_t, unsigned depth) {
  if (trait == NULL || depth > 32u) {
    return 1;
  }
  for (size_t m = 0; m < trait->as.methods.n_methods; m++) {
    LangItem *tm = trait->as.methods.methods[m];
    if (tm != NULL && tm->kind == LANG_ITEM_FN && tm->n_generics > 0) {
      sema_error(s, dyn_t->span, "E0200",
                 "trait object '%s' cannot use generic method '%s'",
                 root_tn != NULL ? root_tn : "?",
                 tm->name != NULL ? tm->name : "?");
      return 0;
    }
  }
  for (size_t a = 0; a < trait->as.methods.n_assoc; a++) {
    const char *an = trait->as.methods.assoc[a].name;
    if (an == NULL) {
      continue;
    }
    int bound = 0;
    for (size_t j = 0; j < dyn_t->n_assoc_bindings; j++) {
      if (dyn_t->assoc_bindings[j].name != NULL &&
          strcmp(dyn_t->assoc_bindings[j].name, an) == 0 &&
          dyn_t->assoc_bindings[j].type != NULL) {
        bound = 1;
        break;
      }
    }
    if (!bound) {
      sema_error(s, dyn_t->span, "E0200",
                 "trait object '%s' requires associated type binding '%s'",
                 root_tn != NULL ? root_tn : "?", an);
      return 0;
    }
  }
  for (size_t sb = 0; sb < trait->n_supertraits; sb++) {
    const char *sn = trait->supertraits[sb].path.count > 0 &&
                             trait->supertraits[sb].path.parts != NULL
                         ? trait->supertraits[sb]
                               .path.parts[trait->supertraits[sb].path.count - 1u]
                         : NULL;
    LangItem *sup = sema_find_trait_item(s, sn);
    if (sup != NULL &&
        !sema_trait_check_dyn_safe(s, sup, root_tn, dyn_t, depth + 1u)) {
      return 0;
    }
  }
  return 1;
}

static LangType *sema_resolve_type(Sema *s, LangType *t) {
  if (s->failed || t == NULL) {
    return NULL;
  }
  switch (t->kind) {
    case LANG_TYPE_VOID:
    case LANG_TYPE_BOOL:
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
    case LANG_TYPE_F32:
    case LANG_TYPE_F64:
    case LANG_TYPE_STR:
    case LANG_TYPE_ERROR:
      return t;
    case LANG_TYPE_NAMED: {
      if (t->path.count == 0 || t->path.parts == NULL) {
        sema_error(s, t->span, "E0100", "undefined type");
        return NULL;
      }
      if (t->path.count == 1 && t->path.parts[0] != NULL &&
          lang_tuple_template_arity(t->path.parts[0]) > 0) {
        int arity = lang_tuple_template_arity(t->path.parts[0]);
        if (t->n_generic_args != (size_t)arity ||
            t->generic_args == NULL) {
          sema_error(s, t->span, "E0201",
                     "tuple type expects %d element type(s), got %zu",
                     arity, t->n_generic_args);
          return NULL;
        }
        for (size_t i = 0; i < t->n_generic_args; i++) {
          LangType *el = sema_resolve_type(s, t->generic_args[i]);
          if (el == NULL) {
            return NULL;
          }
          if (el->kind == LANG_TYPE_VOID) {
            sema_error(s, t->span, "E0200",
                       "tuple element cannot have type void");
            return NULL;
          }
          if (sema_type_stores_view(el)) {
            sema_error(s, t->span, "E0200",
                       "tuple element type cannot be a view type");
            return NULL;
          }
          t->generic_args[i] = el;
        }
        return t;
      }
      if (t->is_dyn) {
        const char *tn = t->path.parts[t->path.count - 1u];
        LangItem *trait = sema_find_trait_item(s, tn);
        if (trait == NULL) {
          sema_error(s, t->span, "E0100",
                     "undefined trait '%s' in trait object",
                     tn != NULL ? tn : "?");
          return NULL;
        }
        if (t->n_generic_args != trait->n_generics) {
          sema_error(s, t->span, "E0201",
                     "trait object '%s' expects %zu type argument(s), got %zu",
                     tn != NULL ? tn : "?", trait->n_generics,
                     t->n_generic_args);
          return NULL;
        }
        for (size_t i = 0; i < t->n_generic_args; i++) {
          LangType *ga = sema_resolve_type(s, t->generic_args[i]);
          if (ga == NULL) {
            return NULL;
          }
          t->generic_args[i] = ga;
        }
        for (size_t i = 0; i < t->n_assoc_bindings; i++) {
          const char *an = t->assoc_bindings[i].name;
          for (size_t prev = 0; prev < i; prev++) {
            if (an != NULL && t->assoc_bindings[prev].name != NULL &&
                strcmp(an, t->assoc_bindings[prev].name) == 0) {
              sema_error(s, t->assoc_bindings[i].span, "E0100",
                         "duplicate associated type binding '%s' in trait "
                         "object '%s'",
                         an, tn != NULL ? tn : "?");
              return NULL;
            }
          }
          if (!sema_trait_declares_assoc(s, trait, an)) {
            sema_error(s, t->assoc_bindings[i].span, "E0200",
                       "trait '%s' has no associated type '%s'",
                       tn != NULL ? tn : "?", an != NULL ? an : "?");
            return NULL;
          }
          LangType *at = sema_resolve_type(s, t->assoc_bindings[i].type);
          if (at == NULL) {
            return NULL;
          }
          t->assoc_bindings[i].type = at;
        }
        if (!sema_trait_check_dyn_safe(s, trait, tn, t, 0)) {
          return NULL;
        }
        if (t->dyn_proj_assoc != NULL) {
          for (size_t i = 0; i < t->n_assoc_bindings; i++) {
            if (t->assoc_bindings[i].name != NULL &&
                strcmp(t->assoc_bindings[i].name, t->dyn_proj_assoc) == 0) {
              return t->assoc_bindings[i].type;
            }
          }
          sema_error(s, t->span, "E0100",
                     "trait object '%s' has no associated type '%s'",
                     tn != NULL ? tn : "?", t->dyn_proj_assoc);
          return NULL;
        }
        return t;
      }
      if (t->path.count == 2 && t->path.parts != NULL &&
          t->path.parts[0] != NULL && t->path.parts[1] != NULL) {
        SemaSymbol *asym = find_type_symbol(s, t->path.parts[0]);
        if (asym != NULL && asym->kind == SYM_TYPE_ALIAS) {
          LangType *resolved = sema_resolve_alias_symbol(s, asym);
          if (resolved != NULL && resolved->is_dyn) {
            for (size_t i = 0; i < resolved->n_assoc_bindings; i++) {
              if (resolved->assoc_bindings[i].name != NULL &&
                  strcmp(resolved->assoc_bindings[i].name,
                         t->path.parts[1]) == 0 &&
                  resolved->assoc_bindings[i].type != NULL) {
                return resolved->assoc_bindings[i].type;
              }
            }
            sema_error(s, t->span, "E0100",
                       "trait object alias '%s' has no associated type '%s'",
                       t->path.parts[0], t->path.parts[1]);
            return NULL;
          }
        }
      }
      if (t->path.count == 2 && t->path.parts != NULL &&
          t->path.parts[0] != NULL && t->path.parts[1] != NULL) {
        SemaSymbol *gsym = find_type_symbol(s, t->path.parts[0]);
        if (gsym != NULL && gsym->kind == SYM_GENERIC_PARAM &&
            gsym->item != NULL) {
          if (t->n_generic_args != 0) {
            sema_error(s, t->span, "E0201",
                       "associated type projection '%s::%s' takes no type "
                       "arguments", t->path.parts[0], t->path.parts[1]);
            return NULL;
          }
          LangItem *owner = gsym->item;
          int found = 0;
          int saw_trait = 0;
          for (size_t g = 0; g < owner->n_generics; g++) {
            if (owner->generics[g].name == NULL ||
                strcmp(owner->generics[g].name, t->path.parts[0]) != 0) {
              continue;
            }
            for (size_t b = 0; b < owner->generics[g].n_bounds; b++) {
              LangBound *bound = &owner->generics[g].bounds[b];
              const char *tn = sema_bound_trait_name(bound);
              LangItem *trait = sema_find_trait_item(s, tn);
              if (trait == NULL) {
                continue;
              }
              saw_trait = 1;
              if (sema_trait_declares_assoc(s, trait, t->path.parts[1])) {
                found = 1;
                break;
              }
            }
            break;
          }
          if (found) {
            return t;
          }
          if (saw_trait) {
            sema_error(s, t->span, "E0100",
                       "trait bound on '%s' has no associated type '%s'",
                       t->path.parts[0], t->path.parts[1]);
          } else {
            sema_error(s, t->span, "E0200",
                       "generic parameter '%s' has no trait bound providing "
                       "associated type '%s'",
                       t->path.parts[0], t->path.parts[1]);
          }
          return NULL;
        }
      }
      if (t->path.count == 1 && t->path.parts[0] != NULL) {
        LangTypeKind bk;
        if (lang_builtin_type_kind(t->path.parts[0], &bk)) {
          if (t->n_generic_args != 0) {
            sema_error(s, t->span, "E0201",
                       "type '%s' takes no type arguments",
                       t->path.parts[0]);
            return NULL;
          }
          t->kind = bk;
          t->path.count = 0;
          t->path.parts = NULL;
          return t;
        }
        if (strcmp(t->path.parts[0], "Timer") == 0) {
          if (t->n_generic_args != 0) {
            sema_error(s, t->span, "E0201",
                       "type 'Timer' takes no type arguments");
            return NULL;
          }
          return t;
        }
        if (strcmp(t->path.parts[0], "ptr") == 0) {
          if (t->n_generic_args != 1) {
            sema_error(s, t->span, "E0201",
                       "type 'ptr' expects exactly 1 type argument");
            return NULL;
          }
          LangType *arg = sema_resolve_type(s, t->generic_args[0]);
          if (arg == NULL) {
            return NULL;
          }
          if (arg->kind == LANG_TYPE_VOID) {
            sema_error(s, t->span, "E0200",
                       "ptr[void] is not a valid pointer type");
            return NULL;
          }
          if (arg->is_view) {
            sema_error(s, t->span, "E0200",
                       "ptr of a view type is not allowed");
            return NULL;
          }
          t->generic_args[0] = arg;
          t->is_ptr = 1;
          return t;
        }
        if (strcmp(t->path.parts[0], "Box") == 0 &&
            !sema_user_declares_box(s)) {
          if (t->n_generic_args != 1) {
            sema_error(s, t->span, "E0201",
                       "type 'Box' expects exactly 1 type argument");
            return NULL;
          }
          LangType *arg = sema_resolve_type(s, t->generic_args[0]);
          if (arg == NULL) {
            return NULL;
          }
          if (arg->kind == LANG_TYPE_VOID) {
            sema_error(s, t->span, "E0200",
                       "Box[void] is not a valid boxed type");
            return NULL;
          }
          if (arg->is_view) {
            sema_error(s, t->span, "E0200",
                       "Box of a view type is not allowed");
            return NULL;
          }
          t->generic_args[0] = arg;
          t->is_box = 1;
          return t;
        }
        LangBuiltinGeneric bg = lang_builtin_generic_kind(t->path.parts[0]);
        if (bg != LANG_BG_NONE) {
          if (t->n_generic_args != 1) {
            sema_error(s, t->span, "E0201",
                       "type '%s' expects exactly 1 type argument",
                       t->path.parts[0]);
            return NULL;
          }
          LangType *arg = sema_resolve_type(s, t->generic_args[0]);
          if (arg == NULL) {
            return NULL;
          }
          t->generic_args[0] = arg;
          if (!sema_type_is_send(s, arg, 0)) {
            char ab[128];
            lang_type_format(arg, ab, sizeof(ab));
            sema_error(s, t->span, "E0200",
                       "type '%s' does not satisfy Send required by '%s[T]'",
                       ab, t->path.parts[0]);
            return NULL;
          }
          if ((bg == LANG_BG_RWLOCK || bg == LANG_BG_ATOMIC) &&
              !sema_type_is_share(s, arg, 0)) {
            char ab[128];
            lang_type_format(arg, ab, sizeof(ab));
            sema_error(s, t->span, "E0200",
                       "type '%s' does not satisfy Share required by '%s[T]'",
                       ab, t->path.parts[0]);
            return NULL;
          }
          if ((bg == LANG_BG_MUTEX_GUARD || bg == LANG_BG_RWLOCK_GUARD) &&
              !(sema_type_is_integer_kind(arg) ||
                arg->kind == LANG_TYPE_BOOL)) {
            char ab[128];
            lang_type_format(arg, ab, sizeof(ab));
            sema_error(s, t->span, "E0200",
                       "unsupported %s payload type '%s'; only integer and "
                       "bool scalar payloads are supported",
                       bg == LANG_BG_MUTEX_GUARD ? "MutexGuard"
                                                 : "RwLockGuard",
                       ab);
            return NULL;
          }
          if (bg == LANG_BG_CHAN && !sema_type_is_chan_elem(s, arg)) {
            char ab[128];
            lang_type_format(arg, ab, sizeof(ab));
            sema_error(s, t->span, "E0200",
                       "channel element type '%s' must satisfy Send and be "
                       "non-void", ab);
            return NULL;
          }
          return t;
        }
      }
      if (t->path.count != 1) {
        char pbuf[160];
        format_path_lang(&t->path, pbuf, sizeof(pbuf));
        sema_error(s, t->span, "E0100", "undefined type '%s'", pbuf);
        return NULL;
      }
      SemaSymbol *sym = find_type_symbol(s, t->path.parts[0]);
      if (sym == NULL) {
        if (!sema_private_import_error(s, t->path.parts[0], t->span, "type")) {
          sema_error(s, t->span, "E0100", "undefined type '%s'",
                     t->path.parts[0]);
        }
        return NULL;
      }
      if (sym->kind == SYM_GENERIC_PARAM) {
        if (t->n_generic_args != 0) {
          sema_error(s, t->span, "E0201",
                     "type parameter '%s' takes no type arguments",
                     sym->name);
          return NULL;
        }
        return t;
      }
      if (sym->kind == SYM_ASSOC_TYPE) {
        if (t->n_generic_args != 0) {
          sema_error(s, t->span, "E0201",
                     "associated type '%s' takes no type arguments",
                     sym->name);
          return NULL;
        }
        if (sym->type != NULL) {
          return sym->type;
        }
        return t;
      }
      if (sym->kind == SYM_TYPE_ALIAS) {
        return sema_resolve_alias_symbol(s, sym);
      }
      size_t expected =
          sym->item != NULL ? sym->item->n_generics : (size_t)0;
      if (t->n_generic_args != expected) {
        sema_error(s, t->span, "E0201",
                   "type '%s' expects %zu type argument(s), got %zu",
                   sym->name, expected, t->n_generic_args);
        return NULL;
      }
      for (size_t i = 0; i < t->n_generic_args; i++) {
        LangType *arg = sema_resolve_type(s, t->generic_args[i]);
        if (arg == NULL) {
          return NULL;
        }
        t->generic_args[i] = arg;
      }
      return t;
    }
    case LANG_TYPE_ARRAY: {
      LangType *elem = sema_resolve_type(s, t->elem);
      if (elem == NULL) {
        return NULL;
      }
      if (t->array_len < -1) {
        sema_error(s, t->span, "E0200", "invalid array length");
        return NULL;
      }
      if (t->array_len < 0 && !t->is_view) {
        /* `T[]` is accepted as a synonym for the read-only slice view
         * `view [T]` (spec §04.7); there is no owning unsized array value. */
        t->is_view = 1;
        t->view_mut = 0;
      }
      if (elem->kind == LANG_TYPE_VOID) {
        sema_error(s, t->span, "E0200", "array of void is not valid");
        return NULL;
      }
      t->elem = elem;
      return t;
    }
    case LANG_TYPE_FN: {
      if (t->is_view || t->view_mut) {
        sema_error(s, t->span, "E0200",
                   "view function types are not supported");
        return NULL;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        LangType *pt = sema_resolve_type(s, t->param_types[i]);
        if (pt == NULL) {
          return NULL;
        }
        t->param_types[i] = pt;
      }
      if (t->return_type != NULL) {
        LangType *rt = sema_resolve_type(s, t->return_type);
        if (rt == NULL) {
          return NULL;
        }
        if (rt->kind == LANG_TYPE_VOID) {
          t->return_type = NULL;
        } else {
          t->return_type = rt;
        }
      }
      if (!sema_validate_fn_value_sig(s, t, t->span, NULL)) {
        return NULL;
      }
      return t;
    }
  }
  return t;
}

static LangTypeKind suffix_type_kind(LangIntSuffix suffix) {
  switch (suffix) {
    case LANG_INT_SUFFIX_I8:
      return LANG_TYPE_I8;
    case LANG_INT_SUFFIX_I16:
      return LANG_TYPE_I16;
    case LANG_INT_SUFFIX_I32:
      return LANG_TYPE_I32;
    case LANG_INT_SUFFIX_I64:
      return LANG_TYPE_I64;
    case LANG_INT_SUFFIX_U8:
      return LANG_TYPE_U8;
    case LANG_INT_SUFFIX_U16:
      return LANG_TYPE_U16;
    case LANG_INT_SUFFIX_U32:
      return LANG_TYPE_U32;
    case LANG_INT_SUFFIX_U64:
      return LANG_TYPE_U64;
    case LANG_INT_SUFFIX_ISIZE:
      return LANG_TYPE_ISIZE;
    case LANG_INT_SUFFIX_USIZE:
      return LANG_TYPE_USIZE;
    case LANG_INT_SUFFIX_NONE:
    default:
      return LANG_TYPE_I32;
  }
}

static int sema_is_fn_generic(const LangType *t, const LangItem *fn) {
  if (t == NULL || fn == NULL) {
    return 0;
  }
  if (t->kind != LANG_TYPE_NAMED || t->path.count != 1 ||
      t->path.parts == NULL || t->n_generic_args != 0) {
    return 0;
  }
  for (size_t i = 0; i < fn->n_generics; i++) {
    if (strcmp(t->path.parts[0], fn->generics[i].name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int sema_type_mentions_owner_generic(const LangType *t,
                                            const LangItem *owner) {
  if (t == NULL || owner == NULL || owner->n_generics == 0) {
    return 0;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if ((t->path.count == 1 || t->path.count == 2) &&
        t->path.parts != NULL && t->path.parts[0] != NULL) {
      for (size_t i = 0; i < owner->n_generics; i++) {
        if (owner->generics[i].name != NULL &&
            strcmp(owner->generics[i].name, t->path.parts[0]) == 0) {
          return 1;
        }
      }
    }
    for (size_t i = 0; i < t->n_generic_args; i++) {
      if (sema_type_mentions_owner_generic(t->generic_args[i], owner)) {
        return 1;
      }
    }
    for (size_t i = 0; i < t->n_assoc_bindings; i++) {
      if (sema_type_mentions_owner_generic(t->assoc_bindings[i].type, owner)) {
        return 1;
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return sema_type_mentions_owner_generic(t->elem, owner);
  }
  if (t->kind == LANG_TYPE_FN) {
    for (size_t i = 0; i < t->n_param_types; i++) {
      if (sema_type_mentions_owner_generic(t->param_types[i], owner)) {
        return 1;
      }
    }
    return sema_type_mentions_owner_generic(t->return_type, owner);
  }
  return 0;
}

static int sema_unify_pattern(Sema *s, const LangType *pat,
                              const LangType *actual, const LangItem *owner,
                              LangType **targs, size_t n_targs);
static LangType *sema_resolve_assoc_projection(Sema *s, const LangItem *owner,
                                               size_t gidx, const char *assoc,
                                               const LangType *actual,
                                               LangType **owner_targs,
                                               size_t n_owner_targs,
                                               unsigned depth);

static LangType *sema_subst_type(Sema *s, LangType *t, const LangItem *fn,
                                 LangType **targs, size_t n_targs,
                                 unsigned depth) {
  if (t == NULL || s->failed) {
    return t;
  }
  if (depth > 32u) {
    return t;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if (t->path.count == 2 && t->path.parts != NULL && fn != NULL &&
        t->path.parts[0] != NULL && t->path.parts[1] != NULL &&
        t->n_generic_args == 0) {
      for (size_t i = 0; i < fn->n_generics; i++) {
        if (fn->generics[i].name != NULL &&
            strcmp(fn->generics[i].name, t->path.parts[0]) == 0) {
          LangType *actual = i < n_targs ? targs[i] : NULL;
          if (actual == NULL) {
            return t;
          }
          if (actual->kind == LANG_TYPE_NAMED &&
              actual->path.count == 1 && actual->path.parts != NULL &&
              actual->path.parts[0] != NULL &&
              actual->n_generic_args == 0) {
            SemaSymbol *asym = find_type_symbol(s, actual->path.parts[0]);
            if (asym != NULL && asym->kind == SYM_GENERIC_PARAM) {
              LangType *nt = sema_copy_type(s, t);
              if (nt == NULL) {
                return NULL;
              }
              const char **parts =
                  (const char **)sema_alloc(s, 2u * sizeof(const char *));
              if (parts == NULL) {
                return NULL;
              }
              parts[0] = actual->path.parts[0];
              parts[1] = t->path.parts[1];
              nt->path.parts = parts;
              return nt;
            }
          }
          LangType *resolved = sema_resolve_assoc_projection(
              s, fn, i, t->path.parts[1], actual, targs, n_targs,
              depth + 1u);
          if (resolved != NULL) {
            return resolved;
          }
          return t;
        }
      }
    }
    if (t->path.count == 1 && t->path.parts != NULL && fn != NULL) {
      for (size_t i = 0; i < fn->n_generics; i++) {
        if (strcmp(fn->generics[i].name, t->path.parts[0]) == 0) {
          if (i < n_targs && targs[i] != NULL) {
            return targs[i];
          }
          return t;
        }
      }
    }
    if (t->n_generic_args > 0 || t->n_assoc_bindings > 0) {
      LangType *c = sema_copy_type(s, t);
      if (c == NULL) {
        return NULL;
      }
      if (t->n_generic_args > 0) {
        LangType **args = (LangType **)sema_alloc(
            s, sizeof(LangType *) * t->n_generic_args);
        if (args == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < t->n_generic_args; i++) {
          args[i] = sema_subst_type(s, t->generic_args[i], fn, targs, n_targs,
                                    depth + 1u);
          if (args[i] == NULL) {
            return NULL;
          }
        }
        c->generic_args = args;
      }
      if (t->n_assoc_bindings > 0) {
        LangAssocType *ab = (LangAssocType *)sema_alloc(
            s, sizeof(LangAssocType) * t->n_assoc_bindings);
        if (ab == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < t->n_assoc_bindings; i++) {
          ab[i] = t->assoc_bindings[i];
          ab[i].type = sema_subst_type(s, t->assoc_bindings[i].type, fn, targs,
                                       n_targs, depth + 1u);
          if (ab[i].type == NULL) {
            return NULL;
          }
        }
        c->assoc_bindings = ab;
      }
      if (c->is_dyn && c->dyn_proj_assoc != NULL) {
        for (size_t i = 0; i < c->n_assoc_bindings; i++) {
          if (c->assoc_bindings[i].name != NULL &&
              strcmp(c->assoc_bindings[i].name, c->dyn_proj_assoc) == 0 &&
              c->assoc_bindings[i].type != NULL) {
            return c->assoc_bindings[i].type;
          }
        }
      }
      return c;
    }
    return t;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    LangType *elem =
        sema_subst_type(s, t->elem, fn, targs, n_targs, depth + 1u);
    if (elem == NULL) {
      return NULL;
    }
    if (elem == t->elem) {
      return t;
    }
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    c->elem = elem;
    return c;
  }
  if (t->kind == LANG_TYPE_FN) {
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    if (t->n_param_types > 0) {
      LangType **ps = (LangType **)sema_alloc(
          s, sizeof(LangType *) * t->n_param_types);
      if (ps == NULL) {
        return NULL;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        ps[i] = sema_subst_type(s, t->param_types[i], fn, targs, n_targs,
                                depth + 1u);
        if (ps[i] == NULL) {
          return NULL;
        }
      }
      c->param_types = ps;
    }
    if (t->return_type != NULL) {
      c->return_type = sema_subst_type(s, t->return_type, fn, targs, n_targs,
                                       depth + 1u);
      if (c->return_type == NULL) {
        return NULL;
      }
    }
    return c;
  }
  return t;
}

/* True when t is a bare generic parameter name in the current scope. */
static int sema_type_is_generic_param(Sema *s, const LangType *t) {
  if (s == NULL || t == NULL || t->kind != LANG_TYPE_NAMED ||
      t->path.count != 1 || t->path.parts == NULL ||
      t->path.parts[0] == NULL || t->n_generic_args != 0) {
    return 0;
  }
  SemaSymbol *sym = find_type_symbol(s, t->path.parts[0]);
  return sym != NULL && sym->kind == SYM_GENERIC_PARAM;
}

/* True when the type mentions a generic parameter anywhere. Generic
 * templates are checked permissively for operations on parameters; the
 * concrete monomorphized instance is checked again after instantiation. */
static int sema_type_contains_generic(Sema *s, const LangType *t) {
  if (s == NULL || t == NULL) {
    return 0;
  }
  if (t->is_deferred || sema_type_is_generic_param(s, t)) {
    return 1;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if (t->path.count == 2 && t->path.parts != NULL &&
        t->path.parts[0] != NULL) {
      SemaSymbol *gs = find_type_symbol(s, t->path.parts[0]);
      if (gs != NULL && gs->kind == SYM_GENERIC_PARAM) {
        return 1;
      }
    }
    for (size_t i = 0; i < t->n_generic_args; i++) {
      if (sema_type_contains_generic(s, t->generic_args[i])) {
        return 1;
      }
    }
    for (size_t i = 0; i < t->n_assoc_bindings; i++) {
      if (sema_type_contains_generic(s, t->assoc_bindings[i].type)) {
        return 1;
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return sema_type_contains_generic(s, t->elem);
  }
  if (t->kind == LANG_TYPE_FN) {
    for (size_t i = 0; i < t->n_param_types; i++) {
      if (sema_type_contains_generic(s, t->param_types[i])) {
        return 1;
      }
    }
    return sema_type_contains_generic(s, t->return_type);
  }
  return 0;
}

static LangType *sema_named_with_args(Sema *s, const LangType *base,
                                      LangType **args, size_t n_args,
                                      LangSpan span) {
  LangType *nt = (LangType *)sema_alloc(s, sizeof(LangType));
  if (nt == NULL) {
    return NULL;
  }
  memset(nt, 0, sizeof(*nt));
  nt->kind = LANG_TYPE_NAMED;
  nt->span = span;
  nt->array_len = -1;
  nt->path = base->path;
  if (base->path.parts != NULL && base->path.count > 0) {
    const char **parts = (const char **)sema_alloc(
        s, sizeof(const char *) * base->path.count);
    if (parts == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < base->path.count; i++) {
      parts[i] = base->path.parts[i];
    }
    nt->path.parts = parts;
  }
  if (n_args > 0) {
    LangType **copy =
        (LangType **)sema_alloc(s, sizeof(LangType *) * n_args);
    if (copy == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < n_args; i++) {
      copy[i] = args[i];
    }
    nt->generic_args = copy;
    nt->n_generic_args = n_args;
  }
  return nt;
}

/* Match a template type against a concrete actual type, binding template
 * generic parameters of `owner` into targs. Returns 1 on success. */
static int sema_unify_template(Sema *s, const LangType *pat,
                               LangType *actual, const LangItem *owner,
                               LangType **targs, size_t n_targs) {
  if (s == NULL || pat == NULL || actual == NULL) {
    return 0;
  }
  if (pat->kind == LANG_TYPE_NAMED && pat->path.count == 1 &&
      pat->path.parts != NULL && pat->path.parts[0] != NULL &&
      pat->n_generic_args == 0 && owner != NULL) {
    for (size_t i = 0; i < owner->n_generics; i++) {
      if (strcmp(pat->path.parts[0], owner->generics[i].name) == 0) {
        if (i >= n_targs) {
          return 0;
        }
        if (targs[i] == NULL) {
          targs[i] = actual;
          return 1;
        }
        return sema_type_equal(targs[i], actual);
      }
    }
  }
  if (pat->kind == LANG_TYPE_ARRAY && actual->kind == LANG_TYPE_ARRAY) {
    if (pat->array_len >= 0 && actual->array_len >= 0 &&
        pat->array_len != actual->array_len) {
      return 0;
    }
    return sema_unify_template(s, pat->elem, actual->elem, owner, targs,
                               n_targs);
  }
  if (pat->kind == LANG_TYPE_NAMED && actual->kind == LANG_TYPE_NAMED) {
    if (!sema_path_equal(&pat->path, &actual->path) ||
        pat->n_generic_args != actual->n_generic_args) {
      return 0;
    }
    for (size_t i = 0; i < pat->n_generic_args; i++) {
      if (!sema_unify_template(s, pat->generic_args[i],
                               actual->generic_args[i], owner, targs,
                               n_targs)) {
        return 0;
      }
    }
    return 1;
  }
  if (pat->kind == LANG_TYPE_FN && actual->kind == LANG_TYPE_FN) {
    if (pat->n_param_types != actual->n_param_types) {
      return 0;
    }
    for (size_t i = 0; i < pat->n_param_types; i++) {
      if (!sema_unify_template(s, pat->param_types[i],
                               actual->param_types[i], owner, targs,
                               n_targs)) {
        return 0;
      }
    }
    if (pat->return_type == NULL || actual->return_type == NULL) {
      return pat->return_type == actual->return_type;
    }
    return sema_unify_template(s, pat->return_type, actual->return_type,
                               owner, targs, n_targs);
  }
  if (sema_type_contains_generic(s, pat)) {
    return 0;
  }
  return sema_type_equal(pat, actual);
}

/* If expected is a concrete instance of the generic enum/struct owner, copy
 * its type arguments; returns 1 on match. */
static int sema_expected_generic_args(const LangType *expected,
                                      const LangItem *owner,
                                      LangType **targs, size_t n_targs) {
  if (expected == NULL || owner == NULL || expected->kind != LANG_TYPE_NAMED ||
      expected->path.count != 1 || expected->path.parts == NULL ||
      expected->path.parts[0] == NULL || owner->name == NULL ||
      strcmp(expected->path.parts[0], owner->name) != 0 ||
      expected->n_generic_args != n_targs) {
    return 0;
  }
  for (size_t i = 0; i < n_targs; i++) {
    if (targs[i] == NULL) {
      targs[i] = expected->generic_args[i];
    }
  }
  return 1;
}

/* Resolve Result/Option enum shape info for a checked type. Returns 1 when
 * `t` names a concrete enum with canonical Ok/Err or Some/None variants and
 * writes the substituted payload types. */
static int sema_try_type_info(Sema *s, const LangType *t, LangTryShape *shape,
                              const LangItem **item_out, LangType **ok_out,
                              LangType **err_out) {
  if (shape != NULL) {
    shape->kind = LANG_TRY_ENUM_NONE;
    shape->ok_variant = -1;
    shape->err_variant = -1;
  }
  if (ok_out != NULL) {
    *ok_out = NULL;
  }
  if (err_out != NULL) {
    *err_out = NULL;
  }
  if (item_out != NULL) {
    *item_out = NULL;
  }
  if (s == NULL || t == NULL || t->kind != LANG_TYPE_NAMED ||
      t->path.count == 0 || t->path.parts == NULL) {
    return 0;
  }
  const char *name = t->path.parts[t->path.count - 1u];
  if (name == NULL) {
    return 0;
  }
  SemaSymbol *sym = find_type_symbol(s, name);
  if (sym == NULL || sym->kind != SYM_ENUM || sym->item == NULL) {
    return 0;
  }
  LangItem *item = sym->item;
  LangTryShape sh;
  if (lang_enum_try_shape(item, &sh) == LANG_TRY_ENUM_NONE) {
    return 0;
  }
  LangType *ok = item->as.enum_decl.variants[(size_t)sh.ok_variant].payload[0];
  LangType *ot = sema_subst_type(s, ok, item, t->generic_args,
                                 t->n_generic_args, 0);
  if (ot == NULL) {
    return 0;
  }
  LangType *errt = NULL;
  if (sh.kind == LANG_TRY_ENUM_RESULT) {
    LangType *ep =
        item->as.enum_decl.variants[(size_t)sh.err_variant].payload[0];
    errt = sema_subst_type(s, ep, item, t->generic_args,
                           t->n_generic_args, 0);
    if (errt == NULL) {
      return 0;
    }
  }
  if (shape != NULL) {
    *shape = sh;
  }
  if (item_out != NULL) {
    *item_out = item;
  }
  if (ok_out != NULL) {
    *ok_out = ot;
  }
  if (err_out != NULL) {
    *err_out = errt;
  }
  return 1;
}

/* Structural unification of an impl/trait template type against a concrete
 * type: binds owner generic parameter names into `targs`. */
static int sema_unify_pattern(Sema *s, const LangType *pat,
                              const LangType *actual, const LangItem *owner,
                              LangType **targs, size_t n_targs) {
  if (pat == NULL || actual == NULL) {
    return 0;
  }
  if (pat->kind == LANG_TYPE_NAMED && pat->path.count == 1 &&
      pat->path.parts != NULL && pat->path.parts[0] != NULL &&
      pat->n_generic_args == 0 && owner != NULL) {
    for (size_t i = 0; i < owner->n_generics && i < n_targs; i++) {
      if (owner->generics[i].name != NULL &&
          strcmp(pat->path.parts[0], owner->generics[i].name) == 0) {
        if (targs[i] == NULL) {
          targs[i] = sema_copy_type(s, actual);
          return 1;
        }
        return sema_type_equal(targs[i], actual);
      }
    }
  }
  if (pat->kind == LANG_TYPE_ARRAY && actual->kind == LANG_TYPE_ARRAY) {
    return sema_unify_pattern(s, pat->elem, actual->elem, owner, targs,
                              n_targs);
  }
  if (pat->kind == LANG_TYPE_FN && actual->kind == LANG_TYPE_FN) {
    if (pat->n_param_types != actual->n_param_types) {
      return 0;
    }
    for (size_t i = 0; i < pat->n_param_types; i++) {
      if (!sema_unify_pattern(s, pat->param_types[i], actual->param_types[i],
                              owner, targs, n_targs)) {
        return 0;
      }
    }
    if (pat->return_type == NULL || actual->return_type == NULL) {
      return pat->return_type == actual->return_type;
    }
    return sema_unify_pattern(s, pat->return_type, actual->return_type,
                              owner, targs, n_targs);
  }
  if (pat->kind == LANG_TYPE_NAMED && actual->kind == LANG_TYPE_NAMED) {
    if (pat->n_generic_args == 0 && actual->n_generic_args == 0) {
      return sema_type_equal(pat, actual);
    }
    if (pat->n_generic_args != actual->n_generic_args ||
        !sema_path_equal(&pat->path, &actual->path)) {
      return 0;
    }
    for (size_t i = 0; i < pat->n_generic_args; i++) {
      if (!sema_unify_pattern(s, pat->generic_args[i],
                              actual->generic_args[i], owner, targs,
                              n_targs)) {
        return 0;
      }
    }
    return 1;
  }
  return sema_type_equal(pat, actual);
}

/* Impl specificity rank for blanket specialization:
 *   0 = blanket impl (`impl[U] Trait for U` where `for_type` is a bare impl
 *       generic parameter)
 *   1 = parameterized nominal/compound impl (`impl[T] Trait for Boxed[T]`)
 *   2 = concrete impl (`impl Trait for S`) */
static int sema_impl_specificity(const LangItem *impl) {
  if (impl == NULL || impl->kind != LANG_ITEM_IMPL) {
    return 0;
  }
  if (impl->n_generics == 0) {
    return 2;
  }
  const LangType *ft = impl->as.methods.for_type;
  if (ft != NULL && ft->kind == LANG_TYPE_NAMED && !ft->is_dyn &&
      ft->n_generic_args == 0 && ft->path.count == 1 &&
      ft->path.parts != NULL && ft->path.parts[0] != NULL) {
    for (size_t k = 0; k < impl->n_generics; k++) {
      if (impl->generics[k].name != NULL &&
          strcmp(impl->generics[k].name, ft->path.parts[0]) == 0) {
        return 0;
      }
    }
  }
  return 1;
}

static int sema_trait_declares_assoc_depth(Sema *s, LangItem *trait,
                                           const char *assoc, unsigned depth) {
  if (trait == NULL || assoc == NULL || depth > 32u) {
    return 0;
  }
  for (size_t i = 0; i < trait->as.methods.n_assoc; i++) {
    if (trait->as.methods.assoc[i].name != NULL &&
        strcmp(trait->as.methods.assoc[i].name, assoc) == 0) {
      return 1;
    }
  }
  for (size_t sb = 0; sb < trait->n_supertraits; sb++) {
    const char *sn = sema_bound_trait_name(&trait->supertraits[sb]);
    LangItem *sup = sema_find_trait_item(s, sn);
    if (sup != NULL &&
        sema_trait_declares_assoc_depth(s, sup, assoc, depth + 1u)) {
      return 1;
    }
  }
  return 0;
}

static int sema_trait_declares_assoc(Sema *s, LangItem *trait,
                                     const char *assoc) {
  return sema_trait_declares_assoc_depth(s, trait, assoc, 0);
}

/* Find the trait (either `trait` itself or one of its supertraits) that
 * directly declares associated type `assoc`, computing its substituted trait
 * type arguments relative to `trait_args`. */
static LangItem *sema_trait_find_assoc_owner(
    Sema *s, LangItem *trait, LangType **trait_args, size_t n_trait_args,
    const char *assoc, LangType ***out_args, size_t *out_n_args,
    unsigned depth) {
  if (trait == NULL || assoc == NULL || depth > 32u) {
    return NULL;
  }
  for (size_t i = 0; i < trait->as.methods.n_assoc; i++) {
    if (trait->as.methods.assoc[i].name != NULL &&
        strcmp(trait->as.methods.assoc[i].name, assoc) == 0) {
      if (out_args != NULL) {
        *out_args = trait_args;
      }
      if (out_n_args != NULL) {
        *out_n_args = n_trait_args;
      }
      return trait;
    }
  }
  for (size_t sb = 0; sb < trait->n_supertraits; sb++) {
    LangBound *supb = &trait->supertraits[sb];
    const char *sn = sema_bound_trait_name(supb);
    LangItem *sup = sema_find_trait_item(s, sn);
    if (sup == NULL) {
      continue;
    }
    LangType **sargs = NULL;
    size_t nsargs = supb->n_type_args;
    if (nsargs > 0) {
      sargs = (LangType **)sema_alloc(s, sizeof(LangType *) * nsargs);
      if (sargs == NULL) {
        return NULL;
      }
      for (size_t a = 0; a < nsargs; a++) {
        sargs[a] = sema_subst_type(s, supb->type_args[a], trait, trait_args,
                                   n_trait_args, depth + 1u);
      }
    }
    LangItem *found = sema_trait_find_assoc_owner(
        s, sup, sargs, nsargs, assoc, out_args, out_n_args, depth + 1u);
    if (found != NULL) {
      return found;
    }
  }
  return NULL;
}

/* Resolve a generic-bound associated-type projection `U::Assoc` against the
 * concrete type substituted for `U`: find the highest-specificity matching
 * impl of the bounding trait (or its supertrait) and substitute its
 * associated-type binding. */
static LangType *sema_resolve_assoc_projection(Sema *s, const LangItem *owner,
                                               size_t gidx, const char *assoc,
                                               const LangType *actual,
                                               LangType **owner_targs,
                                               size_t n_owner_targs,
                                               unsigned depth) {
  if (s == NULL || owner == NULL || gidx >= owner->n_generics ||
      assoc == NULL || actual == NULL || depth > 32u) {
    return NULL;
  }
  LangGenericParam *gp = &owner->generics[gidx];
  for (size_t b = 0; b < gp->n_bounds; b++) {
    LangBound *bound = &gp->bounds[b];
    const char *tn = sema_bound_trait_name(bound);
    LangItem *trait = sema_find_trait_item(s, tn);
    if (trait == NULL) {
      continue;
    }
    LangType **bargs = NULL;
    size_t nbargs = bound->n_type_args;
    if (nbargs > 0) {
      bargs = (LangType **)sema_alloc(s, sizeof(LangType *) * nbargs);
      if (bargs == NULL) {
        return NULL;
      }
      for (size_t a = 0; a < nbargs; a++) {
        bargs[a] = sema_subst_type(s, bound->type_args[a], owner, owner_targs,
                                   n_owner_targs, depth + 1u);
      }
    }
    LangType **want_args = NULL;
    size_t n_want_args = 0;
    LangItem *decl_trait = sema_trait_find_assoc_owner(
        s, trait, bargs, nbargs, assoc, &want_args, &n_want_args, depth + 1u);
    if (decl_trait == NULL || decl_trait->name == NULL) {
      continue;
    }
    LangType *best = NULL;
    int best_spec = -1;
    for (size_t i = 0; i < s->mod->n_items; i++) {
      LangItem *it = s->mod->items[i];
      if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
          strcmp(it->name, decl_trait->name) != 0) {
        continue;
      }
      int spec = sema_impl_specificity(it);
      if (spec < best_spec) {
        continue;
      }
      size_t ni = it->n_generics;
      LangType **tmp = NULL;
      int match = 0;
      if (ni > 0) {
        tmp = (LangType **)calloc(ni, sizeof(LangType *));
        if (tmp == NULL) {
          return NULL;
        }
        if (sema_unify_pattern(s, it->as.methods.for_type, actual, it, tmp,
                               ni)) {
          match = 1;
          for (size_t k = 0; k < ni; k++) {
            if (tmp[k] == NULL) {
              match = 0;
              break;
            }
          }
        }
      } else if (sema_type_equal(it->as.methods.for_type, actual)) {
        match = 1;
      }
      if (!match) {
        free(tmp);
        continue;
      }
      if (n_want_args != it->as.methods.n_trait_args) {
        free(tmp);
        continue;
      }
      int args_ok = 1;
      for (size_t a = 0; a < n_want_args && args_ok; a++) {
        LangType *want = want_args[a];
        LangType *have = sema_subst_type(s, it->as.methods.trait_args[a], it,
                                         tmp, ni, depth + 1u);
        if (want == NULL || have == NULL || !sema_type_equal(want, have)) {
          args_ok = 0;
        }
      }
      if (!args_ok) {
        free(tmp);
        continue;
      }
      for (size_t a = 0; a < it->as.methods.n_assoc; a++) {
        LangAssocType *at = &it->as.methods.assoc[a];
        if (at->name != NULL && at->type != NULL &&
            strcmp(at->name, assoc) == 0) {
          LangType *bt = at->type;
          if (ni > 0) {
            bt = sema_subst_type(s, bt, it, tmp, ni, depth + 1u);
          }
          if (bt != NULL) {
            best = bt;
            best_spec = spec;
          }
          break;
        }
      }
      free(tmp);
    }
    if (best != NULL) {
      return best;
    }
  }
  return NULL;
}

/* Find a declared `impl From for Dst { fn from(x: Src) -> Dst { ... } }`,
 * including generic impls (`impl[T] From for Wrap[T]`). Returns the method
 * item when present with matching parameter/return types. */
static const LangItem *sema_find_from_method(Sema *s, const LangType *src,
                                             const LangType *dst) {
  if (s == NULL || s->mod == NULL || src == NULL || dst == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") != 0) {
      continue;
    }
    LangType **iargs = NULL;
    size_t ni = it->n_generics;
    if (ni > 0) {
      iargs = (LangType **)calloc(ni, sizeof(LangType *));
      if (iargs == NULL) {
        return NULL;
      }
      if (!sema_unify_pattern(s, it->as.methods.for_type, dst, it, iargs,
                              ni)) {
        free(iargs);
        continue;
      }
      int complete = 1;
      for (size_t k = 0; k < ni; k++) {
        if (iargs[k] == NULL) {
          complete = 0;
          break;
        }
      }
      if (!complete) {
        free(iargs);
        continue;
      }
    } else if (!sema_type_equal(it->as.methods.for_type, dst)) {
      continue;
    }
    for (size_t j = 0; j < it->as.methods.n_methods; j++) {
      LangItem *m = it->as.methods.methods[j];
      if (m == NULL || m->kind != LANG_ITEM_FN || m->name == NULL ||
          strcmp(m->name, "from") != 0 || m->as.fn.n_params != 1 ||
          m->as.fn.body == NULL) {
        continue;
      }
      const LangType *pt = m->as.fn.params[0].type;
      const LangType *rt = m->as.fn.return_type;
      if (ni > 0) {
        LangType *ptc = sema_copy_type(s, pt);
        LangType *rtc = sema_copy_type(s, rt);
        if (ptc == NULL || rtc == NULL) {
          free(iargs);
          return NULL;
        }
        pt = sema_subst_type(s, ptc, it, iargs, ni, 0);
        rt = sema_subst_type(s, rtc, it, iargs, ni, 0);
      }
      if (pt != NULL && rt != NULL && sema_type_equal(pt, src) &&
          sema_type_equal(rt, dst)) {
        free(iargs);
        return m;
      }
    }
    free(iargs);
  }
  return NULL;
}

static LangType *sema_error_set_path_type(Sema *s, const LangNamePath *p,
                                          int report) {
  if (s == NULL || p == NULL || p->count == 0 || p->parts == NULL ||
      p->parts[p->count - 1u] == NULL) {
    if (report) {
      sema_error(s, p != NULL ? p->span : (LangSpan){0}, "E0200",
                 "malformed error type in 'fails' annotation");
    }
    return NULL;
  }
  const char *nm = p->parts[p->count - 1u];
  SemaSymbol *sym = find_type_symbol(s, nm);
  if (sym == NULL || sym->kind != SYM_ENUM || sym->item == NULL) {
    if (report) {
      sema_error(s, p->span, "E0200",
                 "error type '%s' in 'fails' annotation must name an enum "
                 "error type",
                 nm);
    }
    return NULL;
  }
  return sema_make_named(s, sym->name, p->span);
}

static int sema_validate_error_set(Sema *s, LangItem *it) {
  if (s == NULL || it == NULL || it->kind != LANG_ITEM_FN ||
      !it->as.fn.has_error_set) {
    return 1;
  }
  if (it->as.fn.n_error_set == 0 || it->as.fn.error_set == NULL) {
    sema_error(s, it->span, "E0200",
               "'fails' annotation on '%s' requires at least one error type",
               it->name != NULL ? it->name : "<anonymous>");
    return 0;
  }
  LangTryShape shape;
  LangType *rerr = NULL;
  if (!sema_try_type_info(s, it->as.fn.return_type, &shape, NULL, NULL,
                          &rerr) ||
      shape.kind != LANG_TRY_ENUM_RESULT || rerr == NULL) {
    sema_error(s, it->span, "E0200",
               "'fails' annotation on '%s' requires a Result return type",
               it->name != NULL ? it->name : "<anonymous>");
    return 0;
  }
  for (size_t i = 0; i < it->as.fn.n_error_set; i++) {
    LangType *et =
        sema_error_set_path_type(s, &it->as.fn.error_set[i], 1);
    if (et == NULL) {
      return 0;
    }
    for (size_t j = 0; j < i; j++) {
      LangType *prev =
          sema_error_set_path_type(s, &it->as.fn.error_set[j], 0);
      if (prev != NULL && sema_type_equal(et, prev)) {
        sema_error(s, it->as.fn.error_set[i].span, "E0200",
                   "duplicate error type in 'fails' annotation");
        return 0;
      }
    }
    if (!sema_type_equal(et, rerr) &&
        sema_find_from_method(s, et, rerr) == NULL) {
      char eb[128];
      char rb[128];
      lang_type_format(et, eb, sizeof(eb));
      lang_type_format(rerr, rb, sizeof(rb));
      sema_error(s, it->as.fn.error_set[i].span, "E0200",
                 "error type '%s' in 'fails' annotation cannot convert to "
                 "return error type '%s'",
                 eb, rb);
      return 0;
    }
  }
  return 1;
}

typedef struct FnSig {
  LangParam *params;
  size_t n_params;
  LangType *ret;
  LangGenericParam *generics;
  size_t n_generics;
} FnSig;

static int item_get_fn_sig(LangItem *it, FnSig *out) {
  memset(out, 0, sizeof(*out));
  if (it == NULL) {
    return 0;
  }
  if (it->kind == LANG_ITEM_FN) {
    out->params = it->as.fn.params;
    out->n_params = it->as.fn.n_params;
    out->ret = it->as.fn.return_type;
    out->generics = it->generics;
    out->n_generics = it->n_generics;
    return 1;
  }
  if (it->kind == LANG_ITEM_EXTERN) {
    out->params = it->as.extern_decl.params;
    out->n_params = it->as.extern_decl.n_params;
    out->ret = it->as.extern_decl.return_type;
    out->generics = it->generics;
    out->n_generics = it->n_generics;
    return 1;
  }
  return 0;
}

/* Implicit value coercion, applied at assignment/initializer/argument/return
 * sites (spec §04.7, §07.3). A value of type `actual` is accepted where
 * `expected` is required when:
 *   - the types are equal (`sema_type_equal`);
 *   - a mutable view weakens to a read-only view (`view mut T` -> `view T`,
 *     `view mut [T]` -> `view [T]`);
 *   - a sized view of an array widens to an unsized slice view
 *     (`view [T; N]` -> `view [T]`), including across the mut->read step.
 * No other implicit conversion is allowed; widening is a no-op in every
 * backend because all views lower to one opaque handle representation. */
static int sema_type_coercible(const LangType *expected,
                               const LangType *actual) {
  if (expected == NULL || actual == NULL) {
    return expected == actual;
  }
  if (sema_type_equal(expected, actual)) {
    return 1;
  }
  if (!expected->is_view || !actual->is_view || expected->kind != actual->kind) {
    return 0;
  }
  /* Mutable views weaken to read-only views; the reverse is rejected. */
  if (expected->view_mut && !actual->view_mut) {
    return 0;
  }
  if (expected->kind == LANG_TYPE_ARRAY) {
    if (expected->array_len >= 0 && actual->array_len < 0) {
      return 0; /* unsized slice must not silently become a sized view */
    }
    return sema_type_coercible(expected->elem, actual->elem);
  }
  /* Non-array views only differ by mutability (handled above). */
  return 1;
}

/* Find the highest-specificity impl of `trait_name[want_args...]` for `actual`,
 * optionally returning the substituted associated-type binding for `assoc`. */
static LangItem *sema_find_best_impl(Sema *s, const LangType *actual,
                                     const char *trait_name,
                                     LangType **want_args, size_t n_want_args,
                                     LangType ***out_iargs, size_t *out_ni) {
  if (out_iargs != NULL) {
    *out_iargs = NULL;
  }
  if (out_ni != NULL) {
    *out_ni = 0;
  }
  if (s == NULL || s->mod == NULL || actual == NULL || trait_name == NULL) {
    return NULL;
  }
  LangItem *best = NULL;
  LangType **best_args = NULL;
  size_t best_ni = 0;
  int best_spec = -1;
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, trait_name) != 0 || it->as.methods.for_type == NULL) {
      continue;
    }
    if (it->as.methods.n_trait_args != n_want_args) {
      continue;
    }
    int spec = sema_impl_specificity(it);
    if (spec < best_spec) {
      continue;
    }
    LangType **tmp = NULL;
    size_t ni = it->n_generics;
    int ok = 0;
    if (ni > 0) {
      tmp = (LangType **)calloc(ni, sizeof(LangType *));
      if (tmp == NULL) {
        continue;
      }
      ok = sema_unify_pattern(s, it->as.methods.for_type, actual, it, tmp, ni);
      if (ok) {
        for (size_t k = 0; k < ni; k++) {
          if (tmp[k] == NULL) {
            ok = 0;
            break;
          }
        }
      }
    } else if (sema_type_equal(it->as.methods.for_type, actual)) {
      ok = 1;
    }
    if (ok && n_want_args > 0) {
      for (size_t a = 0; a < n_want_args && ok; a++) {
        LangType *have = it->as.methods.trait_args[a];
        if (ni > 0 && have != NULL) {
          have = sema_subst_type(s, have, it, tmp, ni, 0);
        }
        if (have == NULL || want_args[a] == NULL ||
            !sema_type_equal(have, want_args[a])) {
          ok = 0;
        }
      }
    }
    if (ok) {
      free(best_args);
      best = it;
      best_args = tmp;
      best_ni = ni;
      best_spec = spec;
    } else {
      free(tmp);
    }
  }
  if (best != NULL && out_iargs != NULL && out_ni != NULL) {
    *out_iargs = best_args;
    *out_ni = best_ni;
  } else {
    free(best_args);
  }
  return best;
}

static int sema_type_implements_dyn(Sema *s, const LangType *actual,
                                    const LangType *dyn_ty) {
  if (s == NULL || actual == NULL || dyn_ty == NULL || !dyn_ty->is_dyn ||
      dyn_ty->path.count == 0 || dyn_ty->path.parts == NULL) {
    return 0;
  }
  const char *tn = dyn_ty->path.parts[dyn_ty->path.count - 1u];
  LangItem *trait = sema_find_trait_item(s, tn);
  if (trait == NULL) {
    return 0;
  }
  LangType **iargs = NULL;
  size_t ni = 0;
  LangItem *impl = sema_find_best_impl(s, actual, tn, dyn_ty->generic_args,
                                       dyn_ty->n_generic_args, &iargs, &ni);
  if (impl == NULL) {
    return 0;
  }
  /* Verify every associated-type binding required by the trait object matches
   * the concrete impl (or its supertrait impl). */
  int ok = 1;
  for (size_t b = 0; b < dyn_ty->n_assoc_bindings && ok; b++) {
    const char *an = dyn_ty->assoc_bindings[b].name;
    LangType *want = dyn_ty->assoc_bindings[b].type;
    if (an == NULL || want == NULL) {
      ok = 0;
      break;
    }
    LangType *have = NULL;
    for (size_t ia = 0; ia < impl->as.methods.n_assoc; ia++) {
      if (impl->as.methods.assoc[ia].name != NULL &&
          strcmp(impl->as.methods.assoc[ia].name, an) == 0 &&
          impl->as.methods.assoc[ia].type != NULL) {
        have = impl->as.methods.assoc[ia].type;
        if (ni > 0) {
          have = sema_subst_type(s, have, impl, iargs, ni, 0);
        }
        break;
      }
    }
    if (have == NULL) {
      LangType **sargs = NULL;
      size_t nsargs = 0;
      LangItem *owner_tr = sema_trait_find_assoc_owner(
          s, trait, dyn_ty->generic_args, dyn_ty->n_generic_args, an, &sargs,
          &nsargs, 0);
      if (owner_tr != NULL && owner_tr != trait && owner_tr->name != NULL) {
        LangType **siargs = NULL;
        size_t sni = 0;
        LangItem *simpl = sema_find_best_impl(
            s, actual, owner_tr->name, sargs, nsargs, &siargs, &sni);
        if (simpl != NULL) {
          for (size_t ia = 0; ia < simpl->as.methods.n_assoc; ia++) {
            if (simpl->as.methods.assoc[ia].name != NULL &&
                strcmp(simpl->as.methods.assoc[ia].name, an) == 0 &&
                simpl->as.methods.assoc[ia].type != NULL) {
              have = simpl->as.methods.assoc[ia].type;
              if (sni > 0) {
                have = sema_subst_type(s, have, simpl, siargs, sni, 0);
              }
              break;
            }
          }
          free(siargs);
        }
      }
    }
    if (have == NULL || !sema_type_equal(have, want)) {
      ok = 0;
    }
  }
  free(iargs);
  return ok;
}

static int sema_dyn_is_supertrait(Sema *s, const LangType *sub_dyn,
                                  const LangType *super_dyn, unsigned depth) {
  if (s == NULL || sub_dyn == NULL || super_dyn == NULL || !sub_dyn->is_dyn ||
      !super_dyn->is_dyn || depth > 32u) {
    return 0;
  }
  if (sub_dyn->path.count == 0 || sub_dyn->path.parts == NULL ||
      super_dyn->path.count == 0 || super_dyn->path.parts == NULL) {
    return 0;
  }
  const char *sub_tn = sub_dyn->path.parts[sub_dyn->path.count - 1u];
  const char *sup_tn = super_dyn->path.parts[super_dyn->path.count - 1u];
  LangItem *sub_trait = sema_find_trait_item(s, sub_tn);
  if (sub_trait == NULL) {
    return 0;
  }
  for (size_t sb = 0; sb < sub_trait->n_supertraits; sb++) {
    LangBound *supb = &sub_trait->supertraits[sb];
    const char *sn = sema_bound_trait_name(supb);
    LangItem *sup_trait = sema_find_trait_item(s, sn);
    if (sup_trait == NULL || sn == NULL) {
      continue;
    }
    LangType **sargs = NULL;
    size_t nsargs = supb->n_type_args;
    if (nsargs > 0) {
      sargs = (LangType **)sema_alloc(s, sizeof(LangType *) * nsargs);
      if (sargs == NULL) {
        return 0;
      }
      for (size_t a = 0; a < nsargs; a++) {
        sargs[a] = sema_subst_type(s, supb->type_args[a], sub_trait,
                                   sub_dyn->generic_args,
                                   sub_dyn->n_generic_args, depth + 1u);
      }
    }
    if (strcmp(sn, sup_tn) == 0 && nsargs == super_dyn->n_generic_args) {
      int match = 1;
      for (size_t a = 0; a < nsargs && match; a++) {
        if (sargs[a] == NULL || super_dyn->generic_args[a] == NULL ||
            !sema_type_equal(sargs[a], super_dyn->generic_args[a])) {
          match = 0;
        }
      }
      for (size_t b = 0; b < super_dyn->n_assoc_bindings && match; b++) {
        const char *an = super_dyn->assoc_bindings[b].name;
        int found_b = 0;
        for (size_t k = 0; k < sub_dyn->n_assoc_bindings; k++) {
          if (an != NULL && sub_dyn->assoc_bindings[k].name != NULL &&
              strcmp(an, sub_dyn->assoc_bindings[k].name) == 0 &&
              sema_type_equal(super_dyn->assoc_bindings[b].type,
                              sub_dyn->assoc_bindings[k].type)) {
            found_b = 1;
            break;
          }
        }
        if (!found_b) {
          match = 0;
        }
      }
      if (match) {
        return 1;
      }
    }
    /* Transitive supertrait check. */
    LangType next_dyn;
    memset(&next_dyn, 0, sizeof(next_dyn));
    next_dyn.kind = LANG_TYPE_NAMED;
    next_dyn.is_dyn = 1;
    next_dyn.path = supb->path;
    next_dyn.generic_args = sargs;
    next_dyn.n_generic_args = nsargs;
    next_dyn.assoc_bindings = sub_dyn->assoc_bindings;
    next_dyn.n_assoc_bindings = sub_dyn->n_assoc_bindings;
    if (sema_dyn_is_supertrait(s, &next_dyn, super_dyn, depth + 1u)) {
      return 1;
    }
  }
  return 0;
}

static int sema_check_expected(Sema *s, LangType *expected, LangType *actual,
                               LangSpan span, const char *what) {
  if (expected == NULL || actual == NULL) {
    return 1;
  }
  if (expected->is_deferred || actual->is_deferred) {
    return 1;
  }
  if (sema_type_equal(expected, actual)) {
    return 1;
  }
  if (sema_type_coercible(expected, actual)) {
    return 1;
  }
  if (expected->is_dyn && !actual->is_dyn &&
      sema_type_implements_dyn(s, actual, expected)) {
    return 1;
  }
  if (expected->is_dyn && actual->is_dyn &&
      sema_dyn_is_supertrait(s, actual, expected, 0)) {
    return 1;
  }
  char eb[128];
  char ab[128];
  lang_type_format(expected, eb, sizeof(eb));
  lang_type_format(actual, ab, sizeof(ab));
  sema_error(s, span, "E0200", "%s: expected '%s', found '%s'", what, eb,
             ab);
  return 0;
}


/* Channel payloads use one 8-byte slot in the native ABI (direct x64/ARM64
 * represent strings, arrays, structs, and enums as pointers to heap blocks,
 * and the LLVM backend bridges by-value aggregates through a heap cell) and
 * full value copies in the VM. Any non-void Send type is transferable. */
static int sema_type_is_chan_elem(Sema *s, LangType *t) {
  if (t == NULL || t->kind == LANG_TYPE_VOID || t->is_view) {
    return 0;
  }
  if (t->kind == LANG_TYPE_FN) {
    return 0;
  }
  return sema_type_is_send(s, t, 0);
}

/* Marker trait Send/Share callbacks operate on the resolved type graph with
 * the active generic scope used for bounds. */
static int sema_marker_generic_param(void *ctx, LangType *t,
                                     LangMarker marker, int *out) {
  Sema *s = (Sema *)ctx;
  if (s == NULL || t == NULL || t->kind != LANG_TYPE_NAMED ||
      t->path.count != 1 || t->path.parts == NULL ||
      t->path.parts[0] == NULL || t->n_generic_args != 0) {
    return 0;
  }
  SemaSymbol *sym = find_type_symbol(s, t->path.parts[0]);
  if (sym == NULL || sym->kind != SYM_GENERIC_PARAM) {
    return 0;
  }
  if (out != NULL) {
    *out = 0;
  }
  if (sym->item == NULL) {
    return 1;
  }
  const LangItem *owner = sym->item;
  for (size_t g = 0; g < owner->n_generics; g++) {
    if (owner->generics[g].name == NULL ||
        strcmp(owner->generics[g].name, t->path.parts[0]) != 0) {
      continue;
    }
    for (size_t b = 0; b < owner->generics[g].n_bounds; b++) {
      const char *bn = sema_bound_trait_name(&owner->generics[g].bounds[b]);
      if (bn != NULL &&
          lang_marker_trait_implies(s->mod, bn, marker, 0)) {
        if (out != NULL) {
          *out = 1;
        }
        break;
      }
    }
    break;
  }
  return 1;
}

static int sema_marker_lookup_nominal(void *ctx, LangType *t,
                                      const LangItem **out_item,
                                      LangType ***out_args,
                                      size_t *out_n_args) {
  Sema *s = (Sema *)ctx;
  if (s == NULL || t == NULL || t->kind != LANG_TYPE_NAMED) {
    return 0;
  }
  if (t->mono_template != NULL && t->mono_args != NULL) {
    for (size_t i = 0; i < s->mod->n_items; i++) {
      LangItem *it = s->mod->items[i];
      if (it != NULL && it->name != NULL &&
          strcmp(it->name, t->mono_template) == 0 &&
          (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
           it->kind == LANG_ITEM_TYPE)) {
        if (out_item != NULL) {
          *out_item = it;
        }
        if (out_args != NULL) {
          *out_args = t->mono_args;
        }
        if (out_n_args != NULL) {
          *out_n_args = t->n_mono_args;
        }
        return 1;
      }
    }
  }
  const char *name = t->path.count > 0 && t->path.parts != NULL
                         ? t->path.parts[t->path.count - 1u]
                         : NULL;
  if (name == NULL) {
    return 0;
  }
  SemaSymbol *sym = find_type_symbol(s, name);
  LangItem *item = sym != NULL ? sym->item : NULL;
  if (item == NULL || (item->kind != LANG_ITEM_STRUCT &&
                       item->kind != LANG_ITEM_ENUM &&
                       item->kind != LANG_ITEM_TYPE)) {
    item = NULL;
    for (size_t i = 0; i < s->mod->n_items; i++) {
      LangItem *it = s->mod->items[i];
      if (it != NULL && it->name != NULL && strcmp(it->name, name) == 0 &&
          (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
           it->kind == LANG_ITEM_TYPE)) {
        item = it;
        break;
      }
    }
  }
  if (item == NULL) {
    return 0;
  }
  if (out_item != NULL) {
    *out_item = item;
  }
  if (out_args != NULL) {
    *out_args = t->generic_args;
  }
  if (out_n_args != NULL) {
    *out_n_args = t->n_generic_args;
  }
  return 1;
}

static LangType *sema_marker_subst(void *ctx, LangType *t,
                                   const LangItem *item, LangType **args,
                                   size_t n_args) {
  Sema *s = (Sema *)ctx;
  if (s == NULL || t == NULL) {
    return t;
  }
  return sema_subst_type(s, t, item, args, n_args, 0);
}

static int sema_type_satisfies_marker_depth(Sema *s, LangType *t,
                                             LangMarker marker,
                                             unsigned depth);

/* True when an explicit validated `unchecked impl` claims `marker` for `t`.
 * Generic impls must unify their target and satisfy their declared bounds. */
static int sema_marker_explicit(void *ctx, LangType *t, LangMarker marker,
                                unsigned depth) {
  Sema *s = (Sema *)ctx;
  if (s == NULL || s->mod == NULL || t == NULL || depth > 48u ||
      marker < LANG_MARKER_SEND || marker > LANG_MARKER_SHARE) {
    return 0;
  }
  const char *mname = lang_marker_name(marker);
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, mname) != 0 || it->as.methods.for_type == NULL ||
        !it->as.methods.is_unchecked || it->as.methods.n_trait_args != 0) {
      continue;
    }
    if (it->n_generics == 0) {
      if (sema_type_equal(it->as.methods.for_type, t)) {
        return 1;
      }
      continue;
    }
    LangType **args = (LangType **)calloc(it->n_generics, sizeof(LangType *));
    if (args == NULL) {
      continue;
    }
    int match =
        sema_unify_pattern(s, it->as.methods.for_type, t, it, args,
                           it->n_generics);
    if (match) {
      for (size_t g = 0; g < it->n_generics; g++) {
        if (args[g] == NULL) {
          match = 0;
          break;
        }
      }
    }
    for (size_t g = 0; match && g < it->n_generics; g++) {
      for (size_t b = 0; b < it->generics[g].n_bounds && match; b++) {
        const LangBound *bound = &it->generics[g].bounds[b];
        const char *bn = sema_bound_trait_name(bound);
        if (bn == NULL) {
          continue;
        }
        LangMarker bm;
        if (lang_marker_name_kind(bn, &bm)) {
          if (!sema_type_satisfies_marker_depth(s, args[g], bm, depth + 1u)) {
            match = 0;
          }
          continue;
        }
        LangType **bargs = NULL;
        if (bound->n_type_args > 0) {
          bargs = (LangType **)sema_alloc(
              s, sizeof(LangType *) * bound->n_type_args);
          if (bargs == NULL) {
            match = 0;
            break;
          }
          for (size_t a = 0; a < bound->n_type_args; a++) {
            bargs[a] = sema_subst_type(s, bound->type_args[a], it, args,
                                       it->n_generics, 0);
            if (bargs[a] == NULL) {
              match = 0;
              break;
            }
          }
        }
        if (match &&
            sema_find_best_impl(s, args[g], bn, bargs, bound->n_type_args,
                                NULL, NULL) == NULL) {
          match = 0;
        }
      }
    }
    free(args);
    if (match) {
      return 1;
    }
  }
  return 0;
}

static int sema_type_satisfies_marker_depth(Sema *s, LangType *t,
                                             LangMarker marker,
                                             unsigned depth) {
  if (s == NULL || t == NULL || depth > 48u) {
    return 0;
  }
  LangMarkerCallbacks cb;
  memset(&cb, 0, sizeof(cb));
  cb.ctx = s;
  cb.generic_param = sema_marker_generic_param;
  cb.lookup_nominal = sema_marker_lookup_nominal;
  cb.subst = sema_marker_subst;
  cb.explicit_impl = sema_marker_explicit;
  return lang_marker_satisfied(&cb, t, marker);
}

static int sema_type_satisfies_marker(Sema *s, LangType *t,
                                      LangMarker marker) {
  return sema_type_satisfies_marker_depth(s, t, marker, 0);
}

/* True when a type may cross a concurrency boundary (Send) or be shared
 * immutably across tasks (Share). Primitives and strings satisfy both; arrays
 * and aggregates satisfy a marker when all contained types do; built-in
 * synchronization wrappers check their payload; raw views, raw pointers,
 * function types, trait objects, and unbounded generic parameters are
 * rejected. */
static int sema_type_is_send(Sema *s, LangType *t, unsigned depth) {
  (void)depth;
  return sema_type_satisfies_marker(s, t, LANG_MARKER_SEND);
}

static int sema_type_is_share(Sema *s, LangType *t, unsigned depth) {
  (void)depth;
  return sema_type_satisfies_marker(s, t, LANG_MARKER_SHARE);
}

static int sema_type_is_guard(const LangType *t) {
  LangBuiltinGeneric bg = LANG_BG_NONE;
  return t != NULL && lang_type_is_builtin_generic(t, &bg) &&
         (bg == LANG_BG_MUTEX_GUARD || bg == LANG_BG_RWLOCK_GUARD);
}

static int sema_type_contains_guard(const LangType *t, unsigned depth) {
  if (t == NULL || depth > 64u) {
    return 0;
  }
  if (sema_type_is_guard(t)) {
    return 1;
  }
  if (t->kind == LANG_TYPE_ARRAY &&
      sema_type_contains_guard(t->elem, depth + 1u)) {
    return 1;
  }
  for (size_t i = 0; i < t->n_generic_args; i++) {
    if (sema_type_contains_guard(t->generic_args[i], depth + 1u)) {
      return 1;
    }
  }
  for (size_t i = 0; i < t->n_param_types; i++) {
    if (sema_type_contains_guard(t->param_types[i], depth + 1u)) {
      return 1;
    }
  }
  return t->return_type != NULL &&
         sema_type_contains_guard(t->return_type, depth + 1u);
}

static LangType *sema_special_named(Sema *s, const char *name,
                                    LangType *arg, LangSpan span) {
  LangType *t = (LangType *)sema_alloc(s, sizeof(LangType));
  if (t == NULL) {
    return NULL;
  }
  memset(t, 0, sizeof(*t));
  t->kind = LANG_TYPE_NAMED;
  t->span = span;
  t->array_len = -1;
  const char **parts = (const char **)sema_alloc(s, sizeof(const char *));
  if (parts == NULL) {
    return NULL;
  }
  parts[0] = name;
  t->path.parts = parts;
  t->path.count = 1;
  t->path.span = span;
  if (arg != NULL) {
    LangType **args = (LangType **)sema_alloc(s, sizeof(LangType *));
    if (args == NULL) {
      return NULL;
    }
    args[0] = arg;
    t->generic_args = args;
    t->n_generic_args = 1;
  }
  return t;
}

static LangType *sema_special_arg(Sema *s, LangType *t, LangBuiltinGeneric want,
                                  const char *builtin, LangSpan span) {
  LangBuiltinGeneric bg = LANG_BG_NONE;
  if (t != NULL && lang_type_is_builtin_generic(t, &bg) && bg == want &&
      t->n_generic_args == 1) {
    return t->generic_args[0];
  }
  if (t != NULL) {
    char tb[128];
    lang_type_format(t, tb, sizeof(tb));
    sema_error(s, span, "E0200",
               "builtin '%s' expects '%s[T]', found '%s'", builtin,
               want == LANG_BG_CHAN   ? "chan"
               : want == LANG_BG_MUTEX ? "mutex"
               : want == LANG_BG_ATOMIC ? "atomic"
               : want == LANG_BG_RWLOCK ? "rwlock"
               : want == LANG_BG_MUTEX_GUARD ? "MutexGuard"
               : want == LANG_BG_RWLOCK_GUARD ? "RwLockGuard"
                                        : "Task",
               tb);
  } else {
    sema_error(s, span, "E0200", "builtin '%s' expects a %s handle", builtin,
               want == LANG_BG_CHAN   ? "chan"
               : want == LANG_BG_MUTEX ? "mutex"
               : want == LANG_BG_ATOMIC ? "atomic"
               : want == LANG_BG_RWLOCK ? "rwlock"
               : want == LANG_BG_MUTEX_GUARD ? "MutexGuard"
               : want == LANG_BG_RWLOCK_GUARD ? "RwLockGuard"
                                        : "Task");
  }
  return NULL;
}

static int sema_type_is_integer_kind(const LangType *t) {
  if (t == NULL) {
    return 0;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    return 0;
  }
  return lang_type_kind_is_integer(t->kind);
}

static int sema_type_is_box(const LangType *t, const LangType **elem) {
  return lang_type_is_box(t, elem);
}

/* Box[T] builtins: `box(value)` allocates a non-null heap cell initialized
 * with value and yields Box[T]; `box_free(b)` frees/consumes it. Loads and
 * stores use `*b` and `*b = value`. */
static LangType *sema_check_box_call(Sema *s, LangExpr *e, const char *name,
                                     LangType *expected) {
  size_t n = e->as.call.n_args;
  if (strcmp(name, "ptr_null") == 0) {
    if (e->as.call.n_type_args != 1 || e->as.call.type_args == NULL) {
      sema_error(s, e->span, "E0201",
                 "'ptr_null' expects exactly 1 type argument");
      return NULL;
    }
    if (n != 0) {
      sema_error(s, e->span, "E0201", "'ptr_null' expects 0 arguments");
      return NULL;
    }
    LangType *arg = sema_resolve_type(s, e->as.call.type_args[0]);
    if (arg == NULL) {
      return NULL;
    }
    if (arg->kind == LANG_TYPE_VOID || arg->is_view) {
      sema_error(s, e->span, "E0200",
                 "ptr_null requires a non-void non-view element type");
      return NULL;
    }
    e->as.call.type_args[0] = arg;
    LangType *pt = sema_special_named(s, "ptr", arg, e->span);
    if (pt != NULL) {
      pt->is_ptr = 1;
    }
    return pt;
  }
  if (strcmp(name, "box") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'box' expects 1 argument");
      return NULL;
    }
    LangType *want = NULL;
    if (expected != NULL && lang_type_is_box(expected, NULL)) {
      want = expected->generic_args[0];
    }
    LangType *arg = check_expr(s, e->as.call.args[0], want);
    if (arg == NULL) {
      return NULL;
    }
    if (want != NULL &&
        !sema_check_expected(s, want, arg, e->as.call.args[0]->span,
                             "box initializer type mismatch")) {
      return NULL;
    }
    if (arg->kind == LANG_TYPE_VOID) {
      sema_error(s, e->span, "E0200", "cannot box a void value");
      return NULL;
    }
    if (sema_type_contains_drop(s, arg, 0u)) {
      sema_error(s, e->span, "E0200",
                 "Box of a drop-typed value is not supported");
      return NULL;
    }
    LangType *bt = sema_special_named(s, "Box", arg, e->span);
    if (bt != NULL) {
      bt->is_box = 1;
    }
    return bt;
  }
  if (strcmp(name, "box_free") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'box_free' expects 1 argument");
      return NULL;
    }
    LangType *bt = check_expr(s, e->as.call.args[0], NULL);
    if (bt == NULL) {
      return NULL;
    }
    if (!sema_type_is_box(bt, NULL)) {
      char bb[128];
      lang_type_format(bt, bb, sizeof(bb));
      sema_error(s, e->span, "E0200",
                 "'box_free' expects Box[T], found '%s'", bb);
      return NULL;
    }
    if (bt->n_generic_args > 0 &&
        sema_type_contains_drop(s, bt->generic_args[0], 0u)) {
      sema_error(s, e->span, "E0200",
                 "box_free of a drop-typed value is not supported");
      return NULL;
    }
    return sema_prim(s, LANG_TYPE_VOID);
  }
  return NULL;
}

/* Builtin concurrency call surface. Returns a non-NULL result type when the
 * name is a concurrency builtin (possibly after reporting an error and setting
 * s->failed); returns NULL when the name is not handled here. */
static LangType *sema_check_concurrency_call(Sema *s, LangExpr *e,
                                             const char *name,
                                             LangType *expected) {
  (void)expected;
  if (strncmp(name, "chan_", 5) != 0 && strncmp(name, "mutex_", 6) != 0 &&
      strncmp(name, "rwlock_", 7) != 0 && strncmp(name, "atomic_", 7) != 0 &&
      strcmp(name, "join") != 0 && strcmp(name, "cancel") != 0 &&
      strcmp(name, "join_timeout") != 0 && strcmp(name, "join_value") != 0 &&
      strcmp(name, "join_timeout_value") != 0 &&
      strcmp(name, "task_cancelled") != 0 &&
      strcmp(name, "task_yield") != 0 && strcmp(name, "sleep_ns") != 0 &&
      strcmp(name, "monotonic_ns") != 0 &&
      strcmp(name, "timer_arm") != 0 && strcmp(name, "timer_cancel") != 0 &&
      strcmp(name, "timer_destroy") != 0 &&
      strcmp(name, "timer_join") != 0 &&
      strcmp(name, "timer_join_timeout") != 0) {
    return NULL;
  }
  size_t n = e->as.call.n_args;
  size_t nt = e->as.call.n_type_args;
  LangType *targs[2] = {NULL, NULL};
  if (nt > 1) {
    sema_error(s, e->span, "E0201",
               "builtin '%s' takes at most 1 type argument", name);
    return NULL;
  }
  for (size_t i = 0; i < nt; i++) {
    targs[i] = sema_resolve_type(s, e->as.call.type_args[i]);
    if (targs[i] == NULL) {
      return NULL;
    }
  }
  LangType *b = sema_prim(s, LANG_TYPE_BOOL);
  LangType *i64 = sema_prim(s, LANG_TYPE_I64);
  LangType *u64 = sema_prim(s, LANG_TYPE_U64);
  if (strcmp(name, "chan_new") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'chan_new' expects 1 argument");
      return NULL;
    }
    LangType *cap = check_expr(s, e->as.call.args[0], NULL);
    if (cap == NULL) {
      return NULL;
    }
    if (!sema_type_is_integer_kind(cap)) {
      sema_error(s, e->as.call.args[0]->span, "E0200",
                 "channel capacity must be an integer");
      return NULL;
    }
    LangType *elem = nt == 1 ? targs[0] : NULL;
    if (elem == NULL) {
      LangBuiltinGeneric bg = LANG_BG_NONE;
      if (lang_type_is_builtin_generic(expected, &bg) &&
          bg == LANG_BG_CHAN && expected->n_generic_args == 1) {
        elem = expected->generic_args[0];
      }
    }
    if (elem == NULL) {
      sema_error(s, e->span, "E0201",
                 "cannot infer channel element type; write chan_new[T](cap) "
                 "or annotate the destination type");
      return NULL;
    }
    if (!sema_type_is_send(s, elem, 0)) {
      char eb[128];
      lang_type_format(elem, eb, sizeof(eb));
      sema_error(s, e->span, "E0200",
                 "channel element type '%s' does not satisfy Send", eb);
      return NULL;
    }
    if (!sema_type_is_chan_elem(s, elem)) {
      char eb[128];
      lang_type_format(elem, eb, sizeof(eb));
      sema_error(s, e->span, "E0200",
                 "channel element type '%s' must satisfy Send and be "
                 "non-void", eb);
      return NULL;
    }
    return sema_special_named(s, "chan", elem, e->span);
  }
  if (strcmp(name, "chan_send") == 0 || strcmp(name, "chan_try_send") == 0) {
    if (n != 2) {
      sema_error(s, e->span, "E0201", "'%s' expects 2 arguments", name);
      return NULL;
    }
    LangType *ct = check_expr(s, e->as.call.args[0], NULL);
    if (ct == NULL) {
      return NULL;
    }
    LangType *elem = sema_special_arg(s, ct, LANG_BG_CHAN, name,
                                      e->as.call.args[0]->span);
    if (elem == NULL) {
      return NULL;
    }
    LangType *vt = check_expr(s, e->as.call.args[1], elem);
    if (vt == NULL) {
      return NULL;
    }
    if (!sema_check_expected(s, elem, vt, e->as.call.args[1]->span,
                             "channel value type mismatch")) {
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "chan_send_timeout") == 0) {
    if (n != 3) {
      sema_error(s, e->span, "E0201", "'chan_send_timeout' expects 3 arguments");
      return NULL;
    }
    LangType *ct = check_expr(s, e->as.call.args[0], NULL);
    if (ct == NULL) {
      return NULL;
    }
    LangType *elem = sema_special_arg(s, ct, LANG_BG_CHAN, name,
                                      e->as.call.args[0]->span);
    if (elem == NULL) {
      return NULL;
    }
    LangType *vt = check_expr(s, e->as.call.args[1], elem);
    if (vt == NULL || !sema_check_expected(s, elem, vt,
                                           e->as.call.args[1]->span,
                                           "channel value type mismatch")) {
      return NULL;
    }
    LangType *nt85 = check_expr(s, e->as.call.args[2], i64);
    if (nt85 == NULL) {
      return NULL;
    }
    if (!sema_type_is_integer_kind(nt85)) {
      sema_error(s, e->as.call.args[2]->span, "E0200",
                 "timeout must be an integer nanosecond value");
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "chan_recv") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'chan_recv' expects 1 argument");
      return NULL;
    }
    LangType *ct = check_expr(s, e->as.call.args[0], NULL);
    if (ct == NULL) {
      return NULL;
    }
    return sema_special_arg(s, ct, LANG_BG_CHAN, name,
                            e->as.call.args[0]->span);
  }
  if (strcmp(name, "chan_try_recv") == 0 ||
      strcmp(name, "chan_recv_timeout") == 0) {
    int timed = strcmp(name, "chan_recv_timeout") == 0;
    size_t wantn = timed ? 3u : 2u;
    if (n != wantn) {
      sema_error(s, e->span, "E0201", "'%s' expects %zu arguments", name,
                 wantn);
      return NULL;
    }
    LangType *ct = check_expr(s, e->as.call.args[0], NULL);
    if (ct == NULL) {
      return NULL;
    }
    LangType *elem = sema_special_arg(s, ct, LANG_BG_CHAN, name,
                                      e->as.call.args[0]->span);
    if (elem == NULL) {
      return NULL;
    }
    size_t out_idx = timed ? 2u : 1u;
    if (timed) {
      LangType *tt = check_expr(s, e->as.call.args[1], i64);
      if (tt == NULL) {
        return NULL;
      }
      if (!sema_type_is_integer_kind(tt)) {
        sema_error(s, e->as.call.args[1]->span, "E0200",
                   "timeout must be an integer nanosecond value");
        return NULL;
      }
    }
    LangExpr *out = e->as.call.args[out_idx];
    if (out->kind != LANG_EXPR_IDENT) {
      sema_error(s, out->span, "E0200",
                 "'%s' output argument must be a variable name", name);
      return NULL;
    }
    SemaSymbol *osym = find_value_symbol(s, out->as.ident.name);
    if (osym == NULL || osym->kind != SYM_VAR) {
      sema_error(s, out->span, "E0200",
                 "'%s' output argument '%s' must be a local variable", name,
                 out->as.ident.name);
      return NULL;
    }
    LangType *ot = out->type != NULL ? out->type : osym->type;
    out->type = ot;
    if (ot == NULL ||
        !sema_check_expected(s, elem, ot, out->span,
                             "receive destination type mismatch")) {
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "chan_close") == 0 || strcmp(name, "chan_destroy") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'%s' expects 1 argument", name);
      return NULL;
    }
    LangType *ct = check_expr(s, e->as.call.args[0], NULL);
    if (ct == NULL) {
      return NULL;
    }
    if (sema_special_arg(s, ct, LANG_BG_CHAN, name,
                         e->as.call.args[0]->span) == NULL) {
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "mutex_new") == 0 || strcmp(name, "rwlock_new") == 0) {
    if (n > 1) {
      sema_error(s, e->span, "E0201", "'%s' expects 0 or 1 argument", name);
      return NULL;
    }
    int is_mutex = strcmp(name, "mutex_new") == 0;
    LangType *payload = nt == 1 ? targs[0] : NULL;
    if (payload == NULL) {
      LangBuiltinGeneric bg = LANG_BG_NONE;
      if (lang_type_is_builtin_generic(expected, &bg) &&
          bg == (is_mutex ? LANG_BG_MUTEX : LANG_BG_RWLOCK) &&
          expected->n_generic_args == 1) {
        payload = expected->generic_args[0];
      }
    }
    if (payload == NULL) {
      sema_error(s, e->span, "E0201",
                 "cannot infer payload type for '%s'; write %s[T]() or "
                 "annotate the destination type",
                 name, is_mutex ? "mutex_new" : "rwlock_new");
      return NULL;
    }
    if (!sema_type_is_send(s, payload, 0)) {
      char pb[128];
      lang_type_format(payload, pb, sizeof(pb));
      sema_error(s, e->span, "E0200",
                 "payload type '%s' does not satisfy Send", pb);
      return NULL;
    }
    if (!is_mutex && !sema_type_is_share(s, payload, 0)) {
      char pb[128];
      lang_type_format(payload, pb, sizeof(pb));
      sema_error(s, e->span, "E0200",
                 "payload type '%s' does not satisfy Share", pb);
      return NULL;
    }
    if (!(sema_type_is_integer_kind(payload) ||
          payload->kind == LANG_TYPE_BOOL)) {
      char pb[128];
      lang_type_format(payload, pb, sizeof(pb));
      sema_error(s, e->span, "E0200",
                 "unsupported %s payload type '%s'; only integer and bool "
                 "scalar payloads are supported",
                 is_mutex ? "mutex" : "rwlock", pb);
      return NULL;
    }
    if (n == 1) {
      LangType *init = check_expr(s, e->as.call.args[0], payload);
      if (init == NULL) {
        return NULL;
      }
      if (!sema_check_expected(s, payload, init,
                               e->as.call.args[0]->span,
                               "lock payload initializer type mismatch")) {
        return NULL;
      }
    }
    return sema_special_named(s, is_mutex ? "mutex" : "rwlock", payload,
                              e->span);
  }
  if (strcmp(name, "mutex_get") == 0 || strcmp(name, "mutex_set") == 0 ||
      strcmp(name, "rwlock_get") == 0 || strcmp(name, "rwlock_set") == 0) {
    int is_mutex = strncmp(name, "mutex_", 6) == 0;
    int is_get = strstr(name, "_get") != NULL;
    if (n != 2) {
      sema_error(s, e->span, "E0201", "'%s' expects 2 arguments", name);
      return NULL;
    }
    LangType *ht = check_expr(s, e->as.call.args[0], NULL);
    if (ht == NULL) {
      return NULL;
    }
    LangType *payload = sema_special_arg(
        s, ht, is_mutex ? LANG_BG_MUTEX : LANG_BG_RWLOCK, name,
        e->as.call.args[0]->span);
    if (payload == NULL) {
      return NULL;
    }
    if (is_get) {
      LangExpr *out = e->as.call.args[1];
      if (out->kind != LANG_EXPR_IDENT) {
        sema_error(s, out->span, "E0200",
                   "'%s' output argument must be a variable name", name);
        return NULL;
      }
      SemaSymbol *osym = find_value_symbol(s, out->as.ident.name);
      if (osym == NULL || osym->kind != SYM_VAR) {
        sema_error(s, out->span, "E0200",
                   "'%s' output argument '%s' must be a local variable",
                   name, out->as.ident.name);
        return NULL;
      }
      LangType *ot = out->type != NULL ? out->type : osym->type;
      out->type = ot;
      if (ot == NULL ||
          !sema_check_expected(s, payload, ot, out->span,
                               "lock payload destination type mismatch")) {
        return NULL;
      }
    } else {
      LangType *vt = check_expr(s, e->as.call.args[1], payload);
      if (vt == NULL ||
          !sema_check_expected(s, payload, vt, e->as.call.args[1]->span,
                               "lock payload value type mismatch")) {
        return NULL;
      }
    }
    return b;
  }
  if (strcmp(name, "mutex_guard_lock") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201",
                 "'mutex_guard_lock' expects 1 argument");
      return NULL;
    }
    LangType *mt = check_expr(s, e->as.call.args[0], NULL);
    if (mt == NULL) {
      return NULL;
    }
    LangType *payload = sema_special_arg(s, mt, LANG_BG_MUTEX, name,
                                         e->as.call.args[0]->span);
    if (payload == NULL) {
      return NULL;
    }
    return sema_special_named(s, "MutexGuard", payload, e->span);
  }
  if (strcmp(name, "rwlock_read_guard") == 0 ||
      strcmp(name, "rwlock_write_guard") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'%s' expects 1 argument", name);
      return NULL;
    }
    LangType *rt = check_expr(s, e->as.call.args[0], NULL);
    if (rt == NULL) {
      return NULL;
    }
    LangType *payload = sema_special_arg(s, rt, LANG_BG_RWLOCK, name,
                                         e->as.call.args[0]->span);
    if (payload == NULL) {
      return NULL;
    }
    return sema_special_named(s, "RwLockGuard", payload, e->span);
  }
  if (strcmp(name, "mutex_guard_get") == 0 ||
      strcmp(name, "mutex_guard_set") == 0 ||
      strcmp(name, "rwlock_guard_get") == 0 ||
      strcmp(name, "rwlock_guard_set") == 0) {
    int is_mutex = strncmp(name, "mutex_", 6) == 0;
    int is_get = strstr(name, "_get") != NULL;
    if (n != 2) {
      sema_error(s, e->span, "E0201", "'%s' expects 2 arguments", name);
      return NULL;
    }
    LangType *gt = check_expr(s, e->as.call.args[0], NULL);
    if (gt == NULL) {
      return NULL;
    }
    LangType *payload = sema_special_arg(
        s, gt,
        is_mutex ? LANG_BG_MUTEX_GUARD : LANG_BG_RWLOCK_GUARD, name,
        e->as.call.args[0]->span);
    if (payload == NULL) {
      return NULL;
    }
    if (e->as.call.args[0]->kind != LANG_EXPR_IDENT) {
      sema_error(s, e->as.call.args[0]->span, "E0200",
                 "'%s' first argument must be a guard local variable",
                 name);
      return NULL;
    }
    if (is_get) {
      LangExpr *out = e->as.call.args[1];
      if (out->kind != LANG_EXPR_IDENT) {
        sema_error(s, out->span, "E0200",
                   "'%s' output argument must be a variable name", name);
        return NULL;
      }
      SemaSymbol *osym = find_value_symbol(s, out->as.ident.name);
      if (osym == NULL || osym->kind != SYM_VAR) {
        sema_error(s, out->span, "E0200",
                   "'%s' output argument '%s' must be a local variable",
                   name, out->as.ident.name);
        return NULL;
      }
      LangType *ot = out->type != NULL ? out->type : osym->type;
      out->type = ot;
      if (ot == NULL ||
          !sema_check_expected(s, payload, ot, out->span,
                               "guard payload destination type mismatch")) {
        return NULL;
      }
    } else {
      LangType *vt = check_expr(s, e->as.call.args[1], payload);
      if (vt == NULL ||
          !sema_check_expected(s, payload, vt, e->as.call.args[1]->span,
                               "guard payload value type mismatch")) {
        return NULL;
      }
    }
    return b;
  }
  if (strcmp(name, "mutex_guard_unlock") == 0 ||
      strcmp(name, "rwlock_guard_unlock") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'%s' expects 1 argument", name);
      return NULL;
    }
    LangType *gt = check_expr(s, e->as.call.args[0], NULL);
    if (gt == NULL) {
      return NULL;
    }
    int is_mutex = strcmp(name, "mutex_guard_unlock") == 0;
    if (sema_special_arg(s, gt,
                         is_mutex ? LANG_BG_MUTEX_GUARD
                                  : LANG_BG_RWLOCK_GUARD,
                         name, e->as.call.args[0]->span) == NULL) {
      return NULL;
    }
    if (e->as.call.args[0]->kind != LANG_EXPR_IDENT) {
      sema_error(s, e->as.call.args[0]->span, "E0200",
                 "'%s' argument must be a guard local variable", name);
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "mutex_lock") == 0 || strcmp(name, "mutex_trylock") == 0 ||
      strcmp(name, "mutex_unlock") == 0 ||
      strcmp(name, "mutex_destroy") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'%s' expects 1 argument", name);
      return NULL;
    }
    LangType *mt = check_expr(s, e->as.call.args[0], NULL);
    if (mt == NULL) {
      return NULL;
    }
    if (sema_special_arg(s, mt, LANG_BG_MUTEX, name,
                         e->as.call.args[0]->span) == NULL) {
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "mutex_lock_timeout") == 0) {
    if (n != 2) {
      sema_error(s, e->span, "E0201", "'mutex_lock_timeout' expects 2 arguments");
      return NULL;
    }
    LangType *mt = check_expr(s, e->as.call.args[0], NULL);
    if (mt == NULL || sema_special_arg(s, mt, LANG_BG_MUTEX, name,
                                       e->as.call.args[0]->span) == NULL) {
      return NULL;
    }
    LangType *tt = check_expr(s, e->as.call.args[1], i64);
    if (tt == NULL) {
      return NULL;
    }
    if (!sema_type_is_integer_kind(tt)) {
      sema_error(s, e->as.call.args[1]->span, "E0200",
                 "timeout must be an integer nanosecond value");
      return NULL;
    }
    return b;
  }
  if (strncmp(name, "rwlock_", 7) == 0) {
    int timed = strstr(name, "_timeout") != NULL;
    size_t wantn = timed ? 2u : 1u;
    if (n != wantn) {
      sema_error(s, e->span, "E0201", "'%s' expects %zu argument(s)", name,
                 wantn);
      return NULL;
    }
    LangType *rt = check_expr(s, e->as.call.args[0], NULL);
    if (rt == NULL || sema_special_arg(s, rt, LANG_BG_RWLOCK, name,
                                       e->as.call.args[0]->span) == NULL) {
      return NULL;
    }
    if (timed) {
      LangType *tt = check_expr(s, e->as.call.args[1], i64);
      if (tt == NULL) {
        return NULL;
      }
      if (!sema_type_is_integer_kind(tt)) {
        sema_error(s, e->as.call.args[1]->span, "E0200",
                   "timeout must be an integer nanosecond value");
        return NULL;
      }
    }
    return b;
  }
  if (strcmp(name, "atomic_new") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'atomic_new' expects 1 argument");
      return NULL;
    }
    LangType *payload = nt == 1 ? targs[0] : NULL;
    if (payload == NULL) {
      LangBuiltinGeneric bg = LANG_BG_NONE;
      if (lang_type_is_builtin_generic(expected, &bg) &&
          bg == LANG_BG_ATOMIC && expected->n_generic_args == 1) {
        payload = expected->generic_args[0];
      }
    }
    LangType *init = check_expr(s, e->as.call.args[0], payload);
    if (init == NULL) {
      return NULL;
    }
    if (payload == NULL) {
      payload = init;
    } else if (!sema_check_expected(s, payload, init,
                                    e->as.call.args[0]->span,
                                    "atomic initializer type mismatch")) {
      return NULL;
    }
    if (!sema_type_is_integer_kind(payload) &&
        payload->kind != LANG_TYPE_BOOL) {
      char pb[128];
      lang_type_format(payload, pb, sizeof(pb));
      sema_error(s, e->span, "E0200",
                 "atomic[T] requires an integer or bool payload, found '%s'",
                 pb);
      return NULL;
    }
    return sema_special_named(s, "atomic", payload, e->span);
  }
  if (strcmp(name, "atomic_load") == 0 ||
      strcmp(name, "atomic_store") == 0 ||
      strcmp(name, "atomic_swap") == 0 ||
      strcmp(name, "atomic_fetch_add") == 0 ||
      strcmp(name, "atomic_fetch_sub") == 0 ||
      strcmp(name, "atomic_fetch_and") == 0 ||
      strcmp(name, "atomic_fetch_or") == 0 ||
      strcmp(name, "atomic_fetch_xor") == 0 ||
      strcmp(name, "atomic_cas") == 0) {
    int is_load = strcmp(name, "atomic_load") == 0;
    int is_cas = strcmp(name, "atomic_cas") == 0;
    size_t wantn = is_load ? 2u : (is_cas ? 4u : 3u);
    if (n != wantn) {
      sema_error(s, e->span, "E0201", "'%s' expects %zu arguments", name,
                 wantn);
      return NULL;
    }
    LangType *at = check_expr(s, e->as.call.args[0], NULL);
    if (at == NULL) {
      return NULL;
    }
    LangType *payload = sema_special_arg(s, at, LANG_BG_ATOMIC, name,
                                         e->as.call.args[0]->span);
    if (payload == NULL) {
      return NULL;
    }
    if (!is_load) {
      size_t vstart = 1;
      size_t vend = is_cas ? 3u : 2u;
      for (size_t i = vstart; i < vend; i++) {
        LangType *vt = check_expr(s, e->as.call.args[i], payload);
        if (vt == NULL ||
            !sema_check_expected(s, payload, vt, e->as.call.args[i]->span,
                                 "atomic value type mismatch")) {
          return NULL;
        }
      }
    }
    LangType *ord = check_expr(s, e->as.call.args[wantn - 1u], i64);
    if (ord == NULL) {
      return NULL;
    }
    if (!sema_type_is_integer_kind(ord)) {
      sema_error(s, e->as.call.args[wantn - 1u]->span, "E0200",
                 "atomic ordering must be an integer (0=Relaxed, 1=Acquire, "
                 "2=Release, 3=AcqRel, 4=SeqCst)");
      return NULL;
    }
    if (is_load) {
      return payload;
    }
    if (strcmp(name, "atomic_store") == 0) {
      return b;
    }
    return payload;
  }
  if (strcmp(name, "join") == 0 || strcmp(name, "cancel") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'%s' expects 1 argument", name);
      return NULL;
    }
    LangType *tt = check_expr(s, e->as.call.args[0], NULL);
    if (tt == NULL) {
      return NULL;
    }
    if (sema_special_arg(s, tt, LANG_BG_TASK, name,
                         e->as.call.args[0]->span) == NULL) {
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "join_timeout") == 0) {
    if (n != 2) {
      sema_error(s, e->span, "E0201", "'join_timeout' expects 2 arguments");
      return NULL;
    }
    LangType *tt = check_expr(s, e->as.call.args[0], NULL);
    if (tt == NULL || sema_special_arg(s, tt, LANG_BG_TASK, name,
                                       e->as.call.args[0]->span) == NULL) {
      return NULL;
    }
    LangType *nt85 = check_expr(s, e->as.call.args[1], i64);
    if (nt85 == NULL) {
      return NULL;
    }
    if (!sema_type_is_integer_kind(nt85)) {
      sema_error(s, e->as.call.args[1]->span, "E0200",
                 "timeout must be an integer nanosecond value");
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "join_value") == 0 ||
      strcmp(name, "join_timeout_value") == 0) {
    int timed = strcmp(name, "join_timeout_value") == 0;
    size_t wantn = timed ? 3u : 2u;
    if (n != wantn) {
      sema_error(s, e->span, "E0201", "'%s' expects %zu arguments", name,
                 wantn);
      return NULL;
    }
    LangType *tt = check_expr(s, e->as.call.args[0], NULL);
    if (tt == NULL) {
      return NULL;
    }
    LangType *payload = sema_special_arg(s, tt, LANG_BG_TASK, name,
                                         e->as.call.args[0]->span);
    if (payload == NULL) {
      return NULL;
    }
    if (timed) {
      LangType *ntv = check_expr(s, e->as.call.args[1], i64);
      if (ntv == NULL) {
        return NULL;
      }
      if (!sema_type_is_integer_kind(ntv)) {
        sema_error(s, e->as.call.args[1]->span, "E0200",
                   "timeout must be an integer nanosecond value");
        return NULL;
      }
    }
    size_t out_idx = timed ? 2u : 1u;
    LangExpr *out = e->as.call.args[out_idx];
    if (out->kind != LANG_EXPR_IDENT) {
      sema_error(s, out->span, "E0200",
                 "'%s' output argument must be a variable name", name);
      return NULL;
    }
    SemaSymbol *osym = find_value_symbol(s, out->as.ident.name);
    if (osym == NULL || osym->kind != SYM_VAR) {
      sema_error(s, out->span, "E0200",
                 "'%s' output argument '%s' must be a local variable", name,
                 out->as.ident.name);
      return NULL;
    }
    LangType *ot = out->type != NULL ? out->type : osym->type;
    out->type = ot;
    if (ot == NULL ||
        !sema_check_expected(s, payload, ot, out->span,
                             "task result destination type mismatch")) {
      return NULL;
    }
    if (!sema_type_is_chan_elem(s, payload)) {
      char pb[128];
      lang_type_format(payload, pb, sizeof(pb));
      sema_error(s, e->span, "E0200",
                 "task result type '%s' cannot be transferred; join_value "
                 "requires a non-void Send result", pb);
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "timer_arm") == 0 || strcmp(name, "timer_cancel") == 0 ||
      strcmp(name, "timer_destroy") == 0 ||
      strcmp(name, "timer_join") == 0 ||
      strcmp(name, "timer_join_timeout") == 0) {
    int is_arm = strcmp(name, "timer_arm") == 0;
    int is_join_timeout = strcmp(name, "timer_join_timeout") == 0;
    size_t wantn = (is_arm || is_join_timeout) ? 2u : 1u;
    if (n != wantn) {
      sema_error(s, e->span, "E0201", "'%s' expects %zu arguments", name,
                 wantn);
      return NULL;
    }
    LangType *tt = check_expr(s, e->as.call.args[0], NULL);
    if (tt == NULL) {
      return NULL;
    }
    if (!lang_type_is_timer(tt)) {
      sema_error(s, e->as.call.args[0]->span, "E0200",
                 "builtin '%s' expects a Timer handle", name);
      return NULL;
    }
    if (is_arm || is_join_timeout) {
      LangType *dt = check_expr(s, e->as.call.args[1], i64);
      if (dt == NULL) {
        return NULL;
      }
      if (!sema_type_is_integer_kind(dt)) {
        sema_error(s, e->as.call.args[1]->span, "E0200",
                   "%s must be an integer nanosecond value",
                   is_arm ? "timer delay" : "timer join timeout");
        return NULL;
      }
    }
    return b;
  }
  if (strcmp(name, "task_cancelled") == 0 || strcmp(name, "task_yield") == 0) {
    if (n != 0) {
      sema_error(s, e->span, "E0201", "'%s' expects no arguments", name);
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "sleep_ns") == 0) {
    if (n != 1) {
      sema_error(s, e->span, "E0201", "'sleep_ns' expects 1 argument");
      return NULL;
    }
    LangType *tt = check_expr(s, e->as.call.args[0], i64);
    if (tt == NULL) {
      return NULL;
    }
    if (!sema_type_is_integer_kind(tt)) {
      sema_error(s, e->as.call.args[0]->span, "E0200",
                 "sleep duration must be an integer nanosecond value");
      return NULL;
    }
    return b;
  }
  if (strcmp(name, "monotonic_ns") == 0) {
    if (n != 0) {
      sema_error(s, e->span, "E0201", "'monotonic_ns' expects no arguments");
      return NULL;
    }
    (void)u64;
    return i64;
  }
  return NULL;
}

/* Copy a method item substituting impl-level generic parameters and
 * associated-type bindings so the checker sees concrete signature types. */
static LangItem *sema_impl_method_view(Sema *s, LangItem *impl,
                                       LangItem *mi, LangType **iargs,
                                       size_t ni) {
  LangItem *view = (LangItem *)sema_alloc(s, sizeof(LangItem));
  if (view == NULL) {
    return NULL;
  }
  *view = *mi;
  view->as.fn.params = mi->as.fn.params;
  if (mi->as.fn.n_params > 0 && mi->as.fn.params != NULL) {
    LangParam *ps = (LangParam *)sema_alloc(
        s, sizeof(LangParam) * mi->as.fn.n_params);
    if (ps == NULL) {
      return NULL;
    }
    for (size_t p = 0; p < mi->as.fn.n_params; p++) {
      ps[p] = mi->as.fn.params[p];
      if (ps[p].type != NULL && ni > 0) {
        ps[p].type = sema_subst_type(s, ps[p].type, impl, iargs, ni, 0);
      }
    }
    view->as.fn.params = ps;
  }
  if (view->as.fn.return_type != NULL && ni > 0) {
    view->as.fn.return_type =
        sema_subst_type(s, view->as.fn.return_type, impl, iargs, ni, 0);
  }
  return view;
}

static const LangItem *sema_find_impl_method(Sema *s, const LangType *recv,
                                             const char *name,
                                             int *out_ambiguous) {
  if (out_ambiguous != NULL) {
    *out_ambiguous = 0;
  }
  /* Track the best (highest-specificity) matching impl per trait name so that
   * a concrete or parameterized impl cleanly specializes a blanket impl of the
   * same trait, while distinct traits providing the same method name remain
   * ambiguous. */
  typedef struct TraitBest {
    const char *trait_name;
    const LangItem *method_view;
    int spec;
    int is_mono;
    int tied;
  } TraitBest;
  TraitBest bests[16];
  size_t n_bests = 0;

  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") == 0) {
      continue;
    }
    if (it->as.methods.for_type == NULL) {
      continue;
    }
    LangType **iargs = NULL;
    size_t ni = it->n_generics;
    if (ni > 0) {
      iargs = (LangType **)calloc(ni, sizeof(LangType *));
      if (iargs == NULL) {
        return NULL;
      }
      if (!sema_unify_pattern(s, it->as.methods.for_type, recv, it, iargs,
                              ni)) {
        free(iargs);
        continue;
      }
      int complete = 1;
      for (size_t k = 0; k < ni; k++) {
        if (iargs[k] == NULL) {
          complete = 0;
          break;
        }
      }
      if (!complete) {
        free(iargs);
        continue;
      }
    } else if (!sema_type_equal(it->as.methods.for_type, recv)) {
      continue;
    }
    int spec = sema_impl_specificity(it);
    for (size_t m = 0; m < it->as.methods.n_methods; m++) {
      LangItem *mi = it->as.methods.methods[m];
      if (mi == NULL || mi->kind != LANG_ITEM_FN || mi->name == NULL ||
          strcmp(mi->name, name) != 0 || !sema_method_has_self(mi)) {
        continue;
      }
      const LangItem *view =
          ni > 0 ? sema_impl_method_view(s, it, mi, iargs, ni) : mi;
      size_t slot = n_bests;
      for (size_t b = 0; b < n_bests; b++) {
        if (strcmp(bests[b].trait_name, it->name) == 0) {
          slot = b;
          break;
        }
      }
      if (slot == n_bests) {
        if (n_bests < sizeof(bests) / sizeof(bests[0])) {
          bests[n_bests].trait_name = it->name;
          bests[n_bests].method_view = view;
          bests[n_bests].spec = spec;
          bests[n_bests].is_mono = it->is_mono_instance;
          bests[n_bests].tied = 0;
          n_bests++;
        }
      } else if (spec > bests[slot].spec) {
        bests[slot].method_view = view;
        bests[slot].spec = spec;
        bests[slot].is_mono = it->is_mono_instance;
        bests[slot].tied = 0;
      } else if (spec == bests[slot].spec) {
        if (it->is_mono_instance && !bests[slot].is_mono) {
          /* Mono specialization of a generic template: non-mono concrete wins. */
        } else if (!it->is_mono_instance && bests[slot].is_mono) {
          bests[slot].method_view = view;
          bests[slot].is_mono = 0;
        } else {
          bests[slot].tied = 1;
        }
      }
    }
    free(iargs);
  }
  if (n_bests == 0) {
    return NULL;
  }
  if (n_bests > 1 || bests[0].tied) {
    if (out_ambiguous != NULL) {
      *out_ambiguous = 1;
    }
    return NULL;
  }
  return bests[0].method_view;
}

/* Map bare associated-type names in a trait method signature to the
 * projection rooted at a generic receiver parameter (`U::Assoc`). */
static LangType *sema_project_method_type(Sema *s, LangType *t,
                                          LangItem *trait,
                                          const char *recv_name,
                                          unsigned depth) {
  if (t == NULL || trait == NULL || recv_name == NULL || depth > 32u) {
    return t;
  }
  if (t->kind == LANG_TYPE_NAMED && t->path.count == 1 &&
      t->path.parts != NULL && t->path.parts[0] != NULL &&
      t->n_generic_args == 0) {
    for (size_t i = 0; i < trait->as.methods.n_assoc; i++) {
      if (trait->as.methods.assoc[i].name != NULL &&
          strcmp(trait->as.methods.assoc[i].name, t->path.parts[0]) == 0) {
        LangType *nt = sema_copy_type(s, t);
        if (nt == NULL) {
          return NULL;
        }
        const char **parts =
            (const char **)sema_alloc(s, 2u * sizeof(const char *));
        if (parts == NULL) {
          return NULL;
        }
        parts[0] = recv_name;
        parts[1] = t->path.parts[0];
        nt->path.parts = parts;
        nt->path.count = 2;
        return nt;
      }
    }
    return t;
  }
  if (t->kind == LANG_TYPE_NAMED && t->n_generic_args > 0) {
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    LangType **args = (LangType **)sema_alloc(
        s, sizeof(LangType *) * t->n_generic_args);
    if (args == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < t->n_generic_args; i++) {
      args[i] = sema_project_method_type(s, t->generic_args[i], trait,
                                         recv_name, depth + 1u);
      if (args[i] == NULL) {
        return NULL;
      }
    }
    c->generic_args = args;
    return c;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    LangType *elem = sema_project_method_type(s, t->elem, trait, recv_name,
                                              depth + 1u);
    if (elem == NULL) {
      return NULL;
    }
    if (elem == t->elem) {
      return t;
    }
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    c->elem = elem;
    return c;
  }
  if (t->kind == LANG_TYPE_FN) {
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    if (t->n_param_types > 0) {
      LangType **ps = (LangType **)sema_alloc(
          s, sizeof(LangType *) * t->n_param_types);
      if (ps == NULL) {
        return NULL;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        ps[i] = sema_project_method_type(s, t->param_types[i], trait,
                                         recv_name, depth + 1u);
        if (ps[i] == NULL) {
          return NULL;
        }
      }
      c->param_types = ps;
    }
    if (t->return_type != NULL) {
      c->return_type = sema_project_method_type(
          s, t->return_type, trait, recv_name, depth + 1u);
      if (c->return_type == NULL) {
        return NULL;
      }
    }
    return c;
  }
  return t;
}

static LangType *sema_check_method_args(Sema *s, LangExpr *e,
                                        const LangItem *mi,
                                        LangType *expected) {
  size_t start = sema_method_has_self(mi) ? 1u : 0u;
  size_t expected_n = mi->as.fn.n_params - start;
  if (e->as.call.n_args != expected_n) {
    sema_error(s, e->span, "E0201",
               "method '%s' expects %zu argument(s), got %zu",
               mi->name != NULL ? mi->name : "?", expected_n,
               e->as.call.n_args);
    return NULL;
  }
  size_t ng = mi->n_generics;
  LangType **margs = NULL;
  if (ng == 0 && e->as.call.n_type_args > 0) {
    sema_error(s, e->span, "E0201",
               "method '%s' takes no type arguments",
               mi->name != NULL ? mi->name : "?");
    return NULL;
  }
  if (ng > 0) {
    if (e->as.call.n_type_args == ng && e->as.call.type_args != NULL) {
      margs = (LangType **)calloc(ng, sizeof(LangType *));
      if (margs == NULL) {
        sema_oom(s);
        return NULL;
      }
      for (size_t i = 0; i < ng; i++) {
        margs[i] = sema_resolve_type(s, e->as.call.type_args[i]);
        if (margs[i] == NULL) {
          free(margs);
          return NULL;
        }
      }
    } else if (e->as.call.n_type_args > 0) {
      sema_error(s, e->span, "E0201",
                 "method '%s' expects %zu type argument(s), got %zu",
                 mi->name != NULL ? mi->name : "?", ng,
                 e->as.call.n_type_args);
      return NULL;
    } else {
      margs = (LangType **)calloc(ng, sizeof(LangType *));
      if (margs == NULL) {
        sema_oom(s);
        return NULL;
      }
    }
  }
  for (size_t i = 0; i < e->as.call.n_args; i++) {
    LangType *pt = mi->as.fn.params[start + i].type;
    LangType *at = check_expr(s, e->as.call.args[i], pt);
    if (at == NULL) {
      free(margs);
      return NULL;
    }
    if (ng > 0) {
      if (pt != NULL) {
        (void)sema_unify_pattern(s, pt, at, mi, margs, ng);
      }
      continue;
    }
    if (pt != NULL && !sema_type_contains_generic(s, pt) &&
        !sema_check_expected(s, pt, at, e->as.call.args[i]->span,
                             "argument type mismatch")) {
      return NULL;
    }
  }
  if (ng > 0) {
    if (expected != NULL && mi->as.fn.return_type != NULL) {
      (void)sema_unify_pattern(s, mi->as.fn.return_type, expected, mi, margs,
                               ng);
    }
    int complete = 1;
    for (size_t i = 0; i < ng; i++) {
      if (margs[i] == NULL) {
        complete = 0;
        break;
      }
    }
    if (!complete) {
      sema_error(s, e->span, "E0201",
                 "cannot infer type arguments for generic method '%s'",
                 mi->name != NULL ? mi->name : "?");
      free(margs);
      return NULL;
    }
    LangItem mitmp = *mi;
    LangType *ret = mi->as.fn.return_type != NULL
                        ? sema_subst_type(s,
                                          sema_copy_type(s,
                                              mi->as.fn.return_type),
                                          &mitmp, margs, ng, 0)
                        : sema_prim(s, LANG_TYPE_VOID);
    LangType **stored = (LangType **)sema_alloc(
        s, sizeof(LangType *) * ng);
    if (stored == NULL) {
      free(margs);
      sema_oom(s);
      return NULL;
    }
    for (size_t i = 0; i < ng; i++) {
      stored[i] = margs[i];
    }
    e->as.call.type_args = stored;
    e->as.call.n_type_args = ng;
    free(margs);
    return ret;
  }
  if (mi->as.fn.return_type == NULL) {
    return sema_prim(s, LANG_TYPE_VOID);
  }
  return mi->as.fn.return_type;
}

static LangType *sema_subst_dyn_assoc(Sema *s, LangType *t,
                                      const LangAssocType *bindings,
                                      size_t n_bindings, unsigned depth) {
  if (t == NULL || n_bindings == 0 || depth > 32u) {
    return t;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if (t->path.count == 1 && t->path.parts != NULL &&
        t->path.parts[0] != NULL && t->n_generic_args == 0 && !t->is_dyn) {
      for (size_t b = 0; b < n_bindings; b++) {
        if (bindings[b].name != NULL &&
            strcmp(bindings[b].name, t->path.parts[0]) == 0 &&
            bindings[b].type != NULL) {
          return bindings[b].type;
        }
      }
      return t;
    }
    if (t->n_generic_args > 0 || t->n_assoc_bindings > 0) {
      LangType *c = sema_copy_type(s, t);
      if (c == NULL) {
        return NULL;
      }
      if (t->n_generic_args > 0) {
        LangType **args = (LangType **)sema_alloc(
            s, sizeof(LangType *) * t->n_generic_args);
        if (args == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < t->n_generic_args; i++) {
          args[i] = sema_subst_dyn_assoc(s, t->generic_args[i], bindings,
                                         n_bindings, depth + 1u);
          if (args[i] == NULL) {
            return NULL;
          }
        }
        c->generic_args = args;
      }
      if (t->n_assoc_bindings > 0) {
        LangAssocType *ab = (LangAssocType *)sema_alloc(
            s, sizeof(LangAssocType) * t->n_assoc_bindings);
        if (ab == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < t->n_assoc_bindings; i++) {
          ab[i] = t->assoc_bindings[i];
          ab[i].type = sema_subst_dyn_assoc(s, t->assoc_bindings[i].type,
                                            bindings, n_bindings, depth + 1u);
          if (ab[i].type == NULL) {
            return NULL;
          }
        }
        c->assoc_bindings = ab;
      }
      return c;
    }
    return t;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    LangType *ne =
        sema_subst_dyn_assoc(s, t->elem, bindings, n_bindings, depth + 1u);
    if (ne == NULL || ne == t->elem) {
      return ne;
    }
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    c->elem = ne;
    return c;
  }
  if (t->kind == LANG_TYPE_FN) {
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    if (t->n_param_types > 0) {
      LangType **ps = (LangType **)sema_alloc(
          s, sizeof(LangType *) * t->n_param_types);
      if (ps == NULL) {
        return NULL;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        ps[i] = sema_subst_dyn_assoc(s, t->param_types[i], bindings, n_bindings,
                                     depth + 1u);
        if (ps[i] == NULL) {
          return NULL;
        }
      }
      c->param_types = ps;
    }
    if (t->return_type != NULL) {
      c->return_type = sema_subst_dyn_assoc(s, t->return_type, bindings,
                                            n_bindings, depth + 1u);
      if (c->return_type == NULL) {
        return NULL;
      }
    }
    return c;
  }
  return t;
}

static LangType *sema_validate_generic_assoc_proj(Sema *s, const char *gname,
                                                  const char *assoc,
                                                  LangSpan span) {
  if (s == NULL || gname == NULL || assoc == NULL) {
    return NULL;
  }
  SemaSymbol *gsym = find_type_symbol(s, gname);
  if (gsym == NULL || gsym->kind != SYM_GENERIC_PARAM || gsym->item == NULL) {
    return NULL;
  }
  LangItem *owner = gsym->item;
  int found = 0;
  int saw_trait = 0;
  for (size_t g = 0; g < owner->n_generics; g++) {
    if (owner->generics[g].name == NULL ||
        strcmp(owner->generics[g].name, gname) != 0) {
      continue;
    }
    for (size_t b = 0; b < owner->generics[g].n_bounds; b++) {
      LangBound *bound = &owner->generics[g].bounds[b];
      const char *tn = sema_bound_trait_name(bound);
      LangItem *trait = sema_find_trait_item(s, tn);
      if (trait == NULL) {
        continue;
      }
      saw_trait = 1;
      if (sema_trait_declares_assoc(s, trait, assoc)) {
        found = 1;
        break;
      }
    }
    break;
  }
  if (!found) {
    if (saw_trait) {
      sema_error(s, span, "E0100",
                 "trait bound on '%s' has no associated type '%s'", gname,
                 assoc);
    } else {
      sema_error(s, span, "E0200",
                 "generic parameter '%s' has no trait bound providing "
                 "associated type '%s'",
                 gname, assoc);
    }
    return NULL;
  }
  LangType *nt = (LangType *)sema_alloc(s, sizeof(LangType));
  if (nt == NULL) {
    return NULL;
  }
  memset(nt, 0, sizeof(*nt));
  nt->kind = LANG_TYPE_NAMED;
  nt->span = span;
  nt->array_len = -1;
  const char **parts = (const char **)sema_alloc(s, 2u * sizeof(const char *));
  if (parts == NULL) {
    return NULL;
  }
  parts[0] = gname;
  parts[1] = assoc;
  nt->path.parts = parts;
  nt->path.count = 2;
  nt->path.span = span;
  return nt;
}

static LangType *sema_make_deferred_type(Sema *s, LangSpan span) {
  LangType *t = (LangType *)sema_alloc(s, sizeof(LangType));
  if (t == NULL) {
    return NULL;
  }
  memset(t, 0, sizeof(*t));
  t->kind = LANG_TYPE_ERROR;
  t->span = span;
  t->array_len = -1;
  t->is_deferred = 1;
  return t;
}

static LangType *sema_check_method_call(Sema *s, LangExpr *e,
                                        LangType *expected) {
  LangExpr *callee = e->as.call.callee;
  LangExpr *base = callee->as.field.base;
  const char *mname = callee->as.field.field;
  LangType *rt = check_expr(s, base, NULL);
  if (rt == NULL) {
    return NULL;
  }
  if (lang_tuple_type_arity(rt) > 0) {
    LangType *ft = check_expr(s, callee, NULL);
    if (ft == NULL) {
      return NULL;
    }
    if (ft->kind == LANG_TYPE_FN) {
      callee->type = ft;
      return sema_check_indirect_call(s, e, ft, expected);
    }
    char tb[128];
    lang_type_format(ft, tb, sizeof(tb));
    sema_error(s, callee->span, "E0200",
               "tuple element of type '%s' is not callable", tb);
    return NULL;
  }
  if (rt->kind == LANG_TYPE_NAMED && rt->path.count == 1 &&
      rt->path.parts != NULL && rt->path.parts[0] != NULL) {
    SemaSymbol *fsym = find_type_symbol(s, rt->path.parts[0]);
    if (fsym != NULL && fsym->kind == SYM_STRUCT && fsym->item != NULL) {
      LangItem *sitem = fsym->item;
      for (size_t i = 0; i < sitem->as.struct_decl.n_fields; i++) {
        if (strcmp(sitem->as.struct_decl.fields[i].name, mname) != 0) {
          continue;
        }
        LangType *ft = sema_subst_type(
            s, sitem->as.struct_decl.fields[i].type, sitem,
            rt->generic_args, rt->n_generic_args, 0);
        if (ft == NULL) {
          return NULL;
        }
        if (ft->kind == LANG_TYPE_FN) {
          callee->type = ft;
          return sema_check_indirect_call(s, e, ft, expected);
        }
        break;
      }
    }
  }
  if (rt->kind == LANG_TYPE_NAMED && rt->path.count == 1 &&
      rt->path.parts != NULL && rt->n_generic_args == 0) {
    SemaSymbol *gs = find_type_symbol(s, rt->path.parts[0]);
    if (gs != NULL && gs->kind == SYM_GENERIC_PARAM && gs->item != NULL) {
      LangItem *owner = gs->item;
      LangItem *found = NULL;
      LangItem *found_trait = NULL;
      LangType **found_args = NULL;
      size_t n_found_args = 0;
      for (size_t g = 0; g < owner->n_generics; g++) {
        if (owner->generics[g].name == NULL ||
            strcmp(owner->generics[g].name, rt->path.parts[0]) != 0) {
          continue;
        }
        for (size_t b = 0; b < owner->generics[g].n_bounds; b++) {
          const LangBound *bound = &owner->generics[g].bounds[b];
          const char *tn = sema_bound_trait_name(bound);
          LangItem *trait = sema_find_trait_item(s, tn);
          if (trait == NULL) {
            continue;
          }
          LangItem *bm = NULL;
          LangType **decl_args = NULL;
          size_t n_decl_args = 0;
          LangItem *decl = sema_trait_find_method_owner(
              s, trait, bound->type_args, bound->n_type_args, mname, &bm,
              &decl_args, &n_decl_args, 0);
          if (decl == NULL || bm == NULL) {
            continue;
          }
          if (found != NULL) {
            int same = bm == found && n_decl_args == n_found_args;
            for (size_t a = 0; same && a < n_decl_args; a++) {
              if (!sema_type_equal(found_args[a], decl_args[a])) {
                same = 0;
              }
            }
            if (!same) {
              sema_error(s, e->span, "E0200",
                         "ambiguous method '%s' on generic parameter '%s'",
                         mname, rt->path.parts[0]);
              return NULL;
            }
          }
          found = bm;
          found_trait = decl;
          found_args = decl_args;
          n_found_args = n_decl_args;
        }
      }
      if (found == NULL && s->cur_impl != NULL &&
          s->cur_impl->name != NULL) {
        LangItem *impl_trait = sema_find_trait_item(s, s->cur_impl->name);
        if (impl_trait != NULL) {
          LangItem *bm = NULL;
          LangType **decl_args = NULL;
          size_t n_decl_args = 0;
          LangItem *decl = sema_trait_find_method_owner(
              s, impl_trait, s->cur_impl->as.methods.trait_args,
              s->cur_impl->as.methods.n_trait_args, mname, &bm, &decl_args,
              &n_decl_args, 0);
          if (decl != NULL && bm != NULL) {
            found = bm;
            found_trait = decl;
            found_args = decl_args;
            n_found_args = n_decl_args;
          }
        }
      }
      if (found == NULL) {
        sema_error(s, e->span, "E0200",
                   "generic parameter '%s' has no trait bound providing "
                   "method '%s'",
                   rt->path.parts[0], mname);
        return NULL;
      }
      const char *recv_generic = rt->path.parts[0];
      if (found_trait != NULL) {
        LangItem *view = (LangItem *)sema_alloc(s, sizeof(LangItem));
        if (view == NULL) {
          return NULL;
        }
        *view = *found;
        if (found->as.fn.n_params > 0 && found->as.fn.params != NULL) {
          LangParam *ps = (LangParam *)sema_alloc(
              s, sizeof(LangParam) * found->as.fn.n_params);
          if (ps == NULL) {
            return NULL;
          }
          for (size_t p = 0; p < found->as.fn.n_params; p++) {
            ps[p] = found->as.fn.params[p];
            if (ps[p].type != NULL) {
              if (n_found_args > 0) {
                ps[p].type = sema_subst_type(
                    s, sema_copy_type(s, ps[p].type), found_trait, found_args,
                    n_found_args, 0);
              }
              ps[p].type = sema_project_method_type(s, ps[p].type, found_trait,
                                                    recv_generic, 0);
            }
          }
          view->as.fn.params = ps;
        }
        if (found->as.fn.return_type != NULL) {
          LangType *rtv = found->as.fn.return_type;
          if (n_found_args > 0) {
            rtv = sema_subst_type(s, sema_copy_type(s, rtv), found_trait,
                                  found_args, n_found_args, 0);
          }
          view->as.fn.return_type = sema_project_method_type(
              s, rtv, found_trait, recv_generic, 0);
        }
        found = view;
      }
      sema_check_call_effects(s, found, callee->span);
      if (s->failed) {
        return NULL;
      }
      return sema_check_method_args(s, e, found, expected);
    }
  }
  if (rt->is_dyn && rt->path.count > 0 && rt->path.parts != NULL) {
    const char *tn = rt->path.parts[rt->path.count - 1u];
    LangItem *trait = sema_find_trait_item(s, tn);
    if (trait == NULL) {
      sema_error(s, e->span, "E0100", "undefined trait '%s'",
                 tn != NULL ? tn : "?");
      return NULL;
    }
    /* Find the method on `trait` or one of its supertraits, tracking the
     * defining trait and its substituted generic arguments. */
    LangItem *owner_trait = trait;
    LangType **owner_args = rt->generic_args;
    size_t n_owner_args = rt->n_generic_args;
    LangItem *tm = NULL;
    for (size_t mi_i = 0; mi_i < trait->as.methods.n_methods; mi_i++) {
      LangItem *cand = trait->as.methods.methods[mi_i];
      if (cand != NULL && cand->kind == LANG_ITEM_FN && cand->name != NULL &&
          strcmp(cand->name, mname) == 0) {
        tm = cand;
        break;
      }
    }
    if (tm == NULL) {
      /* Walk supertraits BFS/DFS up to depth 32. */
      LangItem *stk_t[32];
      LangType **stk_a[32];
      size_t stk_n[32];
      size_t top = 0;
      stk_t[top] = trait;
      stk_a[top] = rt->generic_args;
      stk_n[top] = rt->n_generic_args;
      top++;
      while (top > 0 && tm == NULL) {
        top--;
        LangItem *cur = stk_t[top];
        LangType **ca = stk_a[top];
        size_t cn = stk_n[top];
        for (size_t sb = 0; sb < cur->n_supertraits && tm == NULL; sb++) {
          LangBound *supb = &cur->supertraits[sb];
          const char *sn = sema_bound_trait_name(supb);
          LangItem *sup = sema_find_trait_item(s, sn);
          if (sup == NULL) {
            continue;
          }
          LangType **sargs = NULL;
          size_t nsargs = supb->n_type_args;
          if (nsargs > 0) {
            sargs = (LangType **)sema_alloc(s, sizeof(LangType *) * nsargs);
            if (sargs == NULL) {
              return NULL;
            }
            for (size_t a = 0; a < nsargs; a++) {
              sargs[a] = sema_subst_type(s, supb->type_args[a], cur, ca, cn, 0);
            }
          }
          for (size_t mi_i = 0; mi_i < sup->as.methods.n_methods; mi_i++) {
            LangItem *cand = sup->as.methods.methods[mi_i];
            if (cand != NULL && cand->kind == LANG_ITEM_FN &&
                cand->name != NULL && strcmp(cand->name, mname) == 0) {
              tm = cand;
              owner_trait = sup;
              owner_args = sargs;
              n_owner_args = nsargs;
              break;
            }
          }
          if (tm == NULL && top < 32u) {
            stk_t[top] = sup;
            stk_a[top] = sargs;
            stk_n[top] = nsargs;
            top++;
          }
        }
      }
    }
    if (tm == NULL) {
      sema_error(s, e->span, "E0100",
                 "trait object '%s' has no method '%s'",
                 tn != NULL ? tn : "?", mname);
      return NULL;
    }
    if (tm->n_generics > 0) {
      sema_error(s, e->span, "E0200",
                 "cannot call generic method '%s' on a trait object", mname);
      return NULL;
    }
    /* Substitute trait generic params and dyn associated-type bindings into
     * the method signature. */
    if (n_owner_args > 0 || rt->n_assoc_bindings > 0) {
      LangItem *view = (LangItem *)sema_alloc(s, sizeof(LangItem));
      if (view == NULL) {
        return NULL;
      }
      *view = *tm;
      /* Build a tiny fake impl item carrying trait_args and assoc_bindings so
       * we can reuse sema_subst_type + associated-type replacement cleanly. */
      if (tm->as.fn.n_params > 0 && tm->as.fn.params != NULL) {
        LangParam *ps = (LangParam *)sema_alloc(
            s, sizeof(LangParam) * tm->as.fn.n_params);
        if (ps == NULL) {
          return NULL;
        }
        for (size_t p = 0; p < tm->as.fn.n_params; p++) {
          ps[p] = tm->as.fn.params[p];
          LangType *pt = ps[p].type;
          if (pt != NULL && rt->n_assoc_bindings > 0) {
            pt = sema_subst_dyn_assoc(s, pt, rt->assoc_bindings,
                                      rt->n_assoc_bindings, 0);
          }
          if (pt != NULL && n_owner_args > 0) {
            pt = sema_subst_type(s, pt, owner_trait, owner_args, n_owner_args,
                                 0);
          }
          ps[p].type = pt;
        }
        view->as.fn.params = ps;
      }
      LangType *ret_t = tm->as.fn.return_type;
      if (ret_t != NULL && rt->n_assoc_bindings > 0) {
        ret_t = sema_subst_dyn_assoc(s, ret_t, rt->assoc_bindings,
                                     rt->n_assoc_bindings, 0);
      }
      if (ret_t != NULL && n_owner_args > 0) {
        ret_t = sema_subst_type(s, ret_t, owner_trait, owner_args, n_owner_args,
                                0);
      }
      view->as.fn.return_type = ret_t;
      tm = view;
    }
    sema_check_call_effects(s, tm, callee->span);
    if (s->failed) {
      return NULL;
    }
    return sema_check_method_args(s, e, tm, expected);
  }
  int ambiguous = 0;
  const LangItem *mi = sema_find_impl_method(s, rt, mname, &ambiguous);
  if (ambiguous) {
    char tb[128];
    lang_type_format(rt, tb, sizeof(tb));
    sema_error(s, e->span, "E0200",
               "ambiguous method '%s' for type '%s' (multiple trait impls)",
               mname, tb);
    return NULL;
  }
  if (mi == NULL) {
    char tb[128];
    lang_type_format(rt, tb, sizeof(tb));
    sema_error(s, e->span, "E0100", "no method '%s' for type '%s'", mname,
               tb);
    return NULL;
  }
  sema_check_call_effects(s, mi, callee->span);
  if (s->failed) {
    return NULL;
  }
  return sema_check_method_args(s, e, mi, expected);
}

static const char *binop_symbol(LangBinaryOp op) {
  switch (op) {
    case LANG_BIN_ADD:
      return "+";
    case LANG_BIN_SUB:
      return "-";
    case LANG_BIN_MUL:
      return "*";
    case LANG_BIN_DIV:
      return "/";
    case LANG_BIN_MOD:
      return "%";
    case LANG_BIN_BITAND:
      return "&";
    case LANG_BIN_BITOR:
      return "|";
    case LANG_BIN_BITXOR:
      return "^";
    case LANG_BIN_SHL:
      return "<<";
    case LANG_BIN_SHR:
      return ">>";
    case LANG_BIN_EQ:
      return "==";
    case LANG_BIN_NE:
      return "!=";
    case LANG_BIN_LT:
      return "<";
    case LANG_BIN_LE:
      return "<=";
    case LANG_BIN_GT:
      return ">";
    case LANG_BIN_GE:
      return ">=";
    case LANG_BIN_AND:
      return "&&";
    case LANG_BIN_OR:
      return "||";
  }
  return "?";
}

static int expr_is_int_literal(const LangExpr *e) {
  return e != NULL && e->kind == LANG_EXPR_INT;
}

/* Formatters for interpolated scalars, linked into modules that use `$"..."`.
 * They are ordinary Lang functions, so every backend lowers them through
 * existing IR ops. */
static const char k_interp_helpers[] =
    "fn __lang_fmt_digit(d: u64) -> str {\n"
    "  if d == 1u64 { return \"1\"; }\n"
    "  if d == 2u64 { return \"2\"; }\n"
    "  if d == 3u64 { return \"3\"; }\n"
    "  if d == 4u64 { return \"4\"; }\n"
    "  if d == 5u64 { return \"5\"; }\n"
    "  if d == 6u64 { return \"6\"; }\n"
    "  if d == 7u64 { return \"7\"; }\n"
    "  if d == 8u64 { return \"8\"; }\n"
    "  if d == 9u64 { return \"9\"; }\n"
    "  return \"0\";\n"
    "}\n"
    "fn __lang_fmt_u64(x: u64) -> str {\n"
    "  str out = __lang_fmt_digit(x % 10u64);\n"
    "  u64 n = x / 10u64;\n"
    "  while n > 0u64 {\n"
    "    out = str_concat(__lang_fmt_digit(n % 10u64), out);\n"
    "    n = n / 10u64;\n"
    "  }\n"
    "  return out;\n"
    "}\n"
    "fn __lang_fmt_i64(x: i64) -> str {\n"
    "  if x >= 0i64 { return __lang_fmt_u64(x as u64); }\n"
    "  if x == -9223372036854775807i64 - 1i64 {\n"
    "    return \"-9223372036854775808\";\n"
    "  }\n"
    "  return str_concat(\"-\", __lang_fmt_u64((0i64 - x) as u64));\n"
    "}\n"
    "fn __lang_fmt_bool(b: bool) -> str {\n"
    "  if b { return \"true\"; }\n"
    "  return \"false\";\n"
    "}\n";

static const char k_interp_spec_helpers[] =
    "fn __lang_fmt_radix_digit(d: u64, upper: bool) -> str {\n"
    "  if d < 10u64 { return __lang_fmt_digit(d); }\n"
    "  if upper {\n"
    "    if d == 10u64 { return \"A\"; }\n"
    "    if d == 11u64 { return \"B\"; }\n"
    "    if d == 12u64 { return \"C\"; }\n"
    "    if d == 13u64 { return \"D\"; }\n"
    "    if d == 14u64 { return \"E\"; }\n"
    "    return \"F\";\n"
    "  }\n"
    "  if d == 10u64 { return \"a\"; }\n"
    "  if d == 11u64 { return \"b\"; }\n"
    "  if d == 12u64 { return \"c\"; }\n"
    "  if d == 13u64 { return \"d\"; }\n"
    "  if d == 14u64 { return \"e\"; }\n"
    "  return \"f\";\n"
    "}\n"
    "fn __lang_fmt_radix(x: u64, base: u64, upper: bool) -> str {\n"
    "  if x == 0u64 { return \"0\"; }\n"
    "  str out = \"\";\n"
    "  u64 n = x;\n"
    "  while n > 0u64 {\n"
    "    out = str_concat(__lang_fmt_radix_digit(n % base, upper), out);\n"
    "    n = n / base;\n"
    "  }\n"
    "  return out;\n"
    "}\n"
    "fn __lang_fmt_repeat(s: str, n: i32) -> str {\n"
    "  str out = \"\";\n"
    "  i32 i = 0;\n"
    "  while i < n { out = str_concat(out, s); i = i + 1; }\n"
    "  return out;\n"
    "}\n"
    "fn __lang_fmt_pad(s: str, width: i32, fill: str, align: i32) -> str {\n"
    "  i32 len = str_len(s) as i32;\n"
    "  if len >= width { return s; }\n"
    "  i32 gap = width - len;\n"
    "  if align == 1 { return str_concat(s, __lang_fmt_repeat(fill, gap)); }\n"
    "  if align == 3 {\n"
    "    i32 left = gap / 2;\n"
    "    return str_concat(str_concat(__lang_fmt_repeat(fill, left), s),\n"
    "                      __lang_fmt_repeat(fill, gap - left));\n"
    "  }\n"
    "  return str_concat(__lang_fmt_repeat(fill, gap), s);\n"
    "}\n"
    "fn __lang_fmt_u64_spec(x: u64, base: u64, upper: bool, width: i32,\n"
    "                      zero: bool, align: i32, prec: i32) -> str {\n"
    "  str digits = __lang_fmt_radix(x, base, upper);\n"
    "  i32 dl = str_len(digits) as i32;\n"
    "  while dl < prec { digits = str_concat(\"0\", digits); dl = dl + 1; }\n"
    "  str fill = \" \";\n"
    "  if zero && align == 0 { fill = \"0\"; }\n"
    "  return __lang_fmt_pad(digits, width, fill, align);\n"
    "}\n"
    "fn __lang_fmt_i64_spec(x: i64, base: u64, upper: bool, width: i32,\n"
    "                      zero: bool, align: i32, prec: i32) -> str {\n"
    "  bool neg = x < 0i64;\n"
    "  u64 mag = 0u64;\n"
    "  if neg {\n"
    "    if x == -9223372036854775807i64 - 1i64 { mag = 9223372036854775808u64; }\n"
    "    else { mag = (0i64 - x) as u64; }\n"
    "  } else { mag = x as u64; }\n"
    "  str digits = __lang_fmt_radix(mag, base, upper);\n"
    "  i32 dl = str_len(digits) as i32;\n"
    "  while dl < prec { digits = str_concat(\"0\", digits); dl = dl + 1; }\n"
    "  str sign = \"\";\n"
    "  if neg { sign = \"-\"; }\n"
    "  if zero && align == 0 {\n"
    "    i32 total = dl + str_len(sign) as i32;\n"
    "    i32 k = 0;\n"
    "    while total < width { digits = str_concat(\"0\", digits); total = total + 1; k = k + 1; }\n"
    "    return str_concat(sign, digits);\n"
    "  }\n"
    "  return __lang_fmt_pad(str_concat(sign, digits), width, \" \", align);\n"
    "}\n"
    "fn __lang_fmt_str_spec(s: str, width: i32, align: i32) -> str {\n"
    "  return __lang_fmt_pad(s, width, \" \", align);\n"
    "}\n";

static const char k_interp_float_helpers[] =
    "fn __lang_fmt_f64_is_finite(x: f64) -> bool {\n"
    "  if x != x { return false; }\n"
    "  return x <= 1.7976931348623157e308 && x >= -1.7976931348623157e308;\n"
    "}\n"
    "fn __lang_fmt_trim_frac(s: str, keep: i32) -> str {\n"
    "  str out = \"\";\n"
    "  i32 i = 0;\n"
    "  while i < keep {\n"
    "    i32 d = s[i as usize] as i32 - 48;\n"
    "    out = str_concat(out, __lang_fmt_digit(d as u64));\n"
    "    i = i + 1;\n"
    "  }\n"
    "  return out;\n"
    "}\n"
    "fn __lang_fmt_frac_digits(frac: f64, max_digits: i32) -> str {\n"
    "  str digits = \"\";\n"
    "  i32 keep = 0;\n"
    "  f64 f = frac;\n"
    "  i32 i = 0;\n"
    "  while i < max_digits && f > 0.0 {\n"
    "    f = f * 10.0;\n"
    "    i32 d = f as i32;\n"
    "    if d < 0 { d = 0; }\n"
    "    if d > 9 { d = 9; }\n"
    "    digits = str_concat(digits, __lang_fmt_digit(d as u64));\n"
    "    if d != 0 { keep = i + 1; }\n"
    "    f = f - (d as f64);\n"
    "    i = i + 1;\n"
    "  }\n"
    "  return __lang_fmt_trim_frac(digits, keep);\n"
    "}\n"
    "fn __lang_fmt_sci_mag(ax: f64) -> str {\n"
    "  f64 m = ax;\n"
    "  i32 exp = 0;\n"
    "  while m >= 10.0 { m = m / 10.0; exp = exp + 1; }\n"
    "  while m < 1.0 && m > 0.0 { m = m * 10.0; exp = exp - 1; }\n"
    "  i64 ip = m as i64;\n"
    "  str body = __lang_fmt_u64(ip as u64);\n"
    "  str frac = __lang_fmt_frac_digits(m - (ip as f64), 9);\n"
    "  if frac != \"\" { body = str_concat(body, \".\"); body = str_concat(body, frac); }\n"
    "  body = str_concat(body, \"e\");\n"
    "  if exp < 0 { body = str_concat(body, \"-\"); body = str_concat(body, __lang_fmt_u64((0 - exp) as u64)); }\n"
    "  else { body = str_concat(body, __lang_fmt_u64(exp as u64)); }\n"
    "  return body;\n"
    "}\n"
    "fn __lang_fmt_f64_plain_mag(ax: f64) -> str {\n"
    "  if ax >= 9000000000000000000.0 || (ax > 0.0 && ax < 0.000000001) {\n"
    "    return __lang_fmt_sci_mag(ax);\n"
    "  }\n"
    "  i64 ip = ax as i64;\n"
    "  str body = __lang_fmt_u64(ip as u64);\n"
    "  str frac = __lang_fmt_frac_digits(ax - (ip as f64), 9);\n"
    "  if frac == \"\" { body = str_concat(body, \".0\"); }\n"
    "  else { body = str_concat(body, \".\"); body = str_concat(body, frac); }\n"
    "  return body;\n"
    "}\n"
    "fn __lang_fmt_f64_fixed_mag(ax: f64, d: i32) -> str {\n"
    "  u64 scale = 1u64;\n"
    "  i32 i = 0;\n"
    "  while i < d { scale = scale * 10u64; i = i + 1; }\n"
    "  f64 scaled = ax * (scale as f64);\n"
    "  if scaled >= 9000000000000000000.0 { return __lang_fmt_f64_plain_mag(ax); }\n"
    "  i64 rounded = (scaled + 0.5) as i64;\n"
    "  u64 total = rounded as u64;\n"
    "  u64 ip = total / scale;\n"
    "  u64 fp = total % scale;\n"
    "  str body = __lang_fmt_u64(ip);\n"
    "  if d > 0 {\n"
    "    str frac = __lang_fmt_u64(fp);\n"
    "    while (str_len(frac) as i32) < d { frac = str_concat(\"0\", frac); }\n"
    "    body = str_concat(body, \".\");\n"
    "    body = str_concat(body, frac);\n"
    "  }\n"
    "  return body;\n"
    "}\n"
    "fn __lang_fmt_f64_spec(x: f64, width: i32, zero: bool, align: i32,\n"
    "                      prec: i32) -> str {\n"
    "  str sign = \"\";\n"
    "  str mag = \"\";\n"
    "  if x != x { mag = \"nan\"; }\n"
    "  else if !__lang_fmt_f64_is_finite(x) {\n"
    "    if x < 0.0 { sign = \"-\"; }\n"
    "    mag = \"inf\";\n"
    "  } else {\n"
    "    f64 ax = x;\n"
    "    if x < 0.0 { sign = \"-\"; ax = 0.0 - x; }\n"
    "    if prec > 0 { mag = __lang_fmt_f64_fixed_mag(ax, prec - 1); }\n"
    "    else { mag = __lang_fmt_f64_plain_mag(ax); }\n"
    "  }\n"
    "  i32 total = (str_len(mag) as i32) + (str_len(sign) as i32);\n"
    "  if zero && align == 0 && width > total {\n"
    "    i32 k = 0;\n"
    "    while total < width { mag = str_concat(\"0\", mag); total = total + 1; k = k + 1; }\n"
    "  }\n"
    "  str body = str_concat(sign, mag);\n"
    "  if zero && align == 0 { return body; }\n"
    "  return __lang_fmt_pad(body, width, \" \", align);\n"
    "}\n";

/* Append the interpolation formatters to a module that needs them. Returns 0
 * on success. */
static int sema_link_interp_helpers(LangModule *module, LangDiag *diag) {
  if (!module->uses_interpolation) {
    return 0;
  }
  LangModule *helpers = NULL;
  size_t len1 = sizeof(k_interp_helpers) - 1u;
  size_t len2 = sizeof(k_interp_spec_helpers) - 1u;
  size_t len3 = sizeof(k_interp_float_helpers) - 1u;
  char *src = (char *)malloc(len1 + len2 + len3 + 1u);
  if (src == NULL) {
    return 1;
  }
  memcpy(src, k_interp_helpers, len1);
  memcpy(src + len1, k_interp_spec_helpers, len2);
  memcpy(src + len1 + len2, k_interp_float_helpers, len3);
  src[len1 + len2 + len3] = '\0';
  int prc = lang_parse_source("<interpolation>", src, len1 + len2 + len3,
                              &helpers, diag);
  free(src);
  if (prc != 0) {
    return 1;
  }
  size_t total = module->n_items + helpers->n_items;
  LangItem **items = (LangItem **)lang_arena_alloc(
      &module->arena, total * sizeof(LangItem *));
  if (items == NULL) {
    lang_module_free(helpers);
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    (void)lang_diag_set(diag, "E0001", module->path, sp, "out of memory");
    return 1;
  }
  for (size_t i = 0; i < module->n_items; i++) {
    items[i] = module->items[i];
  }
  for (size_t i = 0; i < helpers->n_items; i++) {
    items[module->n_items + i] = helpers->items[i];
  }
  module->items = items;
  module->n_items = total;
  /* Checking the same module again must not link the helpers twice. */
  module->uses_interpolation = 0;
  lang_arena_adopt(&module->arena, &helpers->arena);
  lang_module_free(helpers);
  return 0;
}

/* Parsed `{expr:spec}` grammar: [<|>|^][0][width][.precision][d|x|X|b|o|f]. */
typedef struct InterpSpec {
  int align; /* 0 default, 1 '<', 2 '>', 3 '^' */
  int zero;
  int width;
  int prec; /* -1 = absent */
  char conv; /* 0 = default */
} InterpSpec;

static int sema_parse_interp_spec(const char *sp, InterpSpec *out) {
  memset(out, 0, sizeof(*out));
  out->prec = -1;
  size_t i = 0;
  size_t n = strlen(sp);
  if (n == 0) {
    return 0;
  }
  if (sp[i] == '<' || sp[i] == '>' || sp[i] == '^') {
    out->align = sp[i] == '<' ? 1 : (sp[i] == '>' ? 2 : 3);
    i++;
  }
  if (i < n && sp[i] == '0') {
    out->zero = 1;
    i++;
  }
  while (i < n && sp[i] >= '0' && sp[i] <= '9') {
    out->width = out->width * 10 + (sp[i] - '0');
    if (out->width > 256) {
      return 0;
    }
    i++;
  }
  if (i < n && sp[i] == '.') {
    i++;
    int digits = 0;
    int p = 0;
    while (i < n && sp[i] >= '0' && sp[i] <= '9') {
      p = p * 10 + (sp[i] - '0');
      if (p > 64) {
        return 0;
      }
      digits++;
      i++;
    }
    if (digits == 0) {
      return 0;
    }
    out->prec = p;
  }
  if (i < n) {
    char c = sp[i++];
    if (c != 'd' && c != 'x' && c != 'X' && c != 'b' && c != 'o' &&
        c != 'f') {
      return 0;
    }
    out->conv = c;
  }
  if (i != n) {
    return 0;
  }
  if (out->zero && out->align != 0) {
    return 0;
  }
  return 1;
}

static LangExpr *sema_int_const(Sema *s, uint64_t v, LangIntSuffix sf,
                                LangSpan sp) {
  LangExpr *e = (LangExpr *)sema_alloc(s, sizeof(LangExpr));
  if (e == NULL) {
    return NULL;
  }
  memset(e, 0, sizeof(*e));
  e->kind = LANG_EXPR_INT;
  e->span = sp;
  e->as.int_lit.value = v;
  e->as.int_lit.suffix = sf;
  LangTypeKind k = LANG_TYPE_I32;
  if (sf == LANG_INT_SUFFIX_U64) {
    k = LANG_TYPE_U64;
  } else if (sf == LANG_INT_SUFFIX_I64) {
    k = LANG_TYPE_I64;
  }
  e->type = sema_prim(s, k);
  return e;
}

static LangExpr *sema_bool_const(Sema *s, int v, LangSpan sp) {
  LangExpr *e = (LangExpr *)sema_alloc(s, sizeof(LangExpr));
  if (e == NULL) {
    return NULL;
  }
  memset(e, 0, sizeof(*e));
  e->kind = LANG_EXPR_BOOL;
  e->span = sp;
  e->as.bool_lit.value = v != 0;
  e->type = sema_prim(s, LANG_TYPE_BOOL);
  return e;
}

/* Resolve the conversion around an interpolation hole from its operand type:
 * `str` is used as is, integers, bool and f64 call a formatter. Operands whose
 * type still mentions a generic parameter stay unresolved until the
 * monomorphized instance is checked. */
static LangType *sema_check_interp_hole(Sema *s, LangExpr *e) {
  if (e->as.call.n_args != 1 && e->as.call.n_args != 2) {
    sema_error(s, e->span, "E0201", "'%s' expects 1 argument, got %zu",
               LANG_INTERP_TO_STR, e->as.call.n_args);
    return NULL;
  }
  LangExpr *arg = e->as.call.args[0];
  LangType *at = check_expr(s, arg, NULL);
  if (at == NULL) {
    return NULL;
  }
  LangType *str_type = sema_prim(s, LANG_TYPE_STR);
  InterpSpec spec;
  memset(&spec, 0, sizeof(spec));
  spec.prec = -1;
  int has_spec = 0;
  LangSpan spec_span = e->span;
  if (e->as.call.n_args == 2) {
    LangExpr *spec_expr = e->as.call.args[1];
    if (spec_expr == NULL || spec_expr->kind != LANG_EXPR_STRING) {
      sema_error(s, e->span, "E0001", "invalid interpolation format specifier");
      return NULL;
    }
    spec_span = spec_expr->span;
    if (!sema_parse_interp_spec(spec_expr->as.string_lit.data, &spec)) {
      char sb[192];
      size_t sn = spec_expr->as.string_lit.length;
      if (sn >= sizeof(sb)) {
        sn = sizeof(sb) - 1u;
      }
      memcpy(sb, spec_expr->as.string_lit.data, sn);
      sb[sn] = '\0';
      sema_error(s, spec_span, "E0001",
                 "invalid format specifier '%s'; expected "
                 "[<|>|^][0][width][.precision][d|x|X|b|o|f]",
                 sb);
      return NULL;
    }
    has_spec = 1;
  }
  if (sema_type_contains_generic(s, at)) {
    if (has_spec) {
      sema_error(s, arg->span, "E0200",
                 "format specifier requires a concrete operand type");
      return NULL;
    }
    return str_type;
  }
  if (at->is_view) {
    char tb[128];
    lang_type_format(at, tb, sizeof(tb));
    sema_error(s, arg->span, "E0200",
               "cannot interpolate a value of type '%s'; expected str, bool, "
               "an integer or f64",
               tb);
    return NULL;
  }
  if (at->kind == LANG_TYPE_STR) {
    if (!has_spec) {
      *e = *arg;
      return str_type;
    }
    if (spec.conv != 0) {
      sema_error(s, spec_span, "E0200",
                 "format type '%c' cannot be applied to str", spec.conv);
      return NULL;
    }
    if (spec.prec >= 0) {
      sema_error(s, spec_span, "E0001",
                 "precision is not supported for str interpolation");
      return NULL;
    }
    if (spec.zero) {
      sema_error(s, spec_span, "E0001", "zero padding requires a number");
      return NULL;
    }
    LangExpr **args = (LangExpr **)sema_alloc(s, 3 * sizeof(LangExpr *));
    if (args == NULL) {
      return NULL;
    }
    args[0] = arg;
    args[1] = sema_int_const(s, (uint64_t)spec.width, LANG_INT_SUFFIX_I32,
                             e->span);
    args[2] = sema_int_const(s, (uint64_t)spec.align, LANG_INT_SUFFIX_I32,
                             e->span);
    if (args[1] == NULL || args[2] == NULL) {
      return NULL;
    }
    e->as.call.args = args;
    e->as.call.n_args = 3;
    e->as.call.callee->as.ident.name = "__lang_fmt_str_spec";
    return str_type;
  }
  if (at->kind == LANG_TYPE_BOOL) {
    if (has_spec) {
      if (spec.conv != 0 || spec.prec >= 0 || spec.zero) {
        sema_error(s, spec_span, "E0200",
                   "bool interpolation only supports alignment and width");
        return NULL;
      }
      LangExpr **args = (LangExpr **)sema_alloc(s, 3 * sizeof(LangExpr *));
      if (args == NULL) {
        return NULL;
      }
      LangExpr *bstr = (LangExpr *)sema_alloc(s, sizeof(LangExpr));
      if (bstr == NULL) {
        return NULL;
      }
      memset(bstr, 0, sizeof(*bstr));
      bstr->kind = LANG_EXPR_CALL;
      bstr->span = arg->span;
      bstr->as.call.callee =
          (LangExpr *)sema_alloc(s, sizeof(LangExpr));
      if (bstr->as.call.callee == NULL) {
        return NULL;
      }
      memset(bstr->as.call.callee, 0, sizeof(LangExpr));
      bstr->as.call.callee->kind = LANG_EXPR_IDENT;
      bstr->as.call.callee->span = arg->span;
      bstr->as.call.callee->as.ident.name = "__lang_fmt_bool";
      LangExpr **bargs = (LangExpr **)sema_alloc(s, sizeof(LangExpr *));
      if (bargs == NULL) {
        return NULL;
      }
      bargs[0] = arg;
      bstr->as.call.args = bargs;
      bstr->as.call.n_args = 1;
      bstr->type = str_type;
      args[0] = bstr;
      args[1] = sema_int_const(s, (uint64_t)spec.width, LANG_INT_SUFFIX_I32,
                               e->span);
      args[2] = sema_int_const(s, (uint64_t)spec.align, LANG_INT_SUFFIX_I32,
                               e->span);
      if (args[1] == NULL || args[2] == NULL) {
        return NULL;
      }
      e->as.call.args = args;
      e->as.call.n_args = 3;
      e->as.call.callee->as.ident.name = "__lang_fmt_str_spec";
      return str_type;
    }
    LangExpr **args = (LangExpr **)sema_alloc(s, sizeof(LangExpr *));
    if (args == NULL) {
      return NULL;
    }
    args[0] = arg;
    e->as.call.args = args;
    e->as.call.n_args = 1;
    e->as.call.callee->as.ident.name = "__lang_fmt_bool";
    return str_type;
  }
  if (lang_type_is_integer(at)) {
    if (spec.conv == 'f') {
      char tb[128];
      lang_type_format(at, tb, sizeof(tb));
      sema_error(s, spec_span, "E0200",
                 "format type 'f' requires f64, found '%s'", tb);
      return NULL;
    }
    int is_signed = lang_type_kind_is_signed_integer(at->kind);
    LangExpr *value = arg;
    if (!has_spec) {
      LangTypeKind wide = is_signed ? LANG_TYPE_I64 : LANG_TYPE_U64;
      if (wide != at->kind) {
        LangExpr *cast = (LangExpr *)sema_alloc(s, sizeof(LangExpr));
        if (cast == NULL) {
          return NULL;
        }
        memset(cast, 0, sizeof(*cast));
        cast->kind = LANG_EXPR_CAST;
        cast->span = arg->span;
        cast->type = sema_prim(s, wide);
        cast->as.cast.operand = arg;
        cast->as.cast.type = cast->type;
        value = cast;
      }
      LangExpr **args = (LangExpr **)sema_alloc(s, sizeof(LangExpr *));
      if (args == NULL) {
        return NULL;
      }
      args[0] = value;
      e->as.call.args = args;
      e->as.call.n_args = 1;
      e->as.call.callee->as.ident.name =
          is_signed ? "__lang_fmt_i64" : "__lang_fmt_u64";
      return str_type;
    }
    uint64_t base = 10;
    int upper = 0;
    if (spec.conv == 'x') {
      base = 16;
    } else if (spec.conv == 'X') {
      base = 16;
      upper = 1;
    } else if (spec.conv == 'b') {
      base = 2;
    } else if (spec.conv == 'o') {
      base = 8;
    }
    LangTypeKind wide = is_signed ? LANG_TYPE_I64 : LANG_TYPE_U64;
    if (wide != at->kind) {
      LangExpr *cast = (LangExpr *)sema_alloc(s, sizeof(LangExpr));
      if (cast == NULL) {
        return NULL;
      }
      memset(cast, 0, sizeof(*cast));
      cast->kind = LANG_EXPR_CAST;
      cast->span = arg->span;
      cast->type = sema_prim(s, wide);
      cast->as.cast.operand = arg;
      cast->as.cast.type = cast->type;
      value = cast;
    }
    LangExpr **args = (LangExpr **)sema_alloc(s, 7 * sizeof(LangExpr *));
    if (args == NULL) {
      return NULL;
    }
    args[0] = value;
    args[1] = sema_int_const(s, base, LANG_INT_SUFFIX_U64, e->span);
    args[2] = sema_bool_const(s, upper, e->span);
    args[3] = sema_int_const(s, (uint64_t)spec.width, LANG_INT_SUFFIX_I32,
                             e->span);
    args[4] = sema_bool_const(s, spec.zero, e->span);
    args[5] = sema_int_const(s, (uint64_t)spec.align, LANG_INT_SUFFIX_I32,
                             e->span);
    args[6] = sema_int_const(s, (uint64_t)(spec.prec < 0 ? 0 : spec.prec),
                             LANG_INT_SUFFIX_I32, e->span);
    for (size_t i = 1; i < 7; i++) {
      if (args[i] == NULL) {
        return NULL;
      }
    }
    e->as.call.args = args;
    e->as.call.n_args = 7;
    e->as.call.callee->as.ident.name =
        is_signed ? "__lang_fmt_i64_spec" : "__lang_fmt_u64_spec";
    return str_type;
  }
  if (at->kind == LANG_TYPE_F64) {
    if (spec.conv != 0 && spec.conv != 'f') {
      sema_error(s, spec_span, "E0200",
                 "format type '%c' cannot be applied to f64", spec.conv);
      return NULL;
    }
    int prec = spec.prec;
    if (spec.conv == 'f' && prec < 0) {
      prec = 6;
    }
    if (prec > 9) {
      sema_error(s, spec_span, "E0001",
                 "f64 precision exceeds the supported maximum of 9");
      return NULL;
    }
    LangType *wide = sema_prim(s, LANG_TYPE_F64);
    LangExpr *value = arg;
    if (at->kind != LANG_TYPE_F64 || at->is_view) {
      value = arg;
    }
    (void)wide;
    LangExpr **args = (LangExpr **)sema_alloc(s, 5 * sizeof(LangExpr *));
    if (args == NULL) {
      return NULL;
    }
    args[0] = value;
    args[1] = sema_int_const(s, (uint64_t)spec.width, LANG_INT_SUFFIX_I32,
                             e->span);
    args[2] = sema_bool_const(s, spec.zero, e->span);
    args[3] = sema_int_const(s, (uint64_t)spec.align, LANG_INT_SUFFIX_I32,
                             e->span);
    args[4] = sema_int_const(s, (uint64_t)(prec < 0 ? 0 : prec + 1),
                             LANG_INT_SUFFIX_I32, e->span);
    for (size_t i = 1; i < 5; i++) {
      if (args[i] == NULL) {
        return NULL;
      }
    }
    e->as.call.args = args;
    e->as.call.n_args = 5;
    e->as.call.callee->as.ident.name = "__lang_fmt_f64_spec";
    return str_type;
  }
  {
    char tb[128];
    lang_type_format(at, tb, sizeof(tb));
    sema_error(s, arg->span, "E0200",
               "cannot interpolate a value of type '%s'; expected str, bool, "
               "an integer or f64",
               tb);
  }
  return NULL;
}

/* Check a value expression used as a function argument / initializer. */
static LangType *sema_make_tuple_type(Sema *s, LangType **elems,
                                      size_t count, LangSpan span) {
  char tname[64];
  lang_tuple_type_name(count, tname, sizeof(tname));
  /* After monomorphization there may already be a concrete tuple struct
   * instance for these element types; reuse it so later checks/lowering see
   * the canonical monomorphized type instead of a fresh template type. */
  for (size_t i = 0; s != NULL && s->mod != NULL &&
                     i < s->mod->n_items;
       i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_STRUCT || !it->is_mono_instance ||
        it->name == NULL || it->as.struct_decl.n_fields != count ||
        lang_tuple_name_arity(it->name) != (int)count) {
      continue;
    }
    int same = 1;
    for (size_t f = 0; f < count; f++) {
      if (!sema_type_equal(it->as.struct_decl.fields[f].type, elems[f])) {
        same = 0;
        break;
      }
    }
    if (!same) {
      continue;
    }
    LangType *tt = (LangType *)sema_alloc(s, sizeof(LangType));
    if (tt == NULL) {
      return NULL;
    }
    memset(tt, 0, sizeof(*tt));
    tt->kind = LANG_TYPE_NAMED;
    tt->span = span;
    tt->array_len = -1;
    const char **parts =
        (const char **)sema_alloc(s, sizeof(const char *));
    if (parts == NULL) {
      return NULL;
    }
    parts[0] = it->name;
    tt->path.parts = parts;
    tt->path.count = 1;
    tt->path.span = span;
    LangType **margs = (LangType **)sema_alloc(
        s, sizeof(LangType *) * count);
    if (margs == NULL) {
      return NULL;
    }
    for (size_t k = 0; k < count; k++) {
      margs[k] = elems[k];
    }
    tt->mono_template = lang_arena_strndup(s->arena, tname, strlen(tname));
    if (tt->mono_template == NULL) {
      sema_oom(s);
      return NULL;
    }
    tt->mono_args = margs;
    tt->n_mono_args = count;
    return tt;
  }
  LangType *tt = (LangType *)sema_alloc(s, sizeof(LangType));
  if (tt == NULL) {
    return NULL;
  }
  memset(tt, 0, sizeof(*tt));
  tt->kind = LANG_TYPE_NAMED;
  tt->span = span;
  tt->array_len = -1;
  const char **parts = (const char **)sema_alloc(s, sizeof(const char *));
  if (parts == NULL) {
    return NULL;
  }
  parts[0] = lang_arena_strndup(s->arena, tname, strlen(tname));
  if (parts[0] == NULL) {
    sema_oom(s);
    return NULL;
  }
  tt->path.parts = parts;
  tt->path.count = 1;
  tt->path.span = span;
  tt->generic_args = elems;
  tt->n_generic_args = count;
  return tt;
}

static int sema_tuple_equality_comparable(Sema *s, const LangType *t,
                                         unsigned depth) {
  if (t == NULL || depth > 64u) {
    return 0;
  }
  if (t->kind == LANG_TYPE_BOOL || t->kind == LANG_TYPE_STR ||
      lang_type_is_integer(t) || lang_type_is_float(t)) {
    return t->is_view ? 0 : 1;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (!lang_tuple_type_elements(t, &elems, &nelems)) {
      return 0;
    }
    for (size_t i = 0; i < nelems; i++) {
      if (!sema_tuple_equality_comparable(s, elems[i], depth + 1u)) {
        return 0;
      }
    }
    return 1;
  }
  if (sema_named_type_has_derive_eq(s, t, 0u)) {
    return 1;
  }
  return 0;
}

static LangType *sema_fn_item_value_type(Sema *s, const LangItem *it,
                                         LangSpan span,
                                         LangType *expected) {
  if (it == NULL || it->name == NULL) {
    sema_error(s, span, "E0100", "undefined function value");
    return NULL;
  }
  if (it->kind == LANG_ITEM_EXTERN) {
    sema_error(s, span, "E0200",
               "extern function '%s' cannot be used as a function value; "
               "FFI function pointers are not supported",
               it->name);
    return NULL;
  }
  if (it->kind != LANG_ITEM_FN || it->as.fn.body == NULL) {
    sema_error(s, span, "E0200",
               "function '%s' has no body and cannot be used as a value",
               it->name);
    return NULL;
  }
  if (it->as.fn.n_params > LANG_FN_VALUE_MAX_PARAMS) {
    sema_error(s, span, "E0200",
               "function '%s' has %zu parameters; at most %u are supported "
               "for function values",
               it->name, it->as.fn.n_params,
               (unsigned)LANG_FN_VALUE_MAX_PARAMS);
    return NULL;
  }
  for (size_t i = 0; i < it->as.fn.n_params; i++) {
    const LangParam *p = &it->as.fn.params[i];
    if (p->is_mut || p->is_move) {
      sema_error(s, span, "E0200",
                 "function '%s' with %s parameter '%s' cannot be used as a "
                 "function value; only read parameters are supported",
                 it->name, p->is_move ? "move" : "mut",
                 p->name != NULL ? p->name : "?");
      return NULL;
    }
  }
  if (it->n_generics > 0) {
    /* A generic function has no single address; it can only be used as a
     * function value when a concrete target function type determines every
     * type argument and monomorphization can instantiate it. */
    if (expected == NULL || expected->kind != LANG_TYPE_FN) {
      sema_error(s, span, "E0200",
                 "generic function '%s' cannot be used as a function value "
                 "without a concrete target function type",
                 it->name);
      return NULL;
    }
    if (sema_type_contains_generic(s, expected)) {
      sema_error(s, span, "E0200",
                 "generic function '%s' cannot be used as a function value "
                 "from a non-concrete function type",
                 it->name);
      return NULL;
    }
    if (expected->n_param_types != it->as.fn.n_params) {
      sema_error(s, span, "E0200",
                 "generic function '%s' cannot be used as a function value: "
                 "target function type has %zu parameter(s), expected %zu",
                 it->name, expected->n_param_types, it->as.fn.n_params);
      return NULL;
    }
    LangType **inferred = (LangType **)sema_alloc(
        s, sizeof(LangType *) * it->n_generics);
    if (inferred == NULL) {
      return NULL;
    }
    memset(inferred, 0, sizeof(LangType *) * it->n_generics);
    for (size_t i = 0; i < it->as.fn.n_params; i++) {
      if (!sema_unify_template(s, it->as.fn.params[i].type,
                               expected->param_types[i], it, inferred,
                               it->n_generics)) {
        sema_error(s, span, "E0200",
                   "generic function '%s' does not match the target "
                   "function type at parameter %zu",
                   it->name, i + 1u);
        return NULL;
      }
    }
    const LangType *pret = it->as.fn.return_type;
    if (pret != NULL && pret->kind == LANG_TYPE_VOID) {
      pret = NULL;
    }
    if (pret == NULL || expected->return_type == NULL) {
      if (pret != expected->return_type) {
        sema_error(s, span, "E0200",
                   "generic function '%s' does not match the target "
                   "function return type",
                   it->name);
        return NULL;
      }
    } else if (!sema_unify_template(s, pret, expected->return_type, it,
                                    inferred, it->n_generics)) {
      sema_error(s, span, "E0200",
                 "generic function '%s' does not match the target "
                 "function return type",
                 it->name);
      return NULL;
    }
    for (size_t i = 0; i < it->n_generics; i++) {
      if (inferred[i] == NULL) {
        sema_error(s, span, "E0200",
                   "cannot infer type argument(s) for generic function '%s' "
                   "as a function value; provide a concrete target function "
                   "type",
                   it->name);
        return NULL;
      }
    }
    return expected;
  }
  for (size_t i = 0; i < it->as.fn.n_params; i++) {
    const LangParam *p = &it->as.fn.params[i];
    if (!sema_fn_value_type_ok(p->type, 0)) {
      char tb[128];
      lang_type_format(p->type, tb, sizeof(tb));
      sema_error(s, span, "E0200",
                 "function '%s' has unsupported function-value parameter "
                 "type '%s'; only scalars, str, and owning aggregate values "
                 "are supported",
                 it->name, tb);
      return NULL;
    }
  }
  if (it->as.fn.return_type != NULL &&
      it->as.fn.return_type->kind != LANG_TYPE_VOID &&
      !sema_fn_value_type_ok(it->as.fn.return_type, 0)) {
    char tb[128];
    lang_type_format(it->as.fn.return_type, tb, sizeof(tb));
    sema_error(s, span, "E0200",
               "function '%s' has unsupported function-value return type "
               "'%s'; only scalars, str, owning aggregate values, and void "
               "returns are supported",
               it->name, tb);
    return NULL;
  }
  LangType *ft = (LangType *)sema_alloc(s, sizeof(LangType));
  if (ft == NULL) {
    return NULL;
  }
  memset(ft, 0, sizeof(*ft));
  ft->kind = LANG_TYPE_FN;
  ft->span = span;
  ft->array_len = -1;
  ft->n_param_types = it->as.fn.n_params;
  if (ft->n_param_types > 0) {
    LangType **ps = (LangType **)sema_alloc(
        s, sizeof(LangType *) * ft->n_param_types);
    if (ps == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < ft->n_param_types; i++) {
      ps[i] = it->as.fn.params[i].type;
    }
    ft->param_types = ps;
  }
  ft->return_type = it->as.fn.return_type;
  if (ft->return_type != NULL &&
      ft->return_type->kind == LANG_TYPE_VOID) {
    ft->return_type = NULL;
  }
  return ft;
}
static LangType *sema_check_indirect_call(Sema *s, LangExpr *e,
                                          LangType *ft,
                                          LangType *expected) {
  (void)expected;
  if (ft == NULL || ft->kind != LANG_TYPE_FN) {
    sema_error(s, e->span, "E0200", "expression is not callable");
    return NULL;
  }
  if (e->as.call.n_type_args > 0) {
    sema_error(s, e->span, "E0201",
               "function value calls do not take type arguments");
    return NULL;
  }
  if (e->as.call.n_args != ft->n_param_types) {
    sema_error(s, e->span, "E0201",
               "function value expects %zu argument(s), got %zu",
               ft->n_param_types, e->as.call.n_args);
    return NULL;
  }
  for (size_t i = 0; i < e->as.call.n_args; i++) {
    LangType *at = check_expr(s, e->as.call.args[i], ft->param_types[i]);
    if (at == NULL) {
      return NULL;
    }
    if (!sema_check_expected(s, ft->param_types[i], at,
                             e->as.call.args[i]->span,
                             "argument type mismatch")) {
      return NULL;
    }
  }
  if (ft->return_type == NULL) {
    return sema_prim(s, LANG_TYPE_VOID);
  }
  return ft->return_type;
}

static LangType *check_expr(Sema *s, LangExpr *e, LangType *expected) {
  if (s->failed || e == NULL) {
    return NULL;
  }
  LangType *result = NULL;
  switch (e->kind) {
    case LANG_EXPR_INT: {
      if (e->as.int_lit.suffix != LANG_INT_SUFFIX_NONE) {
        /* An explicit suffix fixes the literal's type. */
        result = sema_prim(s, suffix_type_kind(e->as.int_lit.suffix));
      } else if (expected != NULL &&
                 (lang_type_is_integer(expected) ||
                  sema_type_contains_generic(s, expected))) {
        result = expected;
      } else {
        result = sema_prim(s, LANG_TYPE_I32);
      }
      break;
    }
    case LANG_EXPR_FLOAT: {
      if (expected != NULL &&
          (lang_type_is_float(expected) ||
           sema_type_contains_generic(s, expected))) {
        result = expected;
      } else if (e->as.float_lit.suffix == LANG_FLOAT_SUFFIX_F32) {
        result = sema_prim(s, LANG_TYPE_F32);
      } else {
        result = sema_prim(s, LANG_TYPE_F64);
      }
      break;
    }
    case LANG_EXPR_BOOL:
      result = (expected != NULL &&
                sema_type_contains_generic(s, expected))
                   ? expected
                   : sema_prim(s, LANG_TYPE_BOOL);
      break;
    case LANG_EXPR_STRING:
      result = (expected != NULL &&
                sema_type_contains_generic(s, expected))
                   ? expected
                   : sema_prim(s, LANG_TYPE_STR);
      break;
    case LANG_EXPR_IDENT: {
      SemaSymbol *sym = find_value_symbol(s, e->as.ident.name);
      if (sym == NULL) {
        if (s->cur_fn != NULL && s->cur_fn->kind == LANG_ITEM_FN &&
            s->cur_fn->name != NULL &&
            strncmp(s->cur_fn->name, "$lang_closure", 13u) == 0) {
          sema_error(s, e->span, "E0200",
                     "closures cannot capture local variable or enclosing "
                     "generic value '%s'; only non-capturing closures are "
                     "supported",
                     e->as.ident.name);
          return NULL;
        }
        if (!sema_private_import_error(s, e->as.ident.name, e->span,
                                       "item")) {
          sema_error(s, e->span, "E0100", "undefined name '%s'",
                     e->as.ident.name);
        }
        return NULL;
      }
      if (sym->kind == SYM_FN) {
        result = sema_fn_item_value_type(s, sym->item, e->span, expected);
        if (result == NULL) {
          return NULL;
        }
        break;
      }
      result = sym->type;
      if (result == NULL) {
        result = sema_prim(s, LANG_TYPE_ERROR);
      }
      break;
    }
    case LANG_EXPR_PATH: {
      LangNamePath *path = &e->as.path.path;
      if (path->count == 3 && path->parts != NULL && path->parts[0] != NULL &&
          path->parts[1] != NULL && path->parts[2] != NULL) {
        SemaSymbol *gsym = find_type_symbol(s, path->parts[0]);
        if (gsym != NULL && gsym->kind == SYM_GENERIC_PARAM) {
          result = sema_validate_generic_assoc_proj(
              s, path->parts[0], path->parts[1], e->span);
          if (result == NULL) {
            return NULL;
          }
          break;
        }
      }
      if (path->count != 2) {
        char pbuf[160];
        format_path_lang(path, pbuf, sizeof(pbuf));
        sema_error(s, e->span, "E0100", "undefined name '%s'", pbuf);
        return NULL;
      }
      SemaSymbol *sym = find_type_symbol(s, path->parts[0]);
      LangItem *trait_path_item = sema_find_trait_item(s, path->parts[0]);
      if (trait_path_item != NULL &&
          sema_find_method_named(trait_path_item, path->parts[1]) != NULL) {
        sema_error(s, e->span, "E0200",
                   "trait method path '%s::%s' cannot be used as a "
                   "function value without a concrete receiver type; use "
                   "'ReceiverType::%s'",
                   path->parts[0], path->parts[1], path->parts[1]);
        return NULL;
      }
      if (sym != NULL && sym->kind == SYM_STRUCT && sym->item != NULL &&
          sym->item->n_generics > 0) {
        sema_error(s, e->span, "E0200",
                   "method path '%s::%s' requires a concrete non-generic "
                   "receiver type",
                   path->parts[0], path->parts[1]);
        return NULL;
      }
      if (sym != NULL && (sym->kind == SYM_STRUCT || sym->kind == SYM_ENUM) &&
          sym->item != NULL) {
        LangType *nt = sema_make_named(s, sym->name, e->span);
        int ambiguous = 0;
        const LangItem *mi = NULL;
        if (nt != NULL) {
          mi = sema_find_impl_method(s, nt, path->parts[1], &ambiguous);
        }
        if (ambiguous) {
          sema_error(s, e->span, "E0200",
                     "ambiguous method '%s::%s'; multiple trait impls "
                     "provide it",
                     path->parts[0], path->parts[1]);
          return NULL;
        }
        if (mi != NULL) {
          if (sym->item->n_generics > 0) {
            sema_error(s, e->span, "E0200",
                       "method path '%s::%s' requires a concrete "
                       "non-generic receiver type",
                       path->parts[0], path->parts[1]);
            return NULL;
          }
          int concrete_impl = 0;
          for (size_t ii = 0; ii < s->mod->n_items; ii++) {
            LangItem *impl = s->mod->items[ii];
            if (impl == NULL || impl->kind != LANG_ITEM_IMPL ||
                impl->name == NULL || strcmp(impl->name, "From") == 0 ||
                impl->n_generics > 0 || impl->as.methods.for_type == NULL ||
                !sema_type_equal(impl->as.methods.for_type, nt)) {
              continue;
            }
            for (size_t mm = 0; mm < impl->as.methods.n_methods; mm++) {
              LangItem *m = impl->as.methods.methods[mm];
              if (m != NULL && m->kind == LANG_ITEM_FN && m->name != NULL &&
                  strcmp(m->name, path->parts[1]) == 0 &&
                  sema_method_has_self(m)) {
                concrete_impl = 1;
                break;
              }
            }
          }
          if (!concrete_impl) {
            sema_error(s, e->span, "E0200",
                       "method path '%s::%s' has no concrete non-generic "
                       "impl",
                       path->parts[0], path->parts[1]);
            return NULL;
          }
          if (mi->n_generics > 0) {
            sema_error(s, e->span, "E0200",
                       "generic method '%s::%s' cannot be used as a "
                       "function value",
                       path->parts[0], path->parts[1]);
            return NULL;
          }
          if (mi->as.fn.n_params > LANG_FN_VALUE_MAX_PARAMS) {
            sema_error(s, e->span, "E0200",
                       "method '%s::%s' has %zu parameters; at most %u are "
                       "supported for function values",
                       path->parts[0], path->parts[1],
                       mi->as.fn.n_params,
                       (unsigned)LANG_FN_VALUE_MAX_PARAMS);
            return NULL;
          }
          for (size_t pi = 0; pi < mi->as.fn.n_params; pi++) {
            const LangParam *p = &mi->as.fn.params[pi];
            if (p->is_mut || p->is_move) {
              sema_error(s, e->span, "E0200",
                         "method '%s::%s' with %s parameter '%s' cannot be "
                         "used as a function value; only read parameters are "
                         "supported",
                         path->parts[0], path->parts[1],
                         p->is_move ? "move" : "mut",
                         p->name != NULL ? p->name : "?");
              return NULL;
            }
          }
          LangType *ft = (LangType *)sema_alloc(s, sizeof(LangType));
          if (ft == NULL) {
            return NULL;
          }
          memset(ft, 0, sizeof(*ft));
          ft->kind = LANG_TYPE_FN;
          ft->span = e->span;
          ft->array_len = -1;
          ft->n_param_types = mi->as.fn.n_params;
          if (ft->n_param_types > 0) {
            LangType **ps = (LangType **)sema_alloc(
                s, sizeof(LangType *) * ft->n_param_types);
            if (ps == NULL) {
              return NULL;
            }
            for (size_t pi = 0; pi < ft->n_param_types; pi++) {
              ps[pi] = mi->as.fn.params[pi].type;
            }
            ft->param_types = ps;
          }
          if (mi->as.fn.return_type != NULL &&
              mi->as.fn.return_type->kind != LANG_TYPE_VOID) {
            ft->return_type = mi->as.fn.return_type;
          }
          if (!sema_validate_fn_value_sig(s, ft, e->span, NULL)) {
            return NULL;
          }
          result = ft;
          break;
        }
      }
      if (sym == NULL || sym->kind != SYM_ENUM) {
        char pbuf[160];
        format_path_lang(path, pbuf, sizeof(pbuf));
        if (!sema_private_import_error(s, path->parts[0], e->span,
                                       "item")) {
          sema_error(s, e->span, "E0100", "undefined name '%s'", pbuf);
        }
        return NULL;
      }
      LangItem *eitem = sym->item;
      int found = 0;
      for (size_t i = 0; i < eitem->as.enum_decl.n_variants; i++) {
        if (strcmp(eitem->as.enum_decl.variants[i].name, path->parts[1]) ==
            0) {
          found = 1;
          break;
        }
      }
      if (!found) {
        sema_error(s, e->span, "E0100",
                   "enum '%s' has no variant '%s'", sym->name,
                   path->parts[1]);
        return NULL;
      }
      result = sema_make_named(s, sym->name, e->span);
      if (result == NULL) {
        return NULL;
      }
      if (eitem->n_generics > 0) {
        LangType **eargs = (LangType **)sema_alloc(
            s, sizeof(LangType *) * eitem->n_generics);
        if (eargs == NULL) {
          return NULL;
        }
        memset(eargs, 0, sizeof(LangType *) * eitem->n_generics);
        if (!sema_expected_generic_args(expected, eitem, eargs,
                                        eitem->n_generics)) {
          sema_error(s, e->span, "E0201",
                     "cannot infer type argument(s) for enum '%s' variant "
                     "'%s'",
                     sym->name, path->parts[1]);
          return NULL;
        }
        result = sema_named_with_args(s, result, eargs, eitem->n_generics,
                                      e->span);
        if (result == NULL) {
          return NULL;
        }
      }
      break;
    }
    case LANG_EXPR_UNARY: {
      LangUnaryOp op = e->as.unary.op;
      LangExpr *operand = e->as.unary.operand;
      if (op == LANG_UN_NEG) {
        LangType *sub = NULL;
        if (expected != NULL && lang_type_is_numeric(expected)) {
          sub = expected;
        }
        LangType *ot = check_expr(s, operand, sub);
        if (ot == NULL) {
          return NULL;
        }
        if (!lang_type_is_numeric(ot) &&
            !sema_type_contains_generic(s, ot)) {
          char ob[128];
          lang_type_format(ot, ob, sizeof(ob));
          sema_error(s, e->span, "E0200",
                     "unary '-' requires a numeric operand, found '%s'", ob);
          return NULL;
        }
        result = ot;
      } else if (op == LANG_UN_NOT) {
        LangType *ot = check_expr(s, operand, sema_prim(s, LANG_TYPE_BOOL));
        if (ot == NULL) {
          return NULL;
        }
        if (ot->kind != LANG_TYPE_BOOL) {
          char ob[128];
          lang_type_format(ot, ob, sizeof(ob));
          sema_error(s, e->span, "E0200",
                     "unary '!' requires 'bool', found '%s'", ob);
          return NULL;
        }
        result = sema_prim(s, LANG_TYPE_BOOL);
      } else if (op == LANG_UN_BITNOT) {
        LangType *ot = check_expr(s, operand, NULL);
        if (ot == NULL) {
          return NULL;
        }
        if (!lang_type_is_integer(ot) &&
            !sema_type_contains_generic(s, ot)) {
          char ob[128];
          lang_type_format(ot, ob, sizeof(ob));
          sema_error(s, e->span, "E0200",
                     "unary '~' requires an integer operand, found '%s'", ob);
          return NULL;
        }
        result = ot;
      } else if (op == LANG_UN_ADDR || op == LANG_UN_ADDR_MUT) {
        int want_ptr = expected != NULL && expected->is_ptr &&
                       expected->n_generic_args == 1 &&
                       expected->generic_args != NULL;
        LangType *exp_elem = want_ptr ? expected->generic_args[0] : NULL;
        LangType *ot = check_expr(s, operand, exp_elem);
        if (ot == NULL) {
          return NULL;
        }
        if (want_ptr) {
          if (s->unchecked_depth == 0) {
            sema_error(s, e->span, "E0207",
                       "taking a raw pointer with '&' requires an unchecked "
                       "block");
            return NULL;
          }
          if (!sema_type_equal(exp_elem, ot)) {
            char eb[128];
            char ab[128];
            lang_type_format(exp_elem, eb, sizeof(eb));
            lang_type_format(ot, ab, sizeof(ab));
            sema_error(s, e->span, "E0200",
                       "pointer target mismatch: expected '%s', found '%s'",
                       eb, ab);
            return NULL;
          }
          LangType *pcopy = sema_copy_type(s, expected);
          if (pcopy == NULL) {
            return NULL;
          }
          result = pcopy;
          break;
        }
        LangType *copy = sema_copy_type(s, ot);
        if (copy == NULL) {
          return NULL;
        }
        copy->is_view = 1;
        copy->view_mut = op == LANG_UN_ADDR_MUT ? 1 : 0;
        result = copy;
      } else if (op == LANG_UN_DEREF) {
        LangType *ot = check_expr(s, operand, NULL);
        if (ot == NULL) {
          return NULL;
        }
        if (lang_type_is_ptr(ot, NULL)) {
          if (s->unchecked_depth == 0) {
            sema_error(s, e->span, "E0207",
                       "raw pointer dereference requires an unchecked block");
            return NULL;
          }
          LangType *copy = sema_copy_type(s, ot->generic_args[0]);
          if (copy == NULL) {
            return NULL;
          }
          copy->is_view = 0;
          copy->view_mut = 0;
          result = copy;
          break;
        }
        if (!ot->is_view && lang_type_is_box(ot, NULL)) {
          result = ot->generic_args[0];
          break;
        }
        if (!ot->is_view) {
          char ob[128];
          lang_type_format(ot, ob, sizeof(ob));
          sema_error(s, e->span, "E0200",
                     "cannot dereference non-view/non-Box type '%s'", ob);
          return NULL;
        }
        LangType *copy = sema_copy_type(s, ot);
        if (copy == NULL) {
          return NULL;
        }
        copy->is_view = 0;
        copy->view_mut = 0;
        result = copy;
      } else {
        /* LANG_UN_MUT / LANG_UN_MOVE: pass through operand type. */
        LangType *ot = check_expr(s, operand, expected);
        if (ot == NULL) {
          return NULL;
        }
        result = ot;
      }
      break;
    }
    case LANG_EXPR_BINARY: {
      LangBinaryOp op = e->as.binary.op;
      LangExpr *lhs = e->as.binary.lhs;
      LangExpr *rhs = e->as.binary.rhs;
      int is_arith = op == LANG_BIN_ADD || op == LANG_BIN_SUB ||
                     op == LANG_BIN_MUL || op == LANG_BIN_DIV;
      int is_bit = op == LANG_BIN_BITAND || op == LANG_BIN_BITOR ||
                   op == LANG_BIN_BITXOR;
      int is_shift = op == LANG_BIN_SHL || op == LANG_BIN_SHR;
      int is_cmp = op == LANG_BIN_EQ || op == LANG_BIN_NE ||
                   op == LANG_BIN_LT || op == LANG_BIN_LE ||
                   op == LANG_BIN_GT || op == LANG_BIN_GE;
      int is_rel = op == LANG_BIN_LT || op == LANG_BIN_LE ||
                   op == LANG_BIN_GT || op == LANG_BIN_GE;
      int is_log = op == LANG_BIN_AND || op == LANG_BIN_OR;
      LangType *sub_expected = NULL;
      if (!is_cmp && !is_log && expected != NULL &&
          (lang_type_is_numeric(expected) ||
           (expected->is_ptr && (op == LANG_BIN_ADD || op == LANG_BIN_SUB)))) {
        sub_expected = expected;
      }
      LangType *lt = NULL;
      LangType *rt = NULL;
      if (expr_is_int_literal(lhs) && !expr_is_int_literal(rhs)) {
        rt = check_expr(s, rhs, sub_expected);
        if (rt == NULL) {
          return NULL;
        }
        LangType *e_for_l = lang_type_is_integer(rt) ? rt : NULL;
        lt = check_expr(s, lhs, e_for_l);
        if (lt == NULL) {
          return NULL;
        }
      } else if (expr_is_int_literal(rhs) && !expr_is_int_literal(lhs)) {
        lt = check_expr(s, lhs, sub_expected);
        if (lt == NULL) {
          return NULL;
        }
        LangType *e_for_r = lang_type_is_integer(lt) ? lt : NULL;
        rt = check_expr(s, rhs, e_for_r);
        if (rt == NULL) {
          return NULL;
        }
      } else {
        lt = check_expr(s, lhs, sub_expected);
        if (lt == NULL) {
          return NULL;
        }
        rt = check_expr(s, rhs, sub_expected);
        if (rt == NULL) {
          return NULL;
        }
      }
      int lt_gen = sema_type_contains_generic(s, lt);
      int rt_gen = sema_type_contains_generic(s, rt);
      if (is_arith && !lt_gen && !rt_gen &&
          lang_type_is_ptr(lt, NULL) &&
          (op == LANG_BIN_ADD || op == LANG_BIN_SUB) &&
          lang_type_is_integer(rt)) {
        if (s->unchecked_depth == 0) {
          sema_error(s, e->span, "E0207",
                     "raw pointer arithmetic requires an unchecked block");
          return NULL;
        }
        result = lt;
      } else if (is_arith && !lt_gen && !rt_gen && op == LANG_BIN_ADD &&
                 lang_type_is_ptr(rt, NULL) &&
                 lang_type_is_integer(lt)) {
        if (s->unchecked_depth == 0) {
          sema_error(s, e->span, "E0207",
                     "raw pointer arithmetic requires an unchecked block");
          return NULL;
        }
        result = rt;
      } else if (is_arith) {
        if (!lt_gen && !rt_gen &&
            (!lang_type_is_numeric(lt) || !lang_type_is_numeric(rt) ||
             !sema_type_equal(lt, rt))) {
          char lb[128];
          char rb[128];
          lang_type_format(lt, lb, sizeof(lb));
          lang_type_format(rt, rb, sizeof(rb));
          sema_error(s, e->span, "E0200",
                     "operator '%s' requires equal numeric types, found '%s' "
                     "and '%s'",
                     binop_symbol(op), lb, rb);
          return NULL;
        }
        result = lt_gen ? lt : (rt_gen ? rt : lt);
      } else if (op == LANG_BIN_MOD) {
        if (!lt_gen && !rt_gen &&
            (!lang_type_is_integer(lt) || !lang_type_is_integer(rt) ||
             !sema_type_equal(lt, rt))) {
          char lb[128];
          char rb[128];
          lang_type_format(lt, lb, sizeof(lb));
          lang_type_format(rt, rb, sizeof(rb));
          sema_error(s, e->span, "E0200",
                     "operator '%%' requires equal integer types, found '%s' "
                     "and '%s'",
                     lb, rb);
          return NULL;
        }
        result = lt_gen ? lt : (rt_gen ? rt : lt);
      } else if (is_bit || is_shift) {
        if (!lt_gen && !rt_gen &&
            (!lang_type_is_integer(lt) || !lang_type_is_integer(rt) ||
             !sema_type_equal(lt, rt))) {
          char lb[128];
          char rb[128];
          lang_type_format(lt, lb, sizeof(lb));
          lang_type_format(rt, rb, sizeof(rb));
          sema_error(s, e->span, "E0200",
                     "operator '%s' requires equal integer types, found '%s' "
                     "and '%s'",
                     binop_symbol(op), lb, rb);
          return NULL;
        }
        result = lt_gen ? lt : (rt_gen ? rt : lt);
      } else if (is_rel) {
        if (!lt_gen && !rt_gen &&
            (!lang_type_is_numeric(lt) || !lang_type_is_numeric(rt) ||
             !sema_type_equal(lt, rt))) {
          char lb[128];
          char rb[128];
          lang_type_format(lt, lb, sizeof(lb));
          lang_type_format(rt, rb, sizeof(rb));
          sema_error(s, e->span, "E0200",
                     "operator '%s' requires equal numeric types, found '%s' "
                     "and '%s'",
                     binop_symbol(op), lb, rb);
          return NULL;
        }
        result = sema_prim(s, LANG_TYPE_BOOL);
      } else if (is_cmp) {
        if (lt->kind == LANG_TYPE_VOID ||
            (!lt_gen && !rt_gen && !sema_type_equal(lt, rt))) {
          char lb[128];
          char rb[128];
          lang_type_format(lt, lb, sizeof(lb));
          lang_type_format(rt, rb, sizeof(rb));
          sema_error(s, e->span, "E0200",
                     "operator '%s' requires equal operand types, found '%s' "
                     "and '%s'",
                     binop_symbol(op), lb, rb);
          return NULL;
        }
        if (!lt_gen && !rt_gen && lt->kind == LANG_TYPE_FN) {
          sema_error(s, e->span, "E0200",
                     "equality and ordering comparisons are not supported "
                     "for function values");
          return NULL;
        }
        if (!lt_gen && (lang_tuple_type_arity(lt) > 0 ||
                        lang_tuple_type_arity(rt) > 0)) {
          if (op == LANG_BIN_EQ || op == LANG_BIN_NE) {
            if (!sema_tuple_equality_comparable(s, lt, 0u)) {
              char lb[128];
              lang_type_format(lt, lb, sizeof(lb));
              sema_error(s, e->span, "E0200",
                         "equality is not supported for tuple type '%s'; "
                         "all elements must be bool, numeric, str, tuples "
                         "of those, or types with @derive(Eq)", lb);
              return NULL;
            }
          } else {
            char lb[128];
            lang_type_format(lt, lb, sizeof(lb));
            sema_error(s, e->span, "E0200",
                       "ordering comparison is not supported for tuple type "
                       "'%s'", lb);
            return NULL;
          }
        }
        if (!lt_gen && (op == LANG_BIN_EQ || op == LANG_BIN_NE) &&
            lt->kind == LANG_TYPE_NAMED && !lt->is_ptr && !lt->is_box &&
            !lt->is_view && !lt->is_dyn &&
            lang_tuple_type_arity(lt) == 0) {
          LangItem *nom = sema_lookup_nominal_item(s, lt);
          if (nom != NULL && (nom->kind == LANG_ITEM_STRUCT ||
                              nom->kind == LANG_ITEM_ENUM) &&
              !sema_named_type_has_derive_eq(s, lt, 0u)) {
            char lb[128];
            lang_type_format(lt, lb, sizeof(lb));
            sema_error(s, e->span, "E0200",
                       "equality for aggregate type '%s' requires "
                       "@derive(Eq)", lb);
            return NULL;
          }
        }
        result = sema_prim(s, LANG_TYPE_BOOL);
      } else if (is_log) {
        if ((lt->kind != LANG_TYPE_BOOL && !lt_gen) ||
            (rt->kind != LANG_TYPE_BOOL && !rt_gen)) {
          char lb[128];
          char rb[128];
          lang_type_format(lt, lb, sizeof(lb));
          lang_type_format(rt, rb, sizeof(rb));
          sema_error(s, e->span, "E0200",
                     "operator '%s' requires 'bool' operands, found '%s' and "
                     "'%s'",
                     binop_symbol(op), lb, rb);
          return NULL;
        }
        result = sema_prim(s, LANG_TYPE_BOOL);
      }
      break;
    }
    case LANG_EXPR_ASSIGN: {
      LangExpr *target = e->as.assign.target;
      LangExpr *value = e->as.assign.value;
      LangType *target_type = NULL;
      if (target->kind == LANG_EXPR_IDENT) {
        SemaSymbol *sym = find_value_symbol(s, target->as.ident.name);
        if (sym == NULL) {
          if (s->cur_fn != NULL && s->cur_fn->kind == LANG_ITEM_FN &&
              s->cur_fn->name != NULL &&
              strncmp(s->cur_fn->name, "$lang_closure", 13u) == 0) {
            sema_error(s, target->span, "E0200",
                       "closures cannot capture or assign local variable "
                       "'%s'; only non-capturing closures are supported",
                       target->as.ident.name);
            return NULL;
          }
          if (!sema_private_import_error(s, target->as.ident.name,
                                         target->span, "item")) {
            sema_error(s, target->span, "E0100", "undefined name '%s'",
                       target->as.ident.name);
          }
          return NULL;
        }
        if (sym->kind != SYM_VAR && sym->kind != SYM_GLOBAL) {
          sema_error(s, target->span, "E0200",
                     "cannot assign to '%s'", target->as.ident.name);
          return NULL;
        }
        target_type = sym->type;
      } else if (target->kind == LANG_EXPR_UNARY &&
                 target->as.unary.op == LANG_UN_DEREF) {
        LangType *bt = check_expr(s, target, NULL);
        if (bt == NULL) {
          return NULL;
        }
        target_type = bt;
      } else if (target->kind == LANG_EXPR_FIELD ||
                 target->kind == LANG_EXPR_INDEX) {
        LangExpr *base = target->kind == LANG_EXPR_FIELD
                             ? target->as.field.base
                             : target->as.index.base;
        if (base->kind != LANG_EXPR_IDENT && base->kind != LANG_EXPR_FIELD &&
            base->kind != LANG_EXPR_INDEX &&
            !(base->kind == LANG_EXPR_UNARY &&
              base->as.unary.op == LANG_UN_DEREF)) {
          sema_error(s, target->span, "E0200",
                     "assignment target is not assignable");
          return NULL;
        }
        LangType *bt = check_expr(s, target, NULL);
        if (bt == NULL) {
          return NULL;
        }
        target_type = bt;
      } else {
        sema_error(s, target->span, "E0200",
                   "assignment target is not assignable");
        return NULL;
      }
      LangType *vt = check_expr(s, value, target_type);
      if (vt == NULL) {
        return NULL;
      }
      if (!sema_check_expected(s, target_type, vt, value->span,
                               "assignment type mismatch")) {
        return NULL;
      }
      if (target->kind != LANG_EXPR_IDENT && target_type != NULL &&
          sema_type_contains_drop(s, target_type, 0u)) {
        int local_place = 0;
        if (target->kind == LANG_EXPR_FIELD ||
            target->kind == LANG_EXPR_INDEX) {
          const LangExpr *root = target;
          while (root != NULL &&
                 (root->kind == LANG_EXPR_FIELD ||
                  root->kind == LANG_EXPR_INDEX)) {
            root = root->kind == LANG_EXPR_FIELD ? root->as.field.base
                                                 : root->as.index.base;
          }
          if (root != NULL && root->kind == LANG_EXPR_IDENT) {
            SemaSymbol *rs = find_value_symbol(s, root->as.ident.name);
            if (rs != NULL && rs->kind == SYM_VAR && rs->type != NULL &&
                !rs->type->is_view) {
              local_place = 1;
            }
          }
        }
        if (!local_place) {
          sema_error(s, target->span, "E0200",
                     "assignment overwrite of a drop-typed place through a "
                     "view, Box, or non-local root is not supported");
          return NULL;
        }
      }
      result = target_type;
      break;
    }
    case LANG_EXPR_CALL: {
      if (e->as.call.callee != NULL &&
          e->as.call.callee->kind == LANG_EXPR_IDENT) {
        SemaSymbol *csym = find_value_symbol(
            s, e->as.call.callee->as.ident.name);
        if (csym != NULL && csym->kind != SYM_FN && csym->type != NULL &&
            csym->type->kind == LANG_TYPE_FN) {
          e->as.call.callee->type = csym->type;
          result = sema_check_indirect_call(s, e, csym->type, expected);
          if (result == NULL) {
            return NULL;
          }
          e->type = result;
          return result;
        }
      }
      if (e->as.call.callee != NULL &&
          e->as.call.callee->kind == LANG_EXPR_FIELD) {
        result = sema_check_method_call(s, e, expected);
        if (result == NULL) {
          return NULL;
        }
        break;
      }
      if (e->as.call.callee != NULL &&
          e->as.call.callee->kind == LANG_EXPR_IDENT) {
        const char *cname = e->as.call.callee->as.ident.name;
        if (strcmp(cname, LANG_INTERP_TO_STR) == 0) {
          result = sema_check_interp_hole(s, e);
          break;
        }
        if (find_value_symbol(s, cname) == NULL) {
          LangType *bb = sema_check_box_call(s, e, cname, expected);
          if (bb != NULL) {
            result = bb;
            break;
          }
          if (s->failed) {
            return NULL;
          }
          LangType *cb = sema_check_concurrency_call(s, e, cname, expected);
          if (cb != NULL) {
            result = cb;
            break;
          }
          if (s->failed) {
            return NULL;
          }
        }
      }
      LangType **targs = e->as.call.type_args;
      size_t n_targs = e->as.call.n_type_args;
      for (size_t i = 0; i < n_targs; i++) {
        LangType *rt = sema_resolve_type(s, targs[i]);
        if (rt == NULL) {
          return NULL;
        }
        targs[i] = rt;
      }
      LangExpr *callee = e->as.call.callee;
      LangItem *fn_item = NULL;
      LangItem *struct_ctor = NULL;
      LangItem *enum_item = NULL;
      LangVariant *enum_variant = NULL;
      LangType *enum_type = NULL;
      if (callee->kind == LANG_EXPR_IDENT) {
        SemaSymbol *sym = find_value_symbol(s, callee->as.ident.name);
        if (sym == NULL) {
          /* Struct constructor call: `Point(3, 4)` is sugar for building the
           * struct from its fields in declaration order. IR lowering turns it
           * into a dedicated constructor op; sema only validates the fields. */
          SemaSymbol *tsym = find_type_symbol(s, callee->as.ident.name);
          if (tsym != NULL && tsym->kind == SYM_STRUCT &&
              tsym->item != NULL) {
            struct_ctor = tsym->item;
          } else if (tsym != NULL && tsym->kind == SYM_ENUM) {
            sema_error(s, callee->span, "E0200",
                       "cannot call enum type '%s'; use '%s::Variant'",
                       callee->as.ident.name, callee->as.ident.name);
            return NULL;
          } else if (!sema_private_import_error(s, callee->as.ident.name,
                                                callee->span, "item")) {
            sema_error(s, callee->span, "E0100", "undefined name '%s'",
                       callee->as.ident.name);
            return NULL;
          } else {
            return NULL;
          }
        } else if (sym->kind != SYM_FN || sym->item == NULL) {
          sema_error(s, callee->span, "E0200",
                     "cannot call non-function '%s'", callee->as.ident.name);
          return NULL;
        } else {
          fn_item = sym->item;
        }
      } else if (callee->kind == LANG_EXPR_PATH) {
        LangNamePath *cpath = &callee->as.path.path;
        if ((cpath->count == 2 || cpath->count == 3) && cpath->parts != NULL &&
            cpath->parts[0] != NULL && cpath->parts[1] != NULL) {
          SemaSymbol *gsym = find_type_symbol(s, cpath->parts[0]);
          if (gsym != NULL && gsym->kind == SYM_GENERIC_PARAM) {
            LangType *proj = sema_validate_generic_assoc_proj(
                s, cpath->parts[0], cpath->parts[1], callee->span);
            if (proj == NULL) {
              return NULL;
            }
            for (size_t i = 0; i < e->as.call.n_args; i++) {
              if (check_expr(s, e->as.call.args[i], NULL) == NULL) {
                return NULL;
              }
            }
            result = proj;
            break;
          }
        }
        if (cpath->count == 2 && cpath->parts != NULL &&
            cpath->parts[0] != NULL && cpath->parts[1] != NULL) {
          SemaSymbol *msym = find_type_symbol(s, cpath->parts[0]);
          if (msym != NULL && msym->item != NULL &&
              (msym->kind == SYM_STRUCT || msym->kind == SYM_ENUM)) {
            LangType *nt = sema_make_named(s, msym->name, callee->span);
            int mamb = 0;
            const LangItem *mcam = NULL;
            if (nt != NULL) {
              mcam = sema_find_impl_method(s, nt, cpath->parts[1], &mamb);
            }
            if (mamb) {
              sema_error(s, callee->span, "E0200",
                         "ambiguous method '%s::%s'; multiple trait impls "
                         "provide it",
                         cpath->parts[0], cpath->parts[1]);
              return NULL;
            }
            if (mcam != NULL) {
              LangType *ct = check_expr(s, callee, NULL);
              if (ct == NULL) {
                return NULL;
              }
              if (ct->kind != LANG_TYPE_FN) {
                sema_error(s, callee->span, "E0200",
                           "method path is not a function value");
                return NULL;
              }
              callee->type = ct;
              result = sema_check_indirect_call(s, e, ct, expected);
              if (result == NULL) {
                return NULL;
              }
              e->type = result;
              return result;
            }
          }
          LangItem *svc =
              sema_find_effect_item(s, LANG_ITEM_SERVICE, cpath->parts[0]);
          if (svc != NULL) {
            int known_op = 0;
            for (size_t m = 0; m < svc->as.service_decl.n_methods; m++) {
              LangItem *sm = svc->as.service_decl.methods[m];
              if (sm != NULL && sm->kind == LANG_ITEM_FN &&
                  sm->name != NULL &&
                  strcmp(sm->name, cpath->parts[1]) == 0) {
                known_op = 1;
                break;
              }
            }
            if (!known_op) {
              sema_error(s, callee->span, "E0100",
                         "service '%s' has no operation '%s'", svc->name,
                         cpath->parts[1]);
              return NULL;
            }
            if (!sema_effect_name_available(s, svc->name)) {
              const char *caller =
                  s->cur_fn != NULL && s->cur_fn->name != NULL
                      ? s->cur_fn->name
                      : "<top-level>";
              sema_error(s, callee->span, "E0370",
                         "call to service operation '%s::%s' requires "
                         "effect '%s' not declared in 'needs' or 'provide' "
                         "of '%s'",
                         svc->name, cpath->parts[1], svc->name, caller);
              return NULL;
            }
            const LangItem *prov = NULL;
            const LangEffectProvide *pv = sema_find_provider_binding(
                s, svc->name, &prov);
            const char *caller =
                s->cur_fn != NULL && s->cur_fn->name != NULL
                    ? s->cur_fn->name
                    : "<top-level>";
            if (pv == NULL || !pv->has_provider) {
              sema_error(s, callee->span, "E0373",
                         "service '%s' has no provider binding in '%s'",
                         svc->name, caller);
              return NULL;
            }
            if (prov == NULL) {
              sema_error(s, callee->span, "E0373",
                         "service '%s' provider cannot be resolved in '%s'",
                         svc->name, caller);
              return NULL;
            }
            sema_error(s, callee->span, "E0373",
                       "service '%s' operation '%s' has no matching provider "
                       "operation",
                       svc->name, cpath->parts[1]);
            return NULL;
          }
        }
        if (cpath->count == 2) {
          SemaSymbol *sym = find_type_symbol(s, cpath->parts[0]);
          if (sym != NULL && sym->kind == SYM_ENUM) {
            LangItem *eitem = sym->item;
            for (size_t i = 0; i < eitem->as.enum_decl.n_variants; i++) {
              if (strcmp(eitem->as.enum_decl.variants[i].name,
                         cpath->parts[1]) == 0) {
                enum_variant = &eitem->as.enum_decl.variants[i];
                break;
              }
            }
            if (enum_variant == NULL) {
              sema_error(s, callee->span, "E0100",
                         "enum '%s' has no variant '%s'", sym->name,
                         cpath->parts[1]);
              return NULL;
            }
            enum_item = eitem;
            enum_type = sema_make_named(s, sym->name, callee->span);
            if (enum_type == NULL) {
              return NULL;
            }
          }
        }
        if (enum_variant == NULL) {
          char pbuf[160];
          format_path_lang(cpath, pbuf, sizeof(pbuf));
          if (!sema_private_import_error(s, cpath->parts[0], callee->span,
                                         "item")) {
            sema_error(s, callee->span, "E0100", "undefined name '%s'", pbuf);
          }
          return NULL;
        }
      } else {
        LangType *ct = check_expr(s, callee, NULL);
        if (ct == NULL) {
          return NULL;
        }
        if (ct->kind == LANG_TYPE_FN) {
          callee->type = ct;
          result = sema_check_indirect_call(s, e, ct, expected);
          if (result == NULL) {
            return NULL;
          }
          e->type = result;
          return result;
        }
        sema_error(s, callee->span, "E0200",
                   "expression is not callable");
        return NULL;
      }
      if (struct_ctor != NULL) {
        if (struct_ctor->n_generics > 0) {
          if (n_targs != struct_ctor->n_generics) {
            sema_error(s, e->span, "E0201",
                       "struct '%s' expects %zu type argument(s), got %zu",
                       struct_ctor->name, struct_ctor->n_generics, n_targs);
            return NULL;
          }
        } else if (n_targs > 0) {
          sema_error(s, e->span, "E0201",
                     "struct constructor takes no type arguments");
          return NULL;
        }
        size_t n_fields = struct_ctor->as.struct_decl.n_fields;
        if (e->as.call.n_args != n_fields) {
          sema_error(s, e->span, "E0201",
                     "struct '%s' expects %zu field value(s), got %zu",
                     struct_ctor->name, n_fields, e->as.call.n_args);
          return NULL;
        }
        for (size_t i = 0; i < n_fields; i++) {
          LangType *ftype = struct_ctor->as.struct_decl.fields[i].type;
          if (ftype == NULL) {
            sema_error(s, e->span, "E0200", "field has unknown type");
            return NULL;
          }
          ftype = sema_subst_type(s, ftype, struct_ctor, targs, n_targs, 0);
          if (ftype == NULL) {
            return NULL;
          }
          LangType *at = check_expr(s, e->as.call.args[i], ftype);
          if (at == NULL) {
            return NULL;
          }
          if (!sema_check_expected(s, ftype, at, e->as.call.args[i]->span,
                                   "field type mismatch")) {
            return NULL;
          }
        }
        result = sema_make_named(s, struct_ctor->name, e->span);
        if (result == NULL) {
          return NULL;
        }
        if (struct_ctor->n_generics > 0) {
          result = sema_named_with_args(s, result, targs,
                                        struct_ctor->n_generics, e->span);
          if (result == NULL) {
            return NULL;
          }
        }
        break;
      }
      if (enum_variant != NULL) {
        LangType **eargs = NULL;
        size_t n_eargs = 0;
        if (enum_item != NULL && enum_item->n_generics > 0) {
          n_eargs = enum_item->n_generics;
          eargs = (LangType **)sema_alloc(s, sizeof(LangType *) * n_eargs);
          if (eargs == NULL) {
            return NULL;
          }
          memset(eargs, 0, sizeof(LangType *) * n_eargs);
          if (n_targs > 0) {
            if (n_targs != n_eargs) {
              sema_error(s, e->span, "E0201",
                         "enum '%s' expects %zu type argument(s), got %zu",
                         enum_item->name, n_eargs, n_targs);
              return NULL;
            }
            for (size_t i = 0; i < n_eargs; i++) {
              eargs[i] = targs[i];
            }
          } else {
            (void)sema_expected_generic_args(expected, enum_item, eargs,
                                             n_eargs);
          }
        } else if (n_targs > 0) {
          sema_error(s, e->span, "E0201",
                     "enum variant constructor takes no type arguments");
          return NULL;
        }
        if (e->as.call.n_args != enum_variant->n_payload) {
          sema_error(s, e->span, "E0201",
                     "enum variant expects %zu argument(s), got %zu",
                     enum_variant->n_payload, e->as.call.n_args);
          return NULL;
        }
        for (size_t i = 0; i < e->as.call.n_args; i++) {
          LangType *ptype = enum_variant->payload[i];
          if (ptype == NULL) {
            sema_error(s, e->span, "E0200",
                       "enum variant payload has unknown type");
            return NULL;
          }
          LangType *at = NULL;
          if (n_eargs > 0 && sema_type_contains_generic(s, ptype)) {
            at = check_expr(s, e->as.call.args[i], NULL);
            if (at == NULL) {
              return NULL;
            }
            if (!sema_unify_template(s, ptype, at, enum_item, eargs,
                                     n_eargs)) {
              sema_error(s, e->as.call.args[i]->span, "E0200",
                         "argument type mismatch");
              return NULL;
            }
          } else {
            if (n_eargs > 0) {
              ptype = sema_subst_type(s, ptype, enum_item, eargs, n_eargs, 0);
              if (ptype == NULL) {
                return NULL;
              }
            }
            at = check_expr(s, e->as.call.args[i], ptype);
            if (at == NULL) {
              return NULL;
            }
            if (!sema_check_expected(s, ptype, at, e->as.call.args[i]->span,
                                     "argument type mismatch")) {
              return NULL;
            }
          }
        }
        if (n_eargs > 0) {
          for (size_t i = 0; i < n_eargs; i++) {
            if (eargs[i] == NULL) {
              sema_error(s, e->span, "E0201",
                         "cannot infer type argument(s) for enum '%s'",
                         enum_item->name);
              return NULL;
            }
          }
          /* Validate generic payload arguments against the inferred
           * substitution. */
          for (size_t i = 0; i < e->as.call.n_args; i++) {
            LangType *ptype = enum_variant->payload[i];
            if (ptype == NULL ||
                !sema_type_contains_generic(s, ptype) ||
                e->as.call.args[i]->type == NULL) {
              continue;
            }
            LangType *sub =
                sema_subst_type(s, ptype, enum_item, eargs, n_eargs, 0);
            if (sub == NULL) {
              return NULL;
            }
            if (!sema_check_expected(s, sub, e->as.call.args[i]->type,
                                     e->as.call.args[i]->span,
                                     "argument type mismatch")) {
              return NULL;
            }
          }
          enum_type = sema_named_with_args(s, enum_type, eargs, n_eargs,
                                           e->span);
          if (enum_type == NULL) {
            return NULL;
          }
        }
        result = enum_type;
        break;
      }
      FnSig sig;
      if (!item_get_fn_sig(fn_item, &sig)) {
        sema_error(s, callee->span, "E0200", "cannot call non-function");
        return NULL;
      }
      if (n_targs > 0 && n_targs != sig.n_generics) {
        sema_error(s, e->span, "E0201",
                   "function '%s' expects %zu type argument(s), got %zu",
                   fn_item->name, sig.n_generics, n_targs);
        return NULL;
      }
      if (e->as.call.n_args != sig.n_params) {
        sema_error(s, e->span, "E0201",
                   "function '%s' expects %zu argument(s), got %zu",
                   fn_item->name, sig.n_params, e->as.call.n_args);
        return NULL;
      }
      int infer = sig.n_generics > 0 && n_targs == 0;
      LangType **inferred = NULL;
      if (infer) {
        inferred = (LangType **)sema_alloc(
            s, sizeof(LangType *) * sig.n_generics);
        if (inferred == NULL) {
          return NULL;
        }
        memset(inferred, 0, sizeof(LangType *) * sig.n_generics);
        if (expected != NULL && sig.ret != NULL) {
          (void)sema_unify_template(s, sig.ret, expected, fn_item, inferred,
                                    sig.n_generics);
        }
      }
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        LangType *ptype = sig.params[i].type;
        if (ptype == NULL) {
          sema_error(s, e->span, "E0200", "parameter has unknown type");
          return NULL;
        }
        if (infer && (sema_type_contains_generic(s, ptype) ||
                      sema_type_mentions_owner_generic(ptype, fn_item))) {
          LangType *at = check_expr(s, e->as.call.args[i], NULL);
          if (at == NULL) {
            return NULL;
          }
          if (!sema_unify_template(s, ptype, at, fn_item, inferred,
                                   sig.n_generics)) {
            sema_error(s, e->as.call.args[i]->span, "E0200",
                       "argument type mismatch");
            return NULL;
          }
        } else {
          ptype = sema_subst_type(s, ptype, fn_item,
                                  infer ? inferred : targs,
                                  infer ? sig.n_generics : n_targs, 0);
          if (ptype == NULL) {
            return NULL;
          }
          LangType *at = NULL;
          if (sema_is_fn_generic(ptype, fn_item)) {
            at = check_expr(s, e->as.call.args[i], NULL);
            if (at == NULL) {
              return NULL;
            }
          } else {
            at = check_expr(s, e->as.call.args[i], ptype);
            if (at == NULL) {
              return NULL;
            }
            if (!sema_check_expected(s, ptype, at, e->as.call.args[i]->span,
                                     "argument type mismatch")) {
              return NULL;
            }
          }
        }
      }
      if (infer) {
        for (size_t i = 0; i < sig.n_generics; i++) {
          if (inferred[i] == NULL) {
            sema_error(s, e->span, "E0201",
                       "cannot infer type argument(s) for function '%s'",
                       fn_item->name);
            return NULL;
          }
        }
        /* Re-validate arguments whose template payload had generic parts
         * once all arguments are inferred (e.g. pair(1, 2i64)). */
        for (size_t i = 0; i < e->as.call.n_args; i++) {
          LangType *ptype = sig.params[i].type;
          if (ptype == NULL ||
              !sema_type_contains_generic(s, ptype) ||
              e->as.call.args[i]->type == NULL) {
            continue;
          }
          LangType *sub = sema_subst_type(s, ptype, fn_item, inferred,
                                          sig.n_generics, 0);
          if (sub == NULL) {
            return NULL;
          }
          if (!sema_check_expected(s, sub, e->as.call.args[i]->type,
                                   e->as.call.args[i]->span,
                                   "argument type mismatch")) {
            return NULL;
          }
        }
        LangType **stored = (LangType **)sema_alloc(
            s, sizeof(LangType *) * sig.n_generics);
        if (stored == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < sig.n_generics; i++) {
          stored[i] = inferred[i];
        }
        e->as.call.type_args = stored;
        e->as.call.n_type_args = sig.n_generics;
        targs = stored;
        n_targs = sig.n_generics;
      }
      if (fn_item != NULL && fn_item->kind == LANG_ITEM_EXTERN) {
        const char *abi = fn_item->as.extern_decl.extern_name;
        int is_lang_abi =
            abi != NULL &&
            (strcmp(abi, "lang") == 0 || strcmp(abi, "\"lang\"") == 0);
        if (!is_lang_abi && s->unchecked_depth == 0) {
          sema_error(s, e->span, "E0200",
                     "call to extern function '%s' requires an unchecked "
                     "block",
                     fn_item->name != NULL ? fn_item->name : "<anonymous>");
          return NULL;
        }
      }
      sema_check_call_effects(s, fn_item, e->span);
      if (s->failed) {
        return NULL;
      }
      if (sig.ret == NULL) {
        result = sema_prim(s, LANG_TYPE_VOID);
      } else {
        result = sema_subst_type(s, sig.ret, fn_item, targs, n_targs, 0);
        if (result == NULL) {
          return NULL;
        }
      }
      break;
    }
    case LANG_EXPR_INDEX: {
      LangType *bt = check_expr(s, e->as.index.base, NULL);
      if (bt == NULL) {
        return NULL;
      }
      LangType *it = check_expr(s, e->as.index.index, NULL);
      if (it == NULL) {
        return NULL;
      }
      if (!lang_type_is_integer(it)) {
        char ib[128];
        lang_type_format(it, ib, sizeof(ib));
        sema_error(s, e->as.index.index->span, "E0200",
                   "index must be an integer type, found '%s'", ib);
        return NULL;
      }
      if (bt->kind == LANG_TYPE_ARRAY) {
        result = bt->elem;
      } else if (bt->kind == LANG_TYPE_STR) {
        result = sema_prim(s, LANG_TYPE_U8);
      } else {
        char bb[128];
        lang_type_format(bt, bb, sizeof(bb));
        sema_error(s, e->span, "E0200", "cannot index value of type '%s'", bb);
        return NULL;
      }
      break;
    }
    case LANG_EXPR_FIELD: {
      LangType *bt = check_expr(s, e->as.field.base, NULL);
      if (bt == NULL) {
        return NULL;
      }
      if (lang_tuple_type_arity(bt) > 0) {
        LangType **elems = NULL;
        size_t nelems = 0;
        if (!lang_tuple_type_elements(bt, &elems, &nelems)) {
          char bb[128];
          lang_type_format(bt, bb, sizeof(bb));
          sema_error(s, e->span, "E0200",
                     "cannot resolve tuple type '%s'", bb);
          return NULL;
        }
        const char *fld = e->as.field.field;
        if (fld == NULL || fld[0] == '\0') {
          sema_error(s, e->span, "E0100", "invalid tuple element index");
          return NULL;
        }
        unsigned long idx = 0;
        for (const char *p = fld; *p != '\0'; p++) {
          if (*p < '0' || *p > '9') {
            sema_error(s, e->span, "E0100",
                       "tuple has no named field '%s'; use a numeric index "
                       "like .0", fld);
            return NULL;
          }
          idx = idx * 10u + (unsigned long)(*p - '0');
          if (idx > 1024u) {
            break;
          }
        }
        if (idx >= nelems) {
          char bb[128];
          lang_type_format(bt, bb, sizeof(bb));
          sema_error(s, e->span, "E0201",
                     "tuple '%s' has no element index .%s (arity %zu)", bb,
                     fld, nelems);
          return NULL;
        }
        result = elems[idx];
        break;
      }
      if (bt->kind != LANG_TYPE_NAMED || bt->path.count != 1 ||
          bt->path.parts == NULL) {
        char bb[128];
        lang_type_format(bt, bb, sizeof(bb));
        sema_error(s, e->span, "E0200",
                   "field access on non-struct type '%s'", bb);
        return NULL;
      }
      SemaSymbol *sym = find_type_symbol(s, bt->path.parts[0]);
      if (sym == NULL) {
        sema_error(s, e->span, "E0100", "undefined type '%s'",
                   bt->path.parts[0]);
        return NULL;
      }
      if (sym->kind != SYM_STRUCT) {
        char bb[128];
        lang_type_format(bt, bb, sizeof(bb));
        sema_error(s, e->span, "E0200",
                   "field access on non-struct type '%s'", bb);
        return NULL;
      }
      LangItem *sitem = sym->item;
      LangType *field_type = NULL;
      for (size_t i = 0; i < sitem->as.struct_decl.n_fields; i++) {
        if (strcmp(sitem->as.struct_decl.fields[i].name,
                   e->as.field.field) == 0) {
          field_type = sitem->as.struct_decl.fields[i].type;
          break;
        }
      }
      if (field_type == NULL) {
        int ambiguous = 0;
        const LangItem *mi = sema_find_impl_method(
            s, bt, e->as.field.field, &ambiguous);
        if (mi != NULL || ambiguous) {
          sema_error(s, e->span, "E0200",
                     "method '%s' cannot be used as a function value; "
                     "bound receiver methods require closures, which are "
                     "not supported",
                     e->as.field.field);
          return NULL;
        }
        sema_error(s, e->span, "E0100",
                   "struct '%s' has no field '%s'", sym->name,
                   e->as.field.field);
        return NULL;
      }
      result = sema_subst_type(s, field_type, sitem, bt->generic_args,
                               bt->n_generic_args, 0);
      if (result == NULL) {
        return NULL;
      }
      break;
    }
    case LANG_EXPR_ARRAY: {
      LangType *exp_elem = NULL;
      int64_t exp_len = -1;
      if (expected != NULL && expected->kind == LANG_TYPE_ARRAY) {
        exp_elem = expected->elem;
        exp_len = expected->array_len;
      }
      LangType *elem_type = exp_elem;
      if (e->as.array.count == 0) {
        if (expected != NULL && expected->kind == LANG_TYPE_ARRAY &&
            exp_len <= 0) {
          result = expected;
          break;
        }
        sema_error(s, e->span, "E0200",
                   "cannot infer element type of empty array literal");
        return NULL;
      }
      for (size_t i = 0; i < e->as.array.count; i++) {
        LangType *et = check_expr(s, e->as.array.elems[i], elem_type);
        if (et == NULL) {
          return NULL;
        }
        if (elem_type == NULL) {
          elem_type = et;
        } else if (!sema_check_expected(s, elem_type, et,
                                        e->as.array.elems[i]->span,
                                        "array element type mismatch")) {
          return NULL;
        }
      }
      if (exp_len >= 0 &&
          (uint64_t)exp_len != (uint64_t)e->as.array.count) {
        sema_error(s, e->span, "E0200",
                   "array literal has %zu element(s), expected %lld",
                   e->as.array.count, (long long)exp_len);
        return NULL;
      }
      LangType *arr = (LangType *)sema_alloc(s, sizeof(LangType));
      if (arr == NULL) {
        return NULL;
      }
      arr->kind = LANG_TYPE_ARRAY;
      arr->span = e->span;
      arr->elem = elem_type;
      arr->array_len = (int64_t)e->as.array.count;
      result = arr;
      break;
    }
    case LANG_EXPR_TUPLE: {
      size_t count = e->as.tuple.count;
      if (count < 2u) {
        sema_error(s, e->span, "E0201",
                   "tuple literal must have at least 2 elements");
        return NULL;
      }
      LangType **exp_elems = NULL;
      size_t exp_n = 0;
      int has_exp = expected != NULL && lang_tuple_type_arity(expected) > 0;
      if (has_exp) {
        if ((size_t)lang_tuple_type_arity(expected) != count) {
          sema_error(s, e->span, "E0201",
                     "tuple literal has %zu element(s), expected %zu",
                     count, (size_t)lang_tuple_type_arity(expected));
          return NULL;
        }
        if (!lang_tuple_type_elements(expected, &exp_elems, &exp_n)) {
          exp_n = 0;
        }
        has_exp = exp_n == count;
      }
      LangType **types = (LangType **)sema_alloc(
          s, sizeof(LangType *) * count);
      if (types == NULL) {
        return NULL;
      }
      for (size_t i = 0; i < count; i++) {
        LangType *want = has_exp ? exp_elems[i] : NULL;
        LangType *et = check_expr(s, e->as.tuple.elems[i], want);
        if (et == NULL) {
          return NULL;
        }
        if (want != NULL) {
          if (!sema_check_expected(s, want, et,
                                   e->as.tuple.elems[i]->span,
                                   "tuple element type mismatch")) {
            return NULL;
          }
          et = want;
        }
        if (et->kind == LANG_TYPE_VOID) {
          sema_error(s, e->as.tuple.elems[i]->span, "E0200",
                     "tuple element cannot have type void");
          return NULL;
        }
        if (sema_type_stores_view(et)) {
          sema_error(s, e->as.tuple.elems[i]->span, "E0200",
                     "tuple element type cannot be a view type");
          return NULL;
        }
        types[i] = et;
      }
      if (has_exp && expected != NULL) {
        result = expected;
      } else {
        result = sema_make_tuple_type(s, types, count, e->span);
        if (result == NULL) {
          return NULL;
        }
      }
      break;
    }
    case LANG_EXPR_BLOCK: {
      if (!check_block(s, e->as.block.block, 1)) {
        return NULL;
      }
      result = sema_prim(s, LANG_TYPE_VOID);
      break;
    }
    case LANG_EXPR_CAST: {
      LangType *tt = sema_resolve_type(s, e->as.cast.type);
      if (tt == NULL) {
        return NULL;
      }
      e->as.cast.type = tt;
      LangType *ot = check_expr(s, e->as.cast.operand, NULL);
      if (ot == NULL) {
        return NULL;
      }
      if (tt->is_dyn) {
        int dyn_ok = 0;
        if (!ot->is_dyn && sema_type_implements_dyn(s, ot, tt)) {
          dyn_ok = 1;
        } else if (ot->is_dyn &&
                   (sema_type_equal(ot, tt) ||
                    sema_dyn_is_supertrait(s, ot, tt, 0))) {
          dyn_ok = 1;
        }
        if (!dyn_ok) {
          char sb[128];
          char tb[128];
          lang_type_format(ot, sb, sizeof(sb));
          lang_type_format(tt, tb, sizeof(tb));
          sema_error(s, e->span, "E0200",
                     "cast from '%s' to '%s' is not supported", sb, tb);
          return NULL;
        }
        result = tt;
        break;
      }
      int src_ok = lang_type_is_numeric(ot) || ot->kind == LANG_TYPE_BOOL;
      int dst_ok = lang_type_is_numeric(tt) || tt->kind == LANG_TYPE_BOOL;
      if (!src_ok || !dst_ok) {
        char sb[128];
        char tb[128];
        lang_type_format(ot, sb, sizeof(sb));
        lang_type_format(tt, tb, sizeof(tb));
        sema_error(s, e->span, "E0200",
                   "cast from '%s' to '%s' is not supported", sb, tb);
        return NULL;
      }
      if (ot->kind == LANG_TYPE_BOOL && lang_type_is_float(tt)) {
        sema_error(s, e->span, "E0200",
                   "cast from 'bool' to a float type is not allowed");
        return NULL;
      }
      if (lang_type_is_integer(ot) && tt->kind == LANG_TYPE_BOOL) {
        sema_error(s, e->span, "E0200",
                   "cast from an integer to 'bool' is not allowed");
        return NULL;
      }
      if (s->unchecked_depth > 0) {
        e->as.cast.unchecked = 1;
      }
      result = tt;
      break;
    }
    case LANG_EXPR_SPAWN: {
      LangExpr *inner = e->as.spawn.call;
      if (inner == NULL || inner->kind != LANG_EXPR_CALL ||
          inner->as.call.callee == NULL ||
          inner->as.call.callee->kind != LANG_EXPR_IDENT) {
        sema_error(s, e->span, "E0001",
                   "'spawn' expects a direct function call, e.g. spawn f(x)");
        return NULL;
      }
      const char *fname = inner->as.call.callee->as.ident.name;
      SemaSymbol *fsym = find_value_symbol(s, fname);
      if (fsym == NULL || fsym->kind != SYM_FN || fsym->item == NULL ||
          fsym->item->kind != LANG_ITEM_FN ||
          fsym->item->as.fn.body == NULL) {
        sema_error(s, inner->as.call.callee->span, "E0200",
                   "'spawn' target '%s' must be a non-extern function with a "
                   "body", fname != NULL ? fname : "?");
        return NULL;
      }
      if (inner->as.call.n_args > 6) {
        sema_error(s, e->span, "E0201",
                   "'spawn' supports at most 6 arguments (scalar moves)");
        return NULL;
      }
      if (e->as.spawn.delay != NULL) {
        LangType *dt = check_expr(s, e->as.spawn.delay,
                                  sema_prim(s, LANG_TYPE_I64));
        if (dt == NULL) {
          return NULL;
        }
        if (!sema_type_is_integer_kind(dt)) {
          sema_error(s, e->as.spawn.delay->span, "E0200",
                     "spawn delay must be an integer nanosecond value");
          return NULL;
        }
      }
      LangType *rt = check_expr(s, inner, NULL);
      if (rt == NULL) {
        return NULL;
      }
      for (size_t ai = 0; ai < inner->as.call.n_args; ai++) {
        LangType *at = inner->as.call.args[ai]->type;
        int ok = at != NULL && at->kind != LANG_TYPE_VOID &&
                 sema_type_is_chan_elem(s, at);
        if (!ok) {
          char ab[128];
          lang_type_format(at, ab, sizeof(ab));
          sema_error(s, inner->as.call.args[ai]->span, "E0200",
                     "'spawn' argument must satisfy Send and be non-void, "
                     "found '%s'", ab);
          return NULL;
        }
      }
      if (!sema_type_is_send(s, rt, 0)) {
        char rb[128];
        lang_type_format(rt, rb, sizeof(rb));
        sema_error(s, e->span, "E0200",
                   "task return type '%s' does not satisfy Send", rb);
        return NULL;
      }
      result = sema_special_named(s, "Task", rt, e->span);
      break;
    }
    case LANG_EXPR_TIMER: {
      LangExpr *inner = e->as.timer.call;
      if (inner == NULL || inner->kind != LANG_EXPR_CALL ||
          inner->as.call.callee == NULL ||
          inner->as.call.callee->kind != LANG_EXPR_IDENT) {
        sema_error(s, e->span, "E0001",
                   "'timer' expects a direct function call, e.g. timer f(x)");
        return NULL;
      }
      const char *fname = inner->as.call.callee->as.ident.name;
      SemaSymbol *fsym = find_value_symbol(s, fname);
      if (fsym == NULL || fsym->kind != SYM_FN || fsym->item == NULL ||
          fsym->item->kind != LANG_ITEM_FN ||
          fsym->item->as.fn.body == NULL) {
        sema_error(s, inner->as.call.callee->span, "E0200",
                   "'timer' target '%s' must be a non-extern function with a "
                   "body", fname != NULL ? fname : "?");
        return NULL;
      }
      if (inner->as.call.n_args > 6) {
        sema_error(s, e->span, "E0201",
                   "'timer' supports at most 6 arguments (scalar moves)");
        return NULL;
      }
      LangType *rt = check_expr(s, inner, NULL);
      if (rt == NULL) {
        return NULL;
      }
      if (rt->kind != LANG_TYPE_VOID) {
        char rb[128];
        lang_type_format(rt, rb, sizeof(rb));
        sema_error(s, e->span, "E0200",
                   "'timer' callback must return void, found '%s'", rb);
        return NULL;
      }
      for (size_t ai = 0; ai < inner->as.call.n_args; ai++) {
        LangType *at = inner->as.call.args[ai]->type;
        int ok = at != NULL && at->kind != LANG_TYPE_VOID &&
                 sema_type_is_chan_elem(s, at);
        if (!ok) {
          char ab[128];
          lang_type_format(at, ab, sizeof(ab));
          sema_error(s, inner->as.call.args[ai]->span, "E0200",
                     "'timer' argument must satisfy Send and be non-void, "
                     "found '%s'", ab);
          return NULL;
        }
      }
      result = sema_special_named(s, "Timer", NULL, e->span);
      break;
    }
    case LANG_EXPR_TRY: {
      if (s->defer_depth > 0 || s->drop_depth > 0) {
        sema_error(s, e->span, "E0200",
                   "cannot use '?' inside a defer or drop body");
        return NULL;
      }
      LangType *ot = check_expr(s, e->as.try_expr.operand, NULL);
      if (ot == NULL) {
        return NULL;
      }
      if (sema_type_contains_drop(s, ot, 0u)) {
        sema_error(s, e->span, "E0200",
                   "operator '?' over a drop-typed value is not supported; "
                   "match explicitly");
        return NULL;
      }
      LangTryShape oshape;
      LangType *ook = NULL;
      LangType *oerr = NULL;
      if (!sema_try_type_info(s, ot, &oshape, NULL, &ook, &oerr)) {
        char ob[128];
        lang_type_format(ot, ob, sizeof(ob));
        sema_error(s, e->span, "E0200",
                   "operator '?' requires a Result or Option enum, found '%s'",
                   ob);
        return NULL;
      }
      LangType *ret = s->cur_fn != NULL ? s->cur_return : NULL;
      if (ret == NULL || ret->kind == LANG_TYPE_VOID) {
        sema_error(s, e->span, "E0200",
                   "cannot use '?' in a function without a compatible return "
                   "type");
        return NULL;
      }
      LangTryShape rshape;
      LangType *rok = NULL;
      LangType *rerr = NULL;
      if (!sema_try_type_info(s, ret, &rshape, NULL, &rok, &rerr)) {
        char rb[128];
        lang_type_format(ret, rb, sizeof(rb));
        sema_error(s, e->span, "E0200",
                   "cannot use '?' in a function returning '%s'", rb);
        return NULL;
      }
      if (oshape.kind != rshape.kind) {
        char sb[128];
        char rb[128];
        lang_type_format(ot, sb, sizeof(sb));
        lang_type_format(ret, rb, sizeof(rb));
        sema_error(s, e->span, "E0200",
                   "cannot propagate '%s' in a function returning '%s'", sb,
                   rb);
        return NULL;
      }
      if (!sema_type_equal(rok, ook)) {
        char eb[128];
        char ab[128];
        lang_type_format(rok, eb, sizeof(eb));
        lang_type_format(ook, ab, sizeof(ab));
        sema_error(s, e->span, "E0200",
                   "error propagation payload type mismatch: expected '%s', "
                   "found '%s'",
                   eb, ab);
        return NULL;
      }
      if (oshape.kind == LANG_TRY_ENUM_RESULT &&
          !sema_type_equal(oerr, rerr) &&
          sema_find_from_method(s, oerr, rerr) == NULL) {
        char eb[128];
        char ab[128];
        lang_type_format(oerr, ab, sizeof(ab));
        lang_type_format(rerr, eb, sizeof(eb));
        sema_error(s, e->span, "E0200",
                   "no From conversion from '%s' to '%s'", ab, eb);
        return NULL;
      }
      if (oshape.kind == LANG_TRY_ENUM_RESULT && s->cur_fn != NULL &&
          s->cur_fn->kind == LANG_ITEM_FN &&
          s->cur_fn->as.fn.has_error_set) {
        int listed = 0;
        for (size_t ei = 0; ei < s->cur_fn->as.fn.n_error_set; ei++) {
          LangType *et = sema_error_set_path_type(
              s, &s->cur_fn->as.fn.error_set[ei], 0);
          if (et != NULL && sema_type_equal(et, oerr)) {
            listed = 1;
            break;
          }
        }
        if (!listed) {
          char ab[128];
          char fb[128];
          lang_type_format(oerr, ab, sizeof(ab));
          lang_type_format(rerr, fb, sizeof(fb));
          sema_error(s, e->span, "E0200",
                     "error type '%s' is not declared in the 'fails' error "
                     "set of '%s' (return error type '%s')",
                     ab,
                     s->cur_fn->name != NULL ? s->cur_fn->name
                                             : "<anonymous>",
                     fb);
          return NULL;
        }
      }
      result = ook;
      break;
    }
    case LANG_EXPR_COALESCE: {
      LangType *lt = check_expr(s, e->as.coalesce.lhs, NULL);
      if (lt == NULL) {
        return NULL;
      }
      if (sema_type_contains_drop(s, lt, 0u)) {
        sema_error(s, e->span, "E0200",
                   "coalesce operator over a drop-typed value is not supported; "
                   "match explicitly");
        return NULL;
      }
      LangTryShape lshape;
      LangType *lok = NULL;
      if (!sema_try_type_info(s, lt, &lshape, NULL, &lok, NULL)) {
        char lb[128];
        lang_type_format(lt, lb, sizeof(lb));
        sema_error(s, e->span, "E0200",
                   "operator ?? requires a Result or Option enum, found '%s'",
                   lb);
        return NULL;
      }
      LangType *rt = check_expr(s, e->as.coalesce.rhs, lok);
      if (rt == NULL) {
        return NULL;
      }
      if (!sema_check_expected(s, lok, rt, e->as.coalesce.rhs->span,
                               "default value type mismatch")) {
        return NULL;
      }
      result = lok;
      break;
    }
  }
  if (result == NULL) {
    return NULL;
  }
  if (s->cur_drop_type != NULL && e->kind == LANG_EXPR_CALL &&
      sema_type_contains_drop(s, result, 0u)) {
    char db[128];
    lang_type_format(s->cur_drop_type, db, sizeof(db));
    sema_error(s, e->span, "E0200",
               "drop body cannot construct another value of its own drop "
               "type '%s'", db);
    return NULL;
  }
  e->type = result;
  if (expected != NULL && expected->is_dyn &&
      !sema_type_equal(expected, result)) {
    e->dyn_coerce = expected;
  }
  return result;
}

static int sema_is_guard_acquire_call(const LangExpr *e,
                                      LangBuiltinGeneric bg) {
  if (e == NULL || e->kind != LANG_EXPR_CALL ||
      e->as.call.callee == NULL ||
      e->as.call.callee->kind != LANG_EXPR_IDENT ||
      e->as.call.callee->as.ident.name == NULL) {
    return 0;
  }
  const char *n = e->as.call.callee->as.ident.name;
  if (bg == LANG_BG_MUTEX_GUARD) {
    return strcmp(n, "mutex_guard_lock") == 0;
  }
  if (bg == LANG_BG_RWLOCK_GUARD) {
    return strcmp(n, "rwlock_read_guard") == 0 ||
           strcmp(n, "rwlock_write_guard") == 0;
  }
  return 0;
}

static int check_local_stmt(Sema *s, LangStmt *st) {
  LangType *declared = sema_resolve_type(s, st->as.local.type);
  if (declared == NULL) {
    return 0;
  }
  st->as.local.type = declared;
  int is_guard = sema_type_is_guard(declared);
  if (sema_type_contains_guard(declared, 0u) && !is_guard) {
    sema_error(s, st->span, "E0200",
               "guard types must be declared directly as local variables");
    return 0;
  }
  if (s->cur_drop_type != NULL &&
      sema_type_contains_drop(s, declared, 0u)) {
    sema_error(s, st->span, "E0200",
               "drop body cannot declare another value of its own drop type");
    return 0;
  }
  if (st->as.local.init == NULL) {
    sema_error(s, st->span, "E0001",
               "local declaration of '%s' requires an initializer",
               st->as.local.name);
    return 0;
  }
  if (is_guard) {
    LangBuiltinGeneric bg = LANG_BG_NONE;
    (void)lang_type_is_builtin_generic(declared, &bg);
    if (!sema_is_guard_acquire_call(st->as.local.init, bg)) {
      sema_error(s, st->as.local.init->span, "E0200",
                 "guard local '%s' must be initialized directly by a guard "
                 "acquisition call", st->as.local.name);
      return 0;
    }
  }
  LangType *it = check_expr(s, st->as.local.init, declared);
  if (it == NULL) {
    return 0;
  }
  if (!sema_check_expected(s, declared, it, st->as.local.init->span,
                           "initializer type mismatch")) {
    return 0;
  }
  return sema_push_symbol(s, st->as.local.name, SYM_VAR,
                          st->as.local.name_span, NULL, declared);
}

static int check_pattern(Sema *s, const LangPattern *pat, LangType *scrut) {
  if (pat == NULL) {
    return 0;
  }
  switch (pat->kind) {
    case LANG_PAT_WILD:
      return 1;
    case LANG_PAT_IDENT:
      return sema_push_symbol(s, pat->name, SYM_VAR, pat->span, NULL, scrut);
    case LANG_PAT_PATH: {
      if ((pat->path.count == 2 || pat->path.count == 3) &&
          pat->path.parts != NULL && pat->path.parts[0] != NULL &&
          pat->path.parts[1] != NULL) {
        SemaSymbol *gsym = find_type_symbol(s, pat->path.parts[0]);
        if (gsym != NULL && gsym->kind == SYM_GENERIC_PARAM) {
          LangType *proj = sema_validate_generic_assoc_proj(
              s, pat->path.parts[0], pat->path.parts[1], pat->span);
          if (proj == NULL) {
            return 0;
          }
          if (!sema_check_expected(s, scrut, proj, pat->span,
                                   "match pattern type mismatch")) {
            return 0;
          }
          LangType *def = sema_make_deferred_type(s, pat->span);
          if (def == NULL) {
            return 0;
          }
          for (size_t i = 0; i < pat->n_subpatterns; i++) {
            if (!check_pattern(s, &pat->subpatterns[i], def)) {
              return 0;
            }
          }
          return 1;
        }
      }
      if (pat->path.count != 2) {
        char pbuf[160];
        format_path_lang(&pat->path, pbuf, sizeof(pbuf));
        sema_error(s, pat->span, "E0100", "undefined name '%s'", pbuf);
        return 0;
      }
      SemaSymbol *sym = find_type_symbol(s, pat->path.parts[0]);
      if (sym == NULL || sym->kind != SYM_ENUM || sym->item == NULL) {
        char pbuf[160];
        format_path_lang(&pat->path, pbuf, sizeof(pbuf));
        sema_error(s, pat->span, "E0100", "undefined name '%s'", pbuf);
        return 0;
      }
      LangItem *eitem = sym->item;
      const LangVariant *var = NULL;
      for (size_t i = 0; i < eitem->as.enum_decl.n_variants; i++) {
        if (strcmp(eitem->as.enum_decl.variants[i].name,
                   pat->path.parts[1]) == 0) {
          var = &eitem->as.enum_decl.variants[i];
          break;
        }
      }
      if (var == NULL) {
        sema_error(s, pat->span, "E0100",
                   "enum '%s' has no variant '%s'", sym->name,
                   pat->path.parts[1]);
        return 0;
      }
      /* A pattern path names the bare enum; accept a concrete generic
       * instance of the same enum (e.g. Option[i32]) so payload types can
       * be substituted before true generic instantiation lands. */
      int same_generic_enum = 0;
      if (scrut != NULL && scrut->kind == LANG_TYPE_NAMED &&
          scrut->path.count == 1 && scrut->path.parts != NULL &&
          scrut->path.parts[0] != NULL &&
          strcmp(scrut->path.parts[0], sym->name) == 0) {
        if (scrut->n_generic_args == eitem->n_generics) {
          same_generic_enum = 1;
        } else {
          sema_error(s, pat->span, "E0201",
                     "type '%s' expects %zu type argument(s), got %zu",
                     sym->name, eitem->n_generics, scrut->n_generic_args);
          return 0;
        }
      }
      if (!same_generic_enum) {
        LangType *etype = sema_make_named(s, sym->name, pat->span);
        if (etype == NULL) {
          return 0;
        }
        if (!sema_check_expected(s, scrut, etype, pat->span,
                                 "match pattern type mismatch")) {
          return 0;
        }
      }
      if (pat->n_subpatterns == 0) {
        return 1;
      }
      if (pat->n_subpatterns != var->n_payload) {
        sema_error(s, pat->span, "E0201",
                   "enum variant '%s::%s' expects %zu payload pattern(s), "
                   "got %zu",
                   sym->name, var->name, var->n_payload,
                   pat->n_subpatterns);
        return 0;
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        LangType *pt = var->payload[i];
        if (pt == NULL) {
          sema_error(s, pat->span, "E0200",
                     "enum variant '%s::%s' payload has unknown type",
                     sym->name, var->name);
          return 0;
        }
        if (same_generic_enum && scrut->n_generic_args > 0) {
          pt = sema_subst_type(s, pt, eitem, scrut->generic_args,
                               scrut->n_generic_args, 0);
          if (pt == NULL) {
            return 0;
          }
        }
        if (!check_pattern(s, &pat->subpatterns[i], pt)) {
          return 0;
        }
      }
      return 1;
    }
    case LANG_PAT_TUPLE: {
      int arity = scrut != NULL ? lang_tuple_type_arity(scrut) : 0;
      if (arity <= 0) {
        char sb[128];
        lang_type_format(scrut, sb, sizeof(sb));
        sema_error(s, pat->span, "E0200",
                   "tuple pattern requires a tuple value, found '%s'", sb);
        return 0;
      }
      if (pat->n_subpatterns != (size_t)arity) {
        sema_error(s, pat->span, "E0201",
                   "tuple pattern has %zu element(s), expected %d",
                   pat->n_subpatterns, arity);
        return 0;
      }
      LangType **elems = NULL;
      size_t nelems = 0;
      if (!lang_tuple_type_elements(scrut, &elems, &nelems)) {
        char sb[128];
        lang_type_format(scrut, sb, sizeof(sb));
        sema_error(s, pat->span, "E0200",
                   "cannot resolve tuple pattern type '%s'", sb);
        return 0;
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        if (!check_pattern(s, &pat->subpatterns[i], elems[i])) {
          return 0;
        }
      }
      return 1;
    }
    case LANG_PAT_STRUCT: {
      SemaSymbol *sym = find_type_symbol(s, pat->name);
      if (sym == NULL || sym->kind != SYM_STRUCT || sym->item == NULL) {
        sema_error(s, pat->span, "E0100", "undefined name '%s'", pat->name);
        return 0;
      }
      LangItem *sitem = sym->item;
      int same_generic_struct = 0;
      if (scrut != NULL && scrut->kind == LANG_TYPE_NAMED &&
          scrut->path.count == 1 && scrut->path.parts != NULL &&
          scrut->path.parts[0] != NULL &&
          strcmp(scrut->path.parts[0], sym->name) == 0) {
        if (scrut->n_generic_args == sitem->n_generics) {
          same_generic_struct = 1;
        } else {
          sema_error(s, pat->span, "E0201",
                     "type '%s' expects %zu type argument(s), got %zu",
                     sym->name, sitem->n_generics, scrut->n_generic_args);
          return 0;
        }
      }
      if (!same_generic_struct) {
        LangType *stype = sema_make_named(s, sym->name, pat->span);
        if (stype == NULL) {
          return 0;
        }
        if (!sema_check_expected(s, scrut, stype, pat->span,
                                 "match pattern type mismatch")) {
          return 0;
        }
      }
      if (pat->n_subpatterns != sitem->as.struct_decl.n_fields) {
        sema_error(s, pat->span, "E0201",
                   "struct '%s' expects %zu field pattern(s), got %zu",
                   sym->name, sitem->as.struct_decl.n_fields,
                   pat->n_subpatterns);
        return 0;
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        LangType *ft = sitem->as.struct_decl.fields[i].type;
        if (ft == NULL) {
          sema_error(s, pat->span, "E0200",
                     "struct '%s' field has unknown type", sym->name);
          return 0;
        }
        if (same_generic_struct && scrut->n_generic_args > 0) {
          ft = sema_subst_type(s, ft, sitem, scrut->generic_args,
                               scrut->n_generic_args, 0);
          if (ft == NULL) {
            return 0;
          }
        }
        if (!check_pattern(s, &pat->subpatterns[i], ft)) {
          return 0;
        }
      }
      return 1;
    }
    case LANG_PAT_FLOAT: {
      if (scrut != NULL &&
          (scrut->kind == LANG_TYPE_F32 || scrut->kind == LANG_TYPE_F64)) {
        return 1;
      }
      LangType *pt = sema_prim(
          s, pat->float_suffix == LANG_FLOAT_SUFFIX_F32 ? LANG_TYPE_F32
                                                       : LANG_TYPE_F64);
      return sema_check_expected(s, scrut, pt, pat->span,
                                 "match pattern type mismatch");
    }
    case LANG_PAT_INT: {
      if (lang_type_is_integer(scrut)) {
        return 1;
      }
      LangType *pt = sema_prim(s, suffix_type_kind(pat->int_suffix));
      return sema_check_expected(s, scrut, pt, pat->span,
                                 "match pattern type mismatch");
    }
    case LANG_PAT_BOOL: {
      LangType *bt = sema_prim(s, LANG_TYPE_BOOL);
      return sema_check_expected(s, scrut, bt, pat->span,
                                 "match pattern type mismatch");
    }
    case LANG_PAT_STRING: {
      LangType *st = sema_prim(s, LANG_TYPE_STR);
      return sema_check_expected(s, scrut, st, pat->span,
                                 "match pattern type mismatch");
    }
  }
  return 0;
}

static int sema_enter_loop(Sema *s, const char *label, LangSpan span) {
  if (label != NULL) {
    for (size_t i = s->n_loop_labels; i > 0; i--) {
      const char *prev = s->loop_labels[i - 1u];
      if (prev != NULL && strcmp(prev, label) == 0) {
        sema_error(s, span, "E0001", "duplicate loop label '%s'", label);
        return 0;
      }
    }
  }
  if (s->n_loop_labels >= LANG_MAX_NESTING_DEPTH) {
    sema_error(s, span, "E0001", "loop nesting exceeds limit (%u)",
               (unsigned)LANG_MAX_NESTING_DEPTH);
    return 0;
  }
  s->loop_labels[s->n_loop_labels++] = label;
  s->loop_depth++;
  return 1;
}

static void sema_leave_loop(Sema *s) {
  if (s->n_loop_labels > 0) {
    s->n_loop_labels--;
  }
  if (s->loop_depth > 0) {
    s->loop_depth--;
  }
}

static int sema_label_is_active(const Sema *s, const char *label) {
  for (size_t i = s->n_loop_labels; i > 0; i--) {
    const char *prev = s->loop_labels[i - 1u];
    if (prev != NULL && strcmp(prev, label) == 0) {
      return 1;
    }
  }
  return 0;
}

static int check_stmt(Sema *s, LangStmt *st) {
  if (s->failed || st == NULL) {
    return 0;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      return check_local_stmt(s, st);
    case LANG_STMT_EXPR: {
      LangType *t = check_expr(s, st->as.expr_stmt.expr, NULL);
      if (t != NULL && sema_type_contains_guard(t, 0u)) {
        sema_error(s, st->as.expr_stmt.expr->span, "E0200",
                   "guard result must be bound to a local variable");
        return 0;
      }
      return t != NULL;
    }
    case LANG_STMT_IF: {
      LangType *ct = check_expr(s, st->as.if_stmt.cond,
                                sema_prim(s, LANG_TYPE_BOOL));
      if (ct == NULL) {
        return 0;
      }
      if (ct->kind != LANG_TYPE_BOOL) {
        char cb[128];
        lang_type_format(ct, cb, sizeof(cb));
        sema_error(s, st->as.if_stmt.cond->span, "E0200",
                   "if condition must be 'bool', found '%s'", cb);
        return 0;
      }
      if (!check_block(s, st->as.if_stmt.then_block, 1)) {
        return 0;
      }
      if (st->as.if_stmt.else_if != NULL) {
        if (!check_stmt(s, st->as.if_stmt.else_if)) {
          return 0;
        }
      }
      if (st->as.if_stmt.else_block != NULL) {
        if (!check_block(s, st->as.if_stmt.else_block, 1)) {
          return 0;
        }
      }
      return 1;
    }
    case LANG_STMT_WHILE: {
      LangType *ct = check_expr(s, st->as.while_stmt.cond,
                                sema_prim(s, LANG_TYPE_BOOL));
      if (ct == NULL) {
        return 0;
      }
      if (ct->kind != LANG_TYPE_BOOL) {
        char cb[128];
        lang_type_format(ct, cb, sizeof(cb));
        sema_error(s, st->as.while_stmt.cond->span, "E0200",
                   "while condition must be 'bool', found '%s'", cb);
        return 0;
      }
      if (!sema_enter_loop(s, st->as.while_stmt.label, st->span)) {
        return 0;
      }
      int ok = check_block(s, st->as.while_stmt.body, 1);
      sema_leave_loop(s);
      return ok;
    }
    case LANG_STMT_LOOP: {
      if (!sema_enter_loop(s, st->as.loop_stmt.label, st->span)) {
        return 0;
      }
      int ok = check_block(s, st->as.loop_stmt.body, 1);
      sema_leave_loop(s);
      return ok;
    }
    case LANG_STMT_FOR: {
      LangType *it = check_expr(s, st->as.for_stmt.iter, NULL);
      if (it == NULL) {
        return 0;
      }
      LangType *elem = NULL;
      if (it->kind == LANG_TYPE_ARRAY) {
        elem = it->elem;
      } else if (it->kind == LANG_TYPE_STR) {
        elem = sema_prim(s, LANG_TYPE_U8);
      } else {
        char ib[128];
        lang_type_format(it, ib, sizeof(ib));
        sema_error(s, st->as.for_stmt.iter->span, "E0200",
                   "for loop expects an array or 'str', found '%s'", ib);
        return 0;
      }
      if (elem != NULL && sema_type_contains_drop(s, elem, 0u)) {
        sema_error(s, st->as.for_stmt.iter->span, "E0200",
                   "iteration over drop-typed elements is not supported");
        return 0;
      }
      sema_enter_scope(s);
      if (!sema_push_symbol(s, st->as.for_stmt.var, SYM_VAR,
                            st->as.for_stmt.var_span, NULL, elem)) {
        sema_leave_scope(s);
        return 0;
      }
      if (!sema_enter_loop(s, st->as.for_stmt.label, st->span)) {
        sema_leave_scope(s);
        return 0;
      }
      int ok = check_block(s, st->as.for_stmt.body, 0);
      sema_leave_loop(s);
      sema_leave_scope(s);
      return ok;
    }
    case LANG_STMT_RETURN: {
      if (s->defer_depth > 0 || s->drop_depth > 0) {
        sema_error(s, st->span, "E0001",
                   "control flow inside a defer/drop block is not allowed");
        return 0;
      }
      LangExpr *val = st->as.return_stmt.value;
      LangType *ret = s->cur_return != NULL
                          ? s->cur_return
                          : sema_prim(s, LANG_TYPE_VOID);
      if (val == NULL) {
        if (ret->kind != LANG_TYPE_VOID) {
          char rb[128];
          lang_type_format(ret, rb, sizeof(rb));
          sema_error(s, st->span, "E0200",
                     "return with no value in function returning '%s'", rb);
          return 0;
        }
        return 1;
      }
      if (ret->kind == LANG_TYPE_VOID) {
        LangType *vt = check_expr(s, val, NULL);
        if (vt == NULL) {
          return 0;
        }
        char vb[128];
        lang_type_format(vt, vb, sizeof(vb));
        sema_error(s, val->span, "E0200",
                   "cannot return value of type '%s' from a void function",
                   vb);
        return 0;
      }
      LangType *vt = check_expr(s, val, ret);
      if (vt == NULL) {
        return 0;
      }
      return sema_check_expected(s, ret, vt, val->span,
                                 "return type mismatch");
    }
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE: {
      if (s->defer_depth > 0 || s->drop_depth > 0) {
        sema_error(s, st->span, "E0001",
                   "control flow inside a defer/drop block is not allowed");
        return 0;
      }
      if (s->loop_depth == 0) {
        sema_error(s, st->span, "E0001", "%s outside of loop",
                   st->kind == LANG_STMT_BREAK ? "break" : "continue");
        return 0;
      }
      if (st->as.break_continue.label != NULL &&
          !sema_label_is_active(s, st->as.break_continue.label)) {
        sema_error(s, st->span, "E0001", "unknown loop label '%s'",
                   st->as.break_continue.label);
        return 0;
      }
      return 1;
    }
    case LANG_STMT_DEFER: {
      s->defer_depth++;
      int ok = check_block(s, st->as.defer_stmt.body, 1);
      s->defer_depth--;
      return ok;
    }
    case LANG_STMT_UNCHECKED: {
      const char *reason = st->as.unchecked_stmt.reason;
      int has_nonspace = 0;
      if (reason != NULL) {
        for (const char *p = reason; *p != '\0'; p++) {
          if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
            has_nonspace = 1;
            break;
          }
        }
      }
      if (!has_nonspace) {
        sema_error(s, st->span, "E0200",
                   "unchecked block requires a non-empty reason string");
        return 0;
      }
      LangExpr *req = st->as.unchecked_stmt.requires;
      if (req != NULL) {
        LangType *qt =
            check_expr(s, req, sema_prim(s, LANG_TYPE_BOOL));
        if (qt == NULL) {
          return 0;
        }
        if (qt->kind != LANG_TYPE_BOOL) {
          char qb[128];
          lang_type_format(qt, qb, sizeof(qb));
          sema_error(s, req->span, "E0200",
                     "unchecked requires condition must be 'bool', found '%s'",
                     qb);
          return 0;
        }
        if (!sema_contract_expr_pure(req)) {
          sema_error(s, req->span, "E0200",
                     "unchecked requires condition must be pure");
          return 0;
        }
      }
      s->unchecked_depth++;
      int ok = check_block(s, st->as.unchecked_stmt.body, 1);
      s->unchecked_depth--;
      return ok;
    }
    case LANG_STMT_SCOPE:
      return check_block(s, st->as.scope_stmt.body, 1);
    case LANG_STMT_MATCH: {
      LangType *scrut = check_expr(s, st->as.match_stmt.scrutinee, NULL);
      if (scrut == NULL) {
        return 0;
      }
      if (sema_type_contains_drop(s, scrut, 0u)) {
        LangExpr *se = st->as.match_stmt.scrutinee;
        while (se != NULL && se->kind == LANG_EXPR_UNARY &&
               se->as.unary.op == LANG_UN_MOVE) {
          se = se->as.unary.operand;
        }
        if (se != NULL &&
            (se->kind == LANG_EXPR_FIELD || se->kind == LANG_EXPR_INDEX ||
             (se->kind == LANG_EXPR_UNARY &&
              se->as.unary.op == LANG_UN_DEREF))) {
          sema_error(s, se->span, "E0200",
                     "matching a drop-typed field or element by value is "
                     "not supported; match the whole value");
          return 0;
        }
      }
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        LangMatchArm *arm = &st->as.match_stmt.arms[i];
        sema_enter_scope(s);
        int ok = check_pattern(s, &arm->pattern, scrut);
        if (ok && arm->guard != NULL) {
          LangType *gt = check_expr(s, arm->guard,
                                    sema_prim(s, LANG_TYPE_BOOL));
          if (gt == NULL) {
            ok = 0;
          } else if (gt->kind != LANG_TYPE_BOOL) {
            char gb[128];
            lang_type_format(gt, gb, sizeof(gb));
            sema_error(s, arm->guard->span, "E0200",
                       "match guard must be 'bool', found '%s'", gb);
            ok = 0;
          }
        }
        if (ok && arm->block != NULL) {
          ok = check_block(s, arm->block, 0);
        }
        if (ok && arm->expr != NULL) {
          ok = check_expr(s, arm->expr, NULL) != NULL;
        }
        sema_leave_scope(s);
        if (!ok) {
          return 0;
        }
      }
      return 1;
    }
  }
  return 1;
}

static int check_block(Sema *s, LangBlock *blk, int enter_new_scope) {
  if (s->failed || blk == NULL) {
    return 0;
  }
  if (enter_new_scope) {
    sema_enter_scope(s);
  }
  int ok = 1;
  for (size_t i = 0; i < blk->count; i++) {
    if (!check_stmt(s, blk->stmts[i])) {
      ok = 0;
      break;
    }
  }
  if (enter_new_scope) {
    sema_leave_scope(s);
  }
  return ok;
}

static int resolve_generic_scope(Sema *s, LangItem *it) {
  for (size_t i = 0; i < it->n_generics; i++) {
    if (!sema_push_symbol(s, it->generics[i].name, SYM_GENERIC_PARAM,
                          it->generics[i].span, it, NULL)) {
      return 0;
    }
    for (size_t b = 0; b < it->generics[i].n_bounds; b++) {
      const char *tn = sema_bound_trait_name(&it->generics[i].bounds[b]);
      if (tn == NULL) {
        sema_error(s, it->generics[i].bounds[b].span, "E0100",
                   "invalid trait bound");
        return 0;
      }
      LangItem *btrait = sema_find_trait_item(s, tn);
      if (btrait == NULL && !sema_builtin_trait_name(tn)) {
        sema_error(s, it->generics[i].bounds[b].span, "E0100",
                   "undefined trait '%s' in bound", tn);
        return 0;
      }
      if (btrait != NULL &&
          it->generics[i].bounds[b].n_type_args != btrait->n_generics) {
        sema_error(s, it->generics[i].bounds[b].span, "E0201",
                   "trait '%s' expects %zu type argument(s), got %zu", tn,
                   btrait->n_generics,
                   it->generics[i].bounds[b].n_type_args);
        return 0;
      }
      LangBound *bound = &it->generics[i].bounds[b];
      for (size_t a = 0; a < bound->n_type_args; a++) {
        LangType *at = sema_resolve_type(s, bound->type_args[a]);
        if (at == NULL) {
          return 0;
        }
        bound->type_args[a] = at;
      }
    }
  }
  return 1;
}

static int resolve_fn_signature(Sema *s, LangItem *it) {
  sema_enter_scope(s);
  if (!resolve_generic_scope(s, it)) {
    sema_leave_scope(s);
    return 0;
  }
  LangParam *params = NULL;
  size_t n_params = 0;
  LangType **ret_ptr = NULL;
  if (it->kind == LANG_ITEM_FN) {
    params = it->as.fn.params;
    n_params = it->as.fn.n_params;
    ret_ptr = &it->as.fn.return_type;
  } else if (it->kind == LANG_ITEM_EXTERN) {
    params = it->as.extern_decl.params;
    n_params = it->as.extern_decl.n_params;
    ret_ptr = &it->as.extern_decl.return_type;
  } else {
    sema_leave_scope(s);
    return 1;
  }
  if (it->kind == LANG_ITEM_EXTERN) {
    const char *abi = it->as.extern_decl.extern_name;
    int is_c = abi != NULL &&
               (strcmp(abi, "\"C\"") == 0 || strcmp(abi, "C") == 0);
    int is_lang = abi != NULL &&
                  (strcmp(abi, "lang") == 0 || strcmp(abi, "\"lang\"") == 0);
    if (!is_c && !is_lang) {
      sema_error(s, it->name_span, "E0200",
                 "unsupported extern ABI '%s' (expected \"C\")",
                 abi != NULL ? abi : "?");
      sema_leave_scope(s);
      return 0;
    }
  }
  int check_extern_arrays =
      it->kind == LANG_ITEM_EXTERN &&
      (it->name == NULL ||
       (strncmp(it->name, "__lang_ctor_", 12u) != 0 &&
        strncmp(it->name, "__lang_str_", 11u) != 0));
  for (size_t i = 0; i < n_params; i++) {
    for (size_t j = 0; j < i; j++) {
      if (strcmp(params[i].name, params[j].name) == 0) {
        sema_error(s, params[i].span, "E0100",
                   "duplicate parameter '%s'", params[i].name);
        sema_leave_scope(s);
        return 0;
      }
    }
    LangType *pt = sema_resolve_type(s, params[i].type);
    if (pt == NULL) {
      sema_leave_scope(s);
      return 0;
    }
    if (check_extern_arrays && pt->kind == LANG_TYPE_ARRAY &&
        (pt->is_view || pt->array_len < 0)) {
      sema_error(s, params[i].span, "E0200",
                 "extern function parameter cannot be an unsized array or "
                 "view");
      sema_leave_scope(s);
      return 0;
    }
    params[i].type = pt;
  }
  if (*ret_ptr != NULL) {
    LangType *rt = sema_resolve_type(s, *ret_ptr);
    if (rt == NULL) {
      sema_leave_scope(s);
      return 0;
    }
    if (check_extern_arrays && rt->kind == LANG_TYPE_ARRAY &&
        (rt->is_view || rt->array_len < 0)) {
      sema_error(s, (*ret_ptr)->span, "E0200",
                 "extern function return type cannot be an unsized array or "
                 "view");
      sema_leave_scope(s);
      return 0;
    }
    *ret_ptr = rt;
  }
  if (it->kind == LANG_ITEM_EXTERN && check_extern_arrays) {
    for (size_t i = 0; i < n_params; i++) {
      if (params[i].type != NULL &&
          params[i].type->kind == LANG_TYPE_FN) {
        sema_error(s, params[i].span, "E0200",
                   "function pointer types are not supported in extern "
                   "declarations; FFI callbacks are not supported");
        sema_leave_scope(s);
        return 0;
      }
    }
    if (*ret_ptr != NULL && (*ret_ptr)->kind == LANG_TYPE_FN) {
      sema_error(s, (*ret_ptr)->span, "E0200",
                 "function pointer return types are not supported in extern "
                 "declarations; FFI callbacks are not supported");
      sema_leave_scope(s);
      return 0;
    }
  }
  if (it->kind == LANG_ITEM_FN && !sema_validate_error_set(s, it)) {
    sema_leave_scope(s);
    return 0;
  }
  sema_leave_scope(s);
  return 1;
}

static int sema_ffi_safe_type(Sema *s, const LangType *t, LangSpan span,
                              const char *owner, unsigned depth) {
  if (t == NULL || depth > 64u) {
    sema_error(s, span, "E0200",
               "type is not FFI-safe in @repr(c) declaration '%s'",
               owner != NULL ? owner : "?");
    return 0;
  }
  char tb[160];
  lang_type_format(t, tb, sizeof(tb));
  if (t->is_view || t->is_linear || t->is_dyn) {
    sema_error(s, span, "E0200",
               "type '%s' is not FFI-safe in @repr(c) declaration '%s'",
               tb, owner != NULL ? owner : "?");
    return 0;
  }
  if (t->is_ptr) {
    const LangType *elem = NULL;
    if (!lang_type_is_ptr(t, &elem) || elem == NULL) {
      sema_error(s, span, "E0200",
                 "malformed pointer type in @repr(c) declaration '%s'",
                 owner != NULL ? owner : "?");
      return 0;
    }
    return sema_ffi_safe_type(s, elem, span, owner, depth + 1u);
  }
  if (lang_type_is_box(t, NULL) || lang_type_is_timer(t)) {
    sema_error(s, span, "E0200",
               "type '%s' is not FFI-safe in @repr(c) declaration '%s'",
               tb, owner != NULL ? owner : "?");
    return 0;
  }
  LangBuiltinGeneric bg = LANG_BG_NONE;
  if (lang_type_is_builtin_generic(t, &bg)) {
    sema_error(s, span, "E0200",
               "type '%s' is not FFI-safe in @repr(c) declaration '%s'",
               tb, owner != NULL ? owner : "?");
    return 0;
  }
  switch (t->kind) {
    case LANG_TYPE_BOOL:
    case LANG_TYPE_I32:
    case LANG_TYPE_U32:
    case LANG_TYPE_I64:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
    case LANG_TYPE_F64:
      return 1;
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_F32:
      sema_error(s, span, "E0200",
                 "type '%s' has no distinct native C ABI representation in "
                 "@repr(c) declaration '%s'",
                 tb, owner != NULL ? owner : "?");
      return 0;
    case LANG_TYPE_STR:
      sema_error(s, span, "E0200",
                 "Lang str is not FFI-safe in @repr(c) declaration '%s'; "
                 "pass explicit bytes pointer and length instead",
                 owner != NULL ? owner : "?");
      return 0;
    case LANG_TYPE_ARRAY:
      if (t->array_len <= 0) {
        sema_error(s, span, "E0200",
                   "fixed positive array length required in @repr(c) "
                   "declaration '%s'",
                   owner != NULL ? owner : "?");
        return 0;
      }
      return sema_ffi_safe_type(s, t->elem, span, owner, depth + 1u);
    case LANG_TYPE_NAMED: {
      if (t->path.count == 0 || t->path.parts == NULL ||
          t->path.parts[t->path.count - 1u] == NULL) {
        sema_error(s, span, "E0200",
                   "unresolved named type in @repr(c) declaration '%s'",
                   owner != NULL ? owner : "?");
        return 0;
      }
      const char *name = t->path.parts[t->path.count - 1u];
      SemaSymbol *sym = find_type_symbol(s, name);
      if (sym == NULL || sym->item == NULL) {
        sema_error(s, span, "E0200",
                   "type '%s' in @repr(c) declaration '%s' is not a "
                   "concrete @repr(c) type",
                   name, owner != NULL ? owner : "?");
        return 0;
      }
      if (sym->kind == SYM_TYPE_ALIAS) {
        return sema_ffi_safe_type(s, sym->item->as.type_decl.type, span,
                                  owner, depth + 1u);
      }
      if ((sym->item->kind != LANG_ITEM_STRUCT &&
           sym->item->kind != LANG_ITEM_ENUM) ||
          !sym->item->repr_c) {
        sema_error(s, span, "E0200",
                   "type '%s' in @repr(c) declaration '%s' must itself be "
                   "@repr(c)",
                   name, owner != NULL ? owner : "?");
        return 0;
      }
      if (sym->item->n_generics > 0 || t->n_generic_args > 0) {
        sema_error(s, span, "E0200",
                   "generic type '%s' cannot appear in @repr(c) "
                   "declaration '%s'",
                   name, owner != NULL ? owner : "?");
        return 0;
      }
      return 1;
    }
    default:
      sema_error(s, span, "E0200",
                 "type '%s' is not FFI-safe in @repr(c) declaration '%s'",
                 tb, owner != NULL ? owner : "?");
      return 0;
  }
}

static int sema_validate_repr_struct(Sema *s, LangItem *it) {
  if (!it->repr_c) {
    return 1;
  }
  const char *owner = it->name != NULL ? it->name : "?";
  if (it->n_generics > 0) {
    sema_error(s, it->name_span, "E0200",
               "generic type '%s' cannot be @repr(c)", owner);
    return 0;
  }
  if (it->as.struct_decl.n_fields == 0u) {
    sema_error(s, it->name_span, "E0200",
               "@repr(c) struct '%s' cannot be zero-sized", owner);
    return 0;
  }
  for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
    LangField *f = &it->as.struct_decl.fields[i];
    if (!sema_ffi_safe_type(s, f->type, f->span, owner, 0u)) {
      return 0;
    }
  }
  return 1;
}

static int sema_validate_repr_enum(Sema *s, LangItem *it) {
  if (!it->repr_c) {
    return 1;
  }
  const char *owner = it->name != NULL ? it->name : "?";
  if (it->n_generics > 0) {
    sema_error(s, it->name_span, "E0200",
               "generic type '%s' cannot be @repr(c)", owner);
    return 0;
  }
  if (it->repr_tag_name == NULL) {
    sema_error(s, it->name_span, "E0200",
               "@repr(c) enum '%s' requires an explicit tag type, for "
               "example @repr(c, u32)", owner);
    return 0;
  }
  LangTypeKind tag_kind = LANG_TYPE_ERROR;
  if (!lang_builtin_type_kind(it->repr_tag_name, &tag_kind) ||
      (tag_kind != LANG_TYPE_I32 && tag_kind != LANG_TYPE_U32)) {
    sema_error(s, it->repr_tag_span, "E0200",
               "unsupported @repr(c) enum tag type '%s' (expected i32 or "
               "u32)", it->repr_tag_name);
    return 0;
  }
  it->repr_c_tag = tag_kind;
  for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
    LangVariant *var = &it->as.enum_decl.variants[v];
    for (size_t p = 0; p < var->n_payload; p++) {
      if (!sema_ffi_safe_type(s, var->payload[p], var->span, owner, 0u)) {
        return 0;
      }
    }
  }
  return 1;
}

static int sema_type_stores_view(const LangType *t) {
  if (t == NULL) {
    return 0;
  }
  if (t->is_view) {
    return 1;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (!lang_tuple_type_elements(t, &elems, &nelems)) {
      return 0;
    }
    for (size_t i = 0; i < nelems; i++) {
      if (sema_type_stores_view(elems[i])) {
        return 1;
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return sema_type_stores_view(t->elem);
  }
  return 0;
}

static int resolve_struct_signature(Sema *s, LangItem *it) {
  sema_enter_scope(s);
  if (!resolve_generic_scope(s, it)) {
    sema_leave_scope(s);
    return 0;
  }
  for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
    LangType *ft = sema_resolve_type(s, it->as.struct_decl.fields[i].type);
    if (ft == NULL) {
      sema_leave_scope(s);
      return 0;
    }
    if (sema_type_stores_view(ft)) {
      sema_error(s, it->as.struct_decl.fields[i].span, "E0200",
                 "struct field '%s' cannot store a view type",
                 it->as.struct_decl.fields[i].name != NULL
                     ? it->as.struct_decl.fields[i].name
                     : "?");
      sema_leave_scope(s);
      return 0;
    }
    it->as.struct_decl.fields[i].type = ft;
  }
  int ok = sema_validate_repr_struct(s, it);
  sema_leave_scope(s);
  return ok;
}

static int resolve_enum_signature(Sema *s, LangItem *it) {
  sema_enter_scope(s);
  if (!resolve_generic_scope(s, it)) {
    sema_leave_scope(s);
    return 0;
  }
  for (size_t i = 0; i < it->as.enum_decl.n_variants; i++) {
    LangVariant *var = &it->as.enum_decl.variants[i];
    for (size_t j = 0; j < var->n_payload; j++) {
      LangType *pt = sema_resolve_type(s, var->payload[j]);
      if (pt == NULL) {
        sema_leave_scope(s);
        return 0;
      }
      if (sema_type_stores_view(pt)) {
        sema_error(s, var->span, "E0200",
                   "enum payload in variant '%s' cannot store a view type",
                   var->name != NULL ? var->name : "?");
        sema_leave_scope(s);
        return 0;
      }
      var->payload[j] = pt;
    }
  }
  int ok = sema_validate_repr_enum(s, it);
  sema_leave_scope(s);
  return ok;
}

static int sema_method_has_self(const LangItem *m) {
  return m != NULL && m->kind == LANG_ITEM_FN && m->as.fn.n_params > 0 &&
         m->as.fn.params != NULL && m->as.fn.params[0].name != NULL &&
         strcmp(m->as.fn.params[0].name, "self") == 0;
}

static int sema_trait_supertrait_cycle(Sema *s, LangItem *trait,
                                       const char *want, unsigned depth) {
  if (trait == NULL || want == NULL || depth > 32u) {
    return depth > 32u;
  }
  for (size_t i = 0; i < trait->n_supertraits; i++) {
    const char *sn = sema_bound_trait_name(&trait->supertraits[i]);
    if (sn == NULL) {
      continue;
    }
    if (strcmp(sn, want) == 0) {
      return 1;
    }
    LangItem *sup = sema_find_trait_item(s, sn);
    if (sup != NULL && sema_trait_supertrait_cycle(s, sup, want, depth + 1u)) {
      return 1;
    }
  }
  return 0;
}

static LangItem *sema_trait_find_method_owner(
    Sema *s, LangItem *trait, LangType **targs, size_t ntargs,
    const char *mname, LangItem **out_method, LangType ***out_args,
    size_t *out_n_args, unsigned depth) {
  if (s == NULL || trait == NULL || mname == NULL || depth > 32u) {
    return NULL;
  }
  for (size_t i = 0; i < trait->as.methods.n_methods; i++) {
    LangItem *tm = trait->as.methods.methods[i];
    if (tm != NULL && tm->kind == LANG_ITEM_FN && tm->name != NULL &&
        strcmp(tm->name, mname) == 0) {
      if (out_method != NULL) {
        *out_method = tm;
      }
      if (out_args != NULL) {
        *out_args = targs;
      }
      if (out_n_args != NULL) {
        *out_n_args = ntargs;
      }
      return trait;
    }
  }
  for (size_t sb = 0; sb < trait->n_supertraits; sb++) {
    LangBound *supb = &trait->supertraits[sb];
    const char *sn = sema_bound_trait_name(supb);
    LangItem *sup = sema_find_trait_item(s, sn);
    if (sup == NULL) {
      continue;
    }
    LangType **sargs = NULL;
    size_t nsargs = supb->n_type_args;
    if (nsargs > 0) {
      sargs = (LangType **)sema_alloc(s, sizeof(LangType *) * nsargs);
      if (sargs == NULL) {
        return NULL;
      }
      for (size_t a = 0; a < nsargs; a++) {
        sargs[a] = sema_subst_type(s, supb->type_args[a], trait, targs,
                                   ntargs, depth + 1u);
      }
    }
    LangItem *found = sema_trait_find_method_owner(
        s, sup, sargs, nsargs, mname, out_method, out_args, out_n_args,
        depth + 1u);
    if (found != NULL) {
      return found;
    }
  }
  return NULL;
}

static int sema_resolve_trait_signature(Sema *s, LangItem *it) {
  sema_enter_scope(s);
  if (!resolve_generic_scope(s, it)) {
    sema_leave_scope(s);
    return 0;
  }
  for (size_t sb = 0; sb < it->n_supertraits; sb++) {
    const char *sn = sema_bound_trait_name(&it->supertraits[sb]);
    LangBound *supb = &it->supertraits[sb];
    for (size_t a = 0; a < supb->n_type_args; a++) {
      LangType *at = sema_resolve_type(s, supb->type_args[a]);
      if (at == NULL) {
        sema_leave_scope(s);
        return 0;
      }
      supb->type_args[a] = at;
    }
    LangItem *sup = sema_find_trait_item(s, sn);
    if (sup == NULL) {
      if (sema_builtin_trait_name(sn)) {
        continue;
      }
      sema_error(s, it->supertraits[sb].span, "E0100",
                 "undefined supertrait '%s'", sn != NULL ? sn : "?");
      sema_leave_scope(s);
      return 0;
    }
    if (supb->n_type_args != sup->n_generics) {
      sema_error(s, supb->span, "E0201",
                 "supertrait '%s' expects %zu type argument(s), got %zu", sn,
                 sup->n_generics, supb->n_type_args);
      sema_leave_scope(s);
      return 0;
    }
    if (sup == it || sema_trait_supertrait_cycle(s, sup, it->name, 0)) {
      sema_error(s, it->supertraits[sb].span, "E0200",
                 "cyclic supertrait relation involving '%s'", it->name);
      sema_leave_scope(s);
      return 0;
    }
  }
  for (size_t a = 0; a < it->as.methods.n_assoc; a++) {
    LangAssocType *at = &it->as.methods.assoc[a];
    if (at->name == NULL) {
      continue;
    }
    for (size_t prev = 0; prev < a; prev++) {
      if (it->as.methods.assoc[prev].name != NULL &&
          strcmp(it->as.methods.assoc[prev].name, at->name) == 0) {
        sema_error(s, at->span, "E0100",
                   "duplicate associated type '%s' in trait '%s'", at->name,
                   it->name != NULL ? it->name : "?");
        sema_leave_scope(s);
        return 0;
      }
    }
    if (!sema_push_symbol(s, at->name, SYM_ASSOC_TYPE, at->span, it, NULL)) {
      sema_leave_scope(s);
      return 0;
    }
  }
  for (size_t m = 0; m < it->as.methods.n_methods; m++) {
    LangItem *mi = it->as.methods.methods[m];
    if (mi == NULL || mi->kind != LANG_ITEM_FN) {
      continue;
    }
    for (size_t prev = 0; prev < m; prev++) {
      LangItem *pi = it->as.methods.methods[prev];
      if (pi != NULL && pi->kind == LANG_ITEM_FN && pi->name != NULL &&
          mi->name != NULL && strcmp(pi->name, mi->name) == 0) {
        sema_error(s, mi->name_span, "E0100",
                   "duplicate method '%s' in trait '%s'", mi->name,
                   it->name != NULL ? it->name : "?");
        sema_leave_scope(s);
        return 0;
      }
    }
    if (!resolve_fn_signature(s, mi)) {
      sema_leave_scope(s);
      return 0;
    }
  }
  sema_leave_scope(s);
  return 1;
}

static int sema_resolve_impl_signature(Sema *s, LangItem *it) {
  sema_enter_scope(s);
  if (!resolve_generic_scope(s, it)) {
    sema_leave_scope(s);
    return 0;
  }
  if (it->as.methods.for_type != NULL) {
    LangType *ft = sema_resolve_type(s, it->as.methods.for_type);
    if (ft == NULL) {
      sema_leave_scope(s);
      return 0;
    }
    it->as.methods.for_type = ft;
  }
  for (size_t a = 0; a < it->as.methods.n_trait_args; a++) {
    LangType *at = sema_resolve_type(s, it->as.methods.trait_args[a]);
    if (at == NULL) {
      sema_leave_scope(s);
      return 0;
    }
    it->as.methods.trait_args[a] = at;
  }
  /* Resolve associated type bindings first, then expose them to method
   * signatures by name (`fn next(self) -> Option[Item]`). */
  for (size_t a = 0; a < it->as.methods.n_assoc; a++) {
    LangAssocType *at = &it->as.methods.assoc[a];
    if (at->name == NULL || at->type == NULL) {
      continue;
    }
    for (size_t prev = 0; prev < a; prev++) {
      if (it->as.methods.assoc[prev].name != NULL &&
          strcmp(it->as.methods.assoc[prev].name, at->name) == 0) {
        sema_error(s, at->span, "E0100",
                   "duplicate associated type '%s' in impl", at->name);
        sema_leave_scope(s);
        return 0;
      }
    }
    LangType *bt = sema_resolve_type(s, at->type);
    if (bt == NULL) {
      sema_leave_scope(s);
      return 0;
    }
    at->type = bt;
    if (!sema_push_symbol(s, at->name, SYM_ASSOC_TYPE, at->span, it, bt)) {
      sema_leave_scope(s);
      return 0;
    }
  }
  for (size_t m = 0; m < it->as.methods.n_methods; m++) {
    LangItem *mi = it->as.methods.methods[m];
    if (mi == NULL || mi->kind != LANG_ITEM_FN) {
      continue;
    }
    if (!resolve_fn_signature(s, mi)) {
      sema_leave_scope(s);
      return 0;
    }
  }
  sema_leave_scope(s);
  return 1;
}

static LangType *sema_trait_sig_subst(Sema *s, LangType *t,
                                      LangItem *trait, LangItem *impl,
                                      unsigned depth);

static int sema_attach_default_methods(Sema *s, LangItem *it) {
  if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
      strcmp(it->name, "From") == 0) {
    return 1;
  }
  LangItem *trait = sema_find_trait_item(s, it->name);
  if (trait == NULL) {
    return 1;
  }
  for (size_t m = 0; m < trait->as.methods.n_methods; m++) {
    LangItem *tm = trait->as.methods.methods[m];
    if (tm == NULL || tm->kind != LANG_ITEM_FN || tm->name == NULL ||
        tm->as.fn.body == NULL) {
      continue;
    }
    if (sema_find_method_named(it, tm->name) != NULL) {
      continue;
    }
    LangItem *derived =
        (LangItem *)sema_alloc(s, sizeof(LangItem));
    if (derived == NULL) {
      return 0;
    }
    *derived = *tm;
    if (tm->as.fn.body != NULL) {
      LangBlock *cloned =
          lang_mono_clone_trait_default_block(s->mod, tm->as.fn.body, trait,
                                              it);
      if (cloned == NULL) {
        return 0;
      }
      derived->as.fn.body = cloned;
    }
    /* Substitute the trait's generic parameters and associated-type names
     * with this impl's trait arguments/bindings. */
    if (trait->n_generics > 0 || trait->as.methods.n_assoc > 0) {
      if (derived->as.fn.n_params > 0 && derived->as.fn.params != NULL) {
        LangParam *dps = (LangParam *)sema_alloc(
            s, sizeof(LangParam) * derived->as.fn.n_params);
        if (dps == NULL) {
          return 0;
        }
        for (size_t p = 0; p < derived->as.fn.n_params; p++) {
          dps[p] = derived->as.fn.params[p];
          if (dps[p].type != NULL) {
            dps[p].type = sema_trait_sig_subst(s, dps[p].type, trait, it, 0);
            if (dps[p].type == NULL) {
              return 0;
            }
          }
        }
        derived->as.fn.params = dps;
      }
      if (derived->as.fn.return_type != NULL) {
        derived->as.fn.return_type = sema_trait_sig_subst(
            s, derived->as.fn.return_type, trait, it, 0);
        if (derived->as.fn.return_type == NULL) {
          return 0;
        }
      }
    }
    if (!sema_method_has_self(tm)) {
      size_t n = tm->as.fn.n_params;
      LangParam *params =
          (LangParam *)sema_alloc(s, sizeof(LangParam) * (n + 1u));
      if (params == NULL) {
        return 0;
      }
      memset(params, 0, sizeof(LangParam) * (n + 1u));
      params[0].name = "self";
      params[0].span = tm->name_span;
      params[0].type = it->as.methods.for_type;
      for (size_t i = 0; i < n; i++) {
        params[i + 1u] = tm->as.fn.params[i];
      }
      derived->as.fn.params = params;
      derived->as.fn.n_params = n + 1u;
    }
    size_t n_methods = it->as.methods.n_methods;
    LangItem **methods = (LangItem **)sema_alloc(
        s, sizeof(LangItem *) * (n_methods + 1u));
    if (methods == NULL) {
      return 0;
    }
    for (size_t i = 0; i < n_methods; i++) {
      methods[i] = it->as.methods.methods[i];
    }
    methods[n_methods] = derived;
    it->as.methods.methods = methods;
    it->as.methods.n_methods = n_methods + 1u;
  }
  return 1;
}

static int sema_normalize_impl_methods(Sema *s, LangItem *it) {
  if (it == NULL || it->kind != LANG_ITEM_IMPL) {
    return 1;
  }
  int is_from = it->name != NULL && strcmp(it->name, "From") == 0;
  for (size_t m = 0; m < it->as.methods.n_methods; m++) {
    LangItem *mi = it->as.methods.methods[m];
    if (mi == NULL || mi->kind != LANG_ITEM_FN) {
      continue;
    }
    if (is_from) {
      continue;
    }
    if (sema_method_has_self(mi)) {
      if (!sema_type_equal(mi->as.fn.params[0].type,
                           it->as.methods.for_type)) {
        char eb[128];
        char ab[128];
        lang_type_format(it->as.methods.for_type, eb, sizeof(eb));
        lang_type_format(mi->as.fn.params[0].type, ab, sizeof(ab));
        sema_error(s, mi->as.fn.params[0].span, "E0200",
                   "receiver 'self' must have impl target type '%s', found "
                   "'%s'", eb, ab);
        return 0;
      }
      continue;
    }
    size_t n = mi->as.fn.n_params;
    LangParam *params =
        (LangParam *)sema_alloc(s, sizeof(LangParam) * (n + 1u));
    if (params == NULL) {
      return 0;
    }
    memset(params, 0, sizeof(LangParam) * (n + 1u));
    params[0].name = "self";
    params[0].span = mi->name_span;
    params[0].type = it->as.methods.for_type;
    for (size_t i = 0; i < n; i++) {
      params[i + 1u] = mi->as.fn.params[i];
    }
    mi->as.fn.params = params;
    mi->as.fn.n_params = n + 1u;
  }
  return 1;
}

static LangItem *sema_find_method_named(LangItem *owner, const char *name) {
  if (owner == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < owner->as.methods.n_methods; i++) {
    LangItem *m = owner->as.methods.methods[i];
    if (m != NULL && m->kind == LANG_ITEM_FN && m->name != NULL &&
        strcmp(m->name, name) == 0) {
      return m;
    }
  }
  return NULL;
}

/* Substitute trait generic parameters and associated-type names in a trait
 * method signature using the impl's trait arguments and associated bindings. */
static LangType *sema_trait_sig_subst(Sema *s, LangType *t,
                                      LangItem *trait,
                                      LangItem *impl, unsigned depth) {
  if (t == NULL || s->failed || depth > 32u) {
    return t;
  }
  if (t->kind == LANG_TYPE_NAMED && t->path.count == 1 &&
      t->path.parts != NULL && t->path.parts[0] != NULL) {
    const char *nm = t->path.parts[0];
    for (size_t i = 0; i < trait->n_generics; i++) {
      if (trait->generics[i].name != NULL &&
          strcmp(trait->generics[i].name, nm) == 0) {
        if (i < impl->as.methods.n_trait_args) {
          return impl->as.methods.trait_args[i];
        }
        return t;
      }
    }
    for (size_t i = 0; i < trait->as.methods.n_assoc; i++) {
      if (trait->as.methods.assoc[i].name != NULL &&
          strcmp(trait->as.methods.assoc[i].name, nm) == 0) {
        for (size_t j = 0; j < impl->as.methods.n_assoc; j++) {
          if (impl->as.methods.assoc[j].name != NULL &&
              strcmp(impl->as.methods.assoc[j].name, nm) == 0 &&
              impl->as.methods.assoc[j].type != NULL) {
            return impl->as.methods.assoc[j].type;
          }
        }
        return t;
      }
    }
  }
  if (t->n_generic_args > 0) {
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    LangType **args = (LangType **)sema_alloc(
        s, sizeof(LangType *) * t->n_generic_args);
    if (args == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < t->n_generic_args; i++) {
      args[i] = sema_trait_sig_subst(s, t->generic_args[i], trait, impl,
                                     depth + 1u);
      if (args[i] == NULL) {
        return NULL;
      }
    }
    c->generic_args = args;
    return c;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    LangType *elem =
        sema_trait_sig_subst(s, t->elem, trait, impl, depth + 1u);
    if (elem == NULL) {
      return NULL;
    }
    if (elem == t->elem) {
      return t;
    }
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    c->elem = elem;
    return c;
  }
  if (t->kind == LANG_TYPE_FN) {
    LangType *c = sema_copy_type(s, t);
    if (c == NULL) {
      return NULL;
    }
    if (t->n_param_types > 0) {
      LangType **ps = (LangType **)sema_alloc(
          s, sizeof(LangType *) * t->n_param_types);
      if (ps == NULL) {
        return NULL;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        ps[i] = sema_trait_sig_subst(s, t->param_types[i], trait, impl,
                                     depth + 1u);
        if (ps[i] == NULL) {
          return NULL;
        }
      }
      c->param_types = ps;
    }
    if (t->return_type != NULL) {
      c->return_type = sema_trait_sig_subst(s, t->return_type, trait, impl,
                                            depth + 1u);
      if (c->return_type == NULL) {
        return NULL;
      }
    }
    return c;
  }
  return t;
}

static int sema_trait_signatures_match(Sema *s, LangItem *trait,
                                       LangItem *trait_m,
                                       LangItem *impl,
                                       LangItem *impl_m) {
  size_t ts = sema_method_has_self(trait_m) ? 1u : 0u;
  size_t is = sema_method_has_self(impl_m) ? 1u : 0u;
  if (ts == 1u && is == 1u &&
      !sema_type_equal(sema_trait_sig_subst(s,
                                            trait_m->as.fn.params[0].type,
                                            trait, impl, 0),
                       impl_m->as.fn.params[0].type)) {
    return 0;
  }
  size_t tn = trait_m->as.fn.n_params - ts;
  size_t in = impl_m->as.fn.n_params - is;
  if (tn != in) {
    return 0;
  }
  for (size_t i = 0; i < tn; i++) {
    LangType *tp = sema_trait_sig_subst(
        s, trait_m->as.fn.params[ts + i].type, trait, impl, 0);
    if (tp == NULL || !sema_type_equal(tp,
                                       impl_m->as.fn.params[is + i].type)) {
      return 0;
    }
  }
  const LangType *tr = sema_trait_sig_subst(
      s, trait_m->as.fn.return_type, trait, impl, 0);
  const LangType *ir = impl_m->as.fn.return_type;
  if (tr == NULL || tr->kind == LANG_TYPE_VOID) {
    return ir == NULL || ir->kind == LANG_TYPE_VOID;
  }
  if (ir == NULL || ir->kind == LANG_TYPE_VOID) {
    return 0;
  }
  return sema_type_equal(tr, ir);
}

static int sema_same_src_module(const char *a, const char *b) {
  if (a == NULL && b == NULL) {
    return 1;
  }
  if (a == NULL || b == NULL) {
    return 0;
  }
  return strcmp(a, b) == 0;
}

static int sema_type_local_to_impl(Sema *s, const LangType *t,
                                   const char *impl_src, unsigned depth) {
  if (s == NULL || t == NULL || depth > 32u) {
    return 0;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if (t->is_box && t->n_generic_args == 1) {
      return sema_type_local_to_impl(s, t->generic_args[0], impl_src,
                                     depth + 1u);
    }
    if (t->path.count == 0 || t->path.parts == NULL) {
      return 0;
    }
    const char *nm = t->path.parts[t->path.count - 1u];
    if (nm == NULL) {
      return 0;
    }
    for (size_t i = 0; i < s->mod->n_items; i++) {
      LangItem *it = s->mod->items[i];
      if (it == NULL || it->name == NULL || strcmp(it->name, nm) != 0) {
        continue;
      }
      if (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
          it->kind == LANG_ITEM_TYPE) {
        return sema_same_src_module(it->src_path, impl_src);
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return sema_type_local_to_impl(s, t->elem, impl_src, depth + 1u);
  }
  return 0;
}

static int sema_check_impl_marker(Sema *s, LangItem *it,
                                  LangMarker marker) {
  if (it == NULL || it->as.methods.for_type == NULL) {
    return 0;
  }
  sema_enter_scope(s);
  if (!resolve_generic_scope(s, it)) {
    sema_leave_scope(s);
    return 0;
  }
  int ok = sema_type_satisfies_marker(s, it->as.methods.for_type, marker);
  sema_leave_scope(s);
  if (!ok) {
    char tb[128];
    lang_type_format(it->as.methods.for_type, tb, sizeof(tb));
    sema_error(s, it->span, "E0200",
               "impl of trait '%s' requires type '%s' to satisfy %s",
               it->name != NULL ? it->name : "?", tb,
               lang_marker_name(marker));
    return 0;
  }
  return 1;
}

static int sema_validate_marker_impl(Sema *s, LangItem *it,
                                     LangMarker marker) {
  if (it->as.methods.n_trait_args != 0) {
    sema_error(s, it->span, "E0201",
               "trait '%s' expects 0 type argument(s), got %zu",
               lang_marker_name(marker), it->as.methods.n_trait_args);
    return 0;
  }
  if (it->as.methods.n_methods != 0 || it->as.methods.n_assoc != 0) {
    sema_error(s, it->span, "E0200",
               "marker trait '%s' cannot declare methods or associated types",
               lang_marker_name(marker));
    return 0;
  }
  if (it->as.methods.is_unchecked) {
    return 1;
  }
  return sema_check_impl_marker(s, it, marker);
}

/* Validate the `unchecked "reason" [requires expr] impl` header. The reason
 * must be non-empty, the target cannot be a bare generic parameter (which
 * would be an unbounded blanket opt-out), and the optional precondition must
 * be a pure bool expression within the impl's generic scope. */
static int sema_validate_unchecked_impl(Sema *s, LangItem *it) {
  if (it == NULL || it->kind != LANG_ITEM_IMPL ||
      !it->as.methods.is_unchecked) {
    return 1;
  }
  const char *reason = it->as.methods.unchecked_reason;
  int has_nonspace = 0;
  if (reason != NULL) {
    for (const char *p = reason; *p != '\0'; p++) {
      if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
        has_nonspace = 1;
        break;
      }
    }
  }
  if (!has_nonspace) {
    sema_error(s, it->as.methods.unchecked_span.line != 0
                      ? it->as.methods.unchecked_span
                      : it->span,
               "E0200",
               "unchecked impl requires a non-empty reason string");
    return 0;
  }
  LangType *ft = it->as.methods.for_type;
  if (ft != NULL && ft->kind == LANG_TYPE_NAMED && !ft->is_view &&
      !ft->is_ptr && !ft->is_box && ft->path.count == 1 &&
      ft->path.parts != NULL && ft->path.parts[0] != NULL &&
      ft->n_generic_args == 0) {
    for (size_t g = 0; g < it->n_generics; g++) {
      if (it->generics[g].name != NULL &&
          strcmp(it->generics[g].name, ft->path.parts[0]) == 0) {
        sema_error(s, it->span, "E0200",
                   "unchecked impl cannot target a bare generic parameter");
        return 0;
      }
    }
  }
  LangExpr *req = it->as.methods.unchecked_requires;
  if (req != NULL) {
    sema_enter_scope(s);
    if (!resolve_generic_scope(s, it)) {
      sema_leave_scope(s);
      return 0;
    }
    LangType *qt = check_expr(s, req, sema_prim(s, LANG_TYPE_BOOL));
    sema_leave_scope(s);
    if (qt == NULL) {
      return 0;
    }
    if (qt->kind != LANG_TYPE_BOOL) {
      char qb[128];
      lang_type_format(qt, qb, sizeof(qb));
      sema_error(s, req->span, "E0200",
                 "unchecked impl requires condition must be 'bool', found "
                 "'%s'",
                 qb);
      return 0;
    }
    if (!sema_contract_expr_pure(req)) {
      sema_error(s, req->span, "E0200",
                 "unchecked impl requires condition must be pure");
      return 0;
    }
  }
  return 1;
}

static int sema_validate_impls(Sema *s) {
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL) {
      continue;
    }
    if (!sema_validate_unchecked_impl(s, it)) {
      return 0;
    }
    if (it->as.methods.for_type != NULL &&
        it->as.methods.for_type->is_dyn) {
      sema_error(s, it->span, "E0200",
                 "cannot implement trait for a trait object type");
      return 0;
    }
    for (size_t m = 0; m < it->as.methods.n_methods; m++) {
      LangItem *mi = it->as.methods.methods[m];
      if (mi == NULL || mi->kind != LANG_ITEM_FN) {
        continue;
      }
      for (size_t prev = 0; prev < m; prev++) {
        LangItem *pi = it->as.methods.methods[prev];
        if (pi != NULL && pi->kind == LANG_ITEM_FN && pi->name != NULL &&
            mi->name != NULL && strcmp(pi->name, mi->name) == 0) {
          sema_error(s, mi->name_span, "E0100",
                     "duplicate method '%s' in impl of trait '%s'",
                     mi->name, it->name != NULL ? it->name : "?");
          return 0;
        }
      }
    }
    {
      LangItem *otrait = sema_find_trait_item(s, it->name);
      LangMarker orphan_marker;
      int builtin_marker =
          otrait == NULL && lang_marker_name_kind(it->name, &orphan_marker);
      int trait_local =
          builtin_marker ||
          (otrait != NULL &&
           sema_same_src_module(otrait->src_path, it->src_path));
      int type_local = sema_type_local_to_impl(s, it->as.methods.for_type,
                                               it->src_path, 0);
      if (!trait_local && !type_local) {
        char tb[128];
        lang_type_format(it->as.methods.for_type, tb, sizeof(tb));
        sema_error(s, it->span, "E0200",
                   "orphan impl of foreign trait '%s' for foreign type '%s'",
                   it->name != NULL ? it->name : "?", tb);
        return 0;
      }
    }
    for (size_t j = 0; j < i; j++) {
      LangItem *prev = s->mod->items[j];
      if (prev == NULL || prev->kind != LANG_ITEM_IMPL ||
          prev->name == NULL || it->name == NULL ||
          strcmp(prev->name, it->name) != 0) {
        continue;
      }
      if ((it->is_mono_instance && prev->n_generics > 0) ||
          (prev->is_mono_instance && it->n_generics > 0)) {
        continue;
      }
      int overlap = 0;
      if (prev->as.methods.n_trait_args == it->as.methods.n_trait_args) {
        if (sema_type_equal(prev->as.methods.for_type,
                            it->as.methods.for_type)) {
          overlap = 1;
          for (size_t ta = 0; ta < prev->as.methods.n_trait_args; ta++) {
            if (!sema_type_equal(prev->as.methods.trait_args[ta],
                                 it->as.methods.trait_args[ta])) {
              overlap = 0;
              break;
            }
          }
        }
        if (!overlap && prev->n_generics > 0) {
          LangType **tmp =
              (LangType **)calloc(prev->n_generics, sizeof(LangType *));
          if (tmp != NULL) {
            if (sema_unify_pattern(s, prev->as.methods.for_type,
                                   it->as.methods.for_type, prev, tmp,
                                   prev->n_generics)) {
              overlap = 1;
              for (size_t k = 0; k < prev->n_generics; k++) {
                if (tmp[k] == NULL) {
                  overlap = 0;
                  break;
                }
              }
              for (size_t ta = 0; overlap && ta < prev->as.methods.n_trait_args;
                   ta++) {
                LangType *pa = sema_subst_type(
                    s, prev->as.methods.trait_args[ta], prev, tmp,
                    prev->n_generics, 0);
                if (pa == NULL || it->as.methods.trait_args[ta] == NULL ||
                    !sema_type_equal(pa, it->as.methods.trait_args[ta])) {
                  overlap = 0;
                }
              }
            }
            free(tmp);
          }
        }
        if (!overlap && it->n_generics > 0) {
          LangType **tmp =
              (LangType **)calloc(it->n_generics, sizeof(LangType *));
          if (tmp != NULL) {
            if (sema_unify_pattern(s, it->as.methods.for_type,
                                   prev->as.methods.for_type, it, tmp,
                                   it->n_generics)) {
              overlap = 1;
              for (size_t k = 0; k < it->n_generics; k++) {
                if (tmp[k] == NULL) {
                  overlap = 0;
                  break;
                }
              }
              for (size_t ta = 0; overlap && ta < it->as.methods.n_trait_args;
                   ta++) {
                LangType *ia = sema_subst_type(
                    s, it->as.methods.trait_args[ta], it, tmp, it->n_generics,
                    0);
                if (ia == NULL || prev->as.methods.trait_args[ta] == NULL ||
                    !sema_type_equal(ia, prev->as.methods.trait_args[ta])) {
                  overlap = 0;
                }
              }
            }
            free(tmp);
          }
        }
      }
      if (overlap) {
        /* Intentional blanket specialization: a concrete or parameterized
         * nominal impl may specialize a blanket impl (`impl[U] Trait for U`)
         * of the same trait. Two blanket impls or two overlapping non-blanket
         * impls remain an ambiguity conflict (`E0100`). */
        int sp_prev = sema_impl_specificity(prev);
        int sp_it = sema_impl_specificity(it);
        if ((sp_prev == 0 && sp_it > 0) || (sp_it == 0 && sp_prev > 0)) {
          continue;
        }
        char tb[128];
        lang_type_format(it->as.methods.for_type, tb, sizeof(tb));
        sema_error(s, it->span, "E0100",
                   "conflicting implementation of trait '%s' for type '%s'",
                   it->name, tb);
        return 0;
      }
    }
    LangItem *trait = sema_find_trait_item(s, it->name);
    if (trait == NULL) {
      LangMarker marker;
      if (lang_marker_name_kind(it->name, &marker)) {
        if (!sema_validate_marker_impl(s, it, marker)) {
          return 0;
        }
        continue;
      }
      if (it->name != NULL && strcmp(it->name, "From") == 0) {
        if (it->as.methods.is_unchecked) {
          sema_error(s, it->span, "E0200",
                     "unchecked impl is only allowed for Send/Share marker "
                     "impls");
          return 0;
        }
        continue;
      }
      sema_error(s, it->span, "E0100", "undefined trait '%s'",
                 it->name != NULL ? it->name : "?");
      return 0;
    }
    if (it->as.methods.is_unchecked &&
        !lang_marker_trait_implies(s->mod, trait->name, LANG_MARKER_SEND,
                                   0) &&
        !lang_marker_trait_implies(s->mod, trait->name, LANG_MARKER_SHARE,
                                   0)) {
      sema_error(s, it->span, "E0200",
                 "unchecked impl is only allowed for Send/Share marker impls");
      return 0;
    }
    if (it->as.methods.n_trait_args != trait->n_generics) {
      sema_error(s, it->span, "E0201",
                 "trait '%s' expects %zu type argument(s), got %zu",
                 trait->name, trait->n_generics,
                 it->as.methods.n_trait_args);
      return 0;
    }
    /* Associated type conformance: trait-declared associated types MUST be
     * bound by the impl; impl bindings MUST refer to declared names. */
    for (size_t ta = 0; ta < trait->as.methods.n_assoc; ta++) {
      const char *an = trait->as.methods.assoc[ta].name;
      int have = 0;
      for (size_t ia = 0; ia < it->as.methods.n_assoc; ia++) {
        if (an != NULL && it->as.methods.assoc[ia].name != NULL &&
            strcmp(an, it->as.methods.assoc[ia].name) == 0 &&
            it->as.methods.assoc[ia].type != NULL) {
          have = 1;
          break;
        }
      }
      if (!have) {
        sema_error(s, it->span, "E0200",
                   "impl of trait '%s' is missing associated type '%s'",
                   trait->name, an != NULL ? an : "?");
        return 0;
      }
    }
    for (size_t ia = 0; ia < it->as.methods.n_assoc; ia++) {
      const char *an = it->as.methods.assoc[ia].name;
      int known = 0;
      for (size_t ta = 0; ta < trait->as.methods.n_assoc; ta++) {
        if (an != NULL && trait->as.methods.assoc[ta].name != NULL &&
            strcmp(an, trait->as.methods.assoc[ta].name) == 0) {
          known = 1;
          break;
        }
      }
      if (!known) {
        sema_error(s, it->as.methods.assoc[ia].span, "E0200",
                   "impl of trait '%s' has undeclared associated type '%s'",
                   trait->name, an != NULL ? an : "?");
        return 0;
      }
    }
    for (size_t sb = 0; sb < trait->n_supertraits; sb++) {
      const char *sn = sema_bound_trait_name(&trait->supertraits[sb]);
      LangMarker super_marker;
      if (sn != NULL && lang_marker_name_kind(sn, &super_marker)) {
        if (!it->as.methods.is_unchecked &&
            !sema_check_impl_marker(s, it, super_marker)) {
          return 0;
        }
        continue;
      }
      if (sn == NULL || sema_builtin_trait_name(sn)) {
        continue;
      }
      int have = 0;
      LangBound *supb = &trait->supertraits[sb];
      LangType **want_sargs = NULL;
      size_t n_want_sargs = supb->n_type_args;
      if (n_want_sargs > 0) {
        want_sargs = (LangType **)sema_alloc(
            s, sizeof(LangType *) * n_want_sargs);
        if (want_sargs == NULL) {
          return 0;
        }
        for (size_t a = 0; a < n_want_sargs; a++) {
          want_sargs[a] = sema_subst_type(
              s, supb->type_args[a], trait, it->as.methods.trait_args,
              it->as.methods.n_trait_args, 0);
        }
      }
      if (sema_find_best_impl(s, it->as.methods.for_type, sn, want_sargs,
                              n_want_sargs, NULL, NULL) != NULL) {
        have = 1;
      }
      if (!have) {
        sema_error(s, it->span, "E0200",
                   "impl of trait '%s' requires an impl of supertrait '%s' "
                   "for the same type",
                   trait->name, sn);
        return 0;
      }
    }
    for (size_t m = 0; m < it->as.methods.n_methods; m++) {
      LangItem *mi = it->as.methods.methods[m];
      if (mi == NULL || mi->kind != LANG_ITEM_FN || mi->name == NULL) {
        continue;
      }
      LangItem *tm = sema_find_method_named(trait, mi->name);
      if (tm == NULL) {
        sema_error(s, mi->name_span, "E0200",
                   "impl of trait '%s' for type has extra method '%s'",
                   trait->name, mi->name);
        return 0;
      }
      if (!sema_trait_signatures_match(s, trait, tm, it, mi)) {
        sema_error(s, mi->name_span, "E0200",
                   "method '%s' does not match trait '%s' signature",
                   mi->name, trait->name);
        return 0;
      }
    }
    for (size_t m = 0; m < trait->as.methods.n_methods; m++) {
      LangItem *tm = trait->as.methods.methods[m];
      if (tm == NULL || tm->kind != LANG_ITEM_FN || tm->name == NULL) {
        continue;
      }
      if (sema_find_method_named(it, tm->name) == NULL) {
        sema_error(s, it->span, "E0200",
                   "impl of trait '%s' is missing required method '%s'",
                   trait->name, tm->name);
        return 0;
      }
    }
  }
  return 1;
}

static int sema_contract_expr_pure(const LangExpr *e) {
  if (e == NULL) {
    return 1;
  }
  switch (e->kind) {
    case LANG_EXPR_ASSIGN:
    case LANG_EXPR_TRY:
    case LANG_EXPR_BLOCK:
    case LANG_EXPR_SPAWN:
    case LANG_EXPR_TIMER:
      return 0;
    case LANG_EXPR_UNARY:
      return sema_contract_expr_pure(e->as.unary.operand);
    case LANG_EXPR_BINARY:
      return sema_contract_expr_pure(e->as.binary.lhs) &&
             sema_contract_expr_pure(e->as.binary.rhs);
    case LANG_EXPR_CALL:
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        if (!sema_contract_expr_pure(e->as.call.args[i])) {
          return 0;
        }
      }
      return sema_contract_expr_pure(e->as.call.callee);
    case LANG_EXPR_INDEX:
      return sema_contract_expr_pure(e->as.index.base) &&
             sema_contract_expr_pure(e->as.index.index);
    case LANG_EXPR_FIELD:
      return sema_contract_expr_pure(e->as.field.base);
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (!sema_contract_expr_pure(e->as.array.elems[i])) {
          return 0;
        }
      }
      return 1;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        if (!sema_contract_expr_pure(e->as.tuple.elems[i])) {
          return 0;
        }
      }
      return 1;
    case LANG_EXPR_CAST:
      return sema_contract_expr_pure(e->as.cast.operand);
    case LANG_EXPR_COALESCE:
      return sema_contract_expr_pure(e->as.coalesce.lhs) &&
             sema_contract_expr_pure(e->as.coalesce.rhs);
    default:
      return 1;
  }
}

static int sema_check_contract_clause(Sema *s,
                                      const LangContractClause *cl) {
  if (cl == NULL || cl->expr == NULL) {
    return 1;
  }
  const char *kw = cl->keyword != NULL ? cl->keyword : "requires";
  int is_ensures = strcmp(kw, "ensures") == 0;
  int is_decreases = strcmp(kw, "decreases") == 0;
  int is_requires = strcmp(kw, "requires") == 0;
  int is_invariant = strcmp(kw, "invariant") == 0;
  if (!is_ensures && !is_decreases && !is_requires && !is_invariant) {
    sema_error(s, cl->span, "E0200", "unsupported contract clause '%s'", kw);
    return 0;
  }
  if (!sema_contract_expr_pure(cl->expr)) {
    sema_error(s, cl->span, "E0200",
               "'%s' contract expression must be pure (no assignment, "
               "try, or block expressions)",
               kw);
    return 0;
  }
  int entered = 0;
  int ok = 1;
  if (is_ensures) {
    sema_enter_scope(s);
    entered = 1;
    LangType *rt = s->cur_return != NULL
                       ? s->cur_return
                       : sema_prim(s, LANG_TYPE_VOID);
    ok = sema_push_symbol(s, "result", SYM_VAR, cl->span, NULL, rt);
  }
  LangType *want = is_decreases ? NULL : sema_prim(s, LANG_TYPE_BOOL);
  LangType *ct = ok ? check_expr(s, cl->expr, want) : NULL;
  if (ct == NULL) {
    ok = 0;
  } else if (is_decreases) {
    if (!lang_type_is_integer(ct)) {
      char tb[128];
      lang_type_format(ct, tb, sizeof(tb));
      sema_error(s, cl->expr->span, "E0200",
                 "'decreases' clause must be an integer expression, found "
                 "'%s'",
                 tb);
      ok = 0;
    }
  } else if (ct->kind != LANG_TYPE_BOOL) {
    char tb[128];
    lang_type_format(ct, tb, sizeof(tb));
    sema_error(s, cl->expr->span, "E0200",
               "'%s' contract clause must be 'bool', found '%s'", kw, tb);
    ok = 0;
  }
  if (entered) {
    sema_leave_scope(s);
  }
  return ok;
}

static int sema_check_fn_contracts(Sema *s, const LangItem *it) {
  if (it == NULL || it->kind != LANG_ITEM_FN) {
    return 1;
  }
  for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
    if (!sema_check_contract_clause(s, &it->as.fn.contracts[i])) {
      return 0;
    }
  }
  return 1;
}

static int check_fn_body(Sema *s, LangItem *it, LangParam *params,
                         size_t n_params, LangBlock *body, LangType *ret) {
  s->cur_fn = it;
  s->cur_return = ret != NULL ? ret : sema_prim(s, LANG_TYPE_VOID);
  if (it != NULL && it->kind == LANG_ITEM_FN) {
    s->cur_needs = it->as.fn.needs;
    s->n_cur_needs = it->as.fn.n_needs;
    s->cur_provides = it->as.fn.provides;
    s->n_cur_provides = it->as.fn.n_provides;
  } else {
    s->cur_needs = NULL;
    s->n_cur_needs = 0;
    s->cur_provides = NULL;
    s->n_cur_provides = 0;
  }
  s->loop_depth = 0;
  s->n_loop_labels = 0;
  s->defer_depth = 0;
  sema_enter_scope(s);
  int ok = resolve_generic_scope(s, it);
  for (size_t i = 0; ok && i < n_params; i++) {
    ok = sema_push_symbol(s, params[i].name, SYM_VAR, params[i].span, NULL,
                          params[i].type);
  }
  if (ok) {
    ok = sema_check_fn_contracts(s, it);
  }
  if (ok && it != NULL && it->kind == LANG_ITEM_FN && it->name != NULL &&
      strncmp(it->name, "$lang_closure_infer$", 20u) == 0 &&
      it->as.fn.return_type == NULL && body != NULL && body->count == 1 &&
      body->stmts[0] != NULL && body->stmts[0]->kind == LANG_STMT_RETURN &&
      body->stmts[0]->as.return_stmt.value != NULL) {
    LangType *inferred =
        check_expr(s, body->stmts[0]->as.return_stmt.value, NULL);
    if (inferred == NULL) {
      ok = 0;
    } else if (inferred->kind == LANG_TYPE_VOID) {
      sema_error(s, body->stmts[0]->as.return_stmt.value->span, "E0200",
                 "expression-bodied closure must produce a non-void value");
      ok = 0;
    } else {
      it->as.fn.return_type = inferred;
      s->cur_return = inferred;
    }
  }
  if (ok) {
    ok = check_block(s, body, 0);
  }
  sema_leave_scope(s);
  s->cur_fn = NULL;
  s->cur_return = NULL;
  s->cur_needs = NULL;
  s->n_cur_needs = 0;
  s->cur_provides = NULL;
  s->n_cur_provides = 0;
  return ok;
}

/* Pre-register the VM/native builtins (print_*, assert, str_len, str_concat)
 * as prelude functions so single-file `lang check` accepts them without an
 * explicit `extern "lang" fn ...;` declaration. A module-level declaration of
 * the same name already registered in pass 1 wins. */
static void register_prelude_builtins(Sema *s) {
  int count = lang_builtin_fn_count();
  for (int i = 0; i < count; i++) {
    const LangBuiltinFnSig *sig = lang_builtin_fn((unsigned)i);
    if (sig == NULL || sig->name == NULL) {
      continue;
    }
    const char *name = sig->name;
    if (find_value_symbol(s, name) != NULL) {
      continue;
    }
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 1;
    LangItem *it = (LangItem *)sema_alloc(s, sizeof(LangItem));
    if (it == NULL) {
      return;
    }
    it->kind = LANG_ITEM_EXTERN;
    it->name = name;
    it->name_span = sp;
    int arity = sig->arity;
    if (arity > 0) {
      LangParam *params = (LangParam *)sema_alloc(
          s, (size_t)arity * sizeof(LangParam));
      if (params == NULL) {
        return;
      }
      for (int p = 0; p < arity; p++) {
        LangType *pt = sema_prim(s, p == 0 ? sig->arg0 : sig->arg1);
        if (pt == NULL) {
          return;
        }
        params[p].name = p == 0 ? "value" : "other";
        params[p].span = sp;
        params[p].type = pt;
      }
      it->as.extern_decl.params = params;
      it->as.extern_decl.n_params = (size_t)arity;
    }
    if (sig->ret != LANG_TYPE_VOID) {
      LangType *rt = sema_prim(s, sig->ret);
      if (rt == NULL) {
        return;
      }
      it->as.extern_decl.return_type = rt;
    }
    it->as.extern_decl.extern_name = "lang";
    if (!sema_push_symbol(s, name, SYM_FN, sp, it, NULL)) {
      return;
    }
  }
}

/* Public declarations must not expose module-private types in their exposed
 * signatures/fields/payloads (E0371). Loader linking validates cross-module
 * cases; this also covers single-file `lang check` without the loader. */
static int sema_check_pub_type_refs(Sema *s, const LangType *t) {
  if (t == NULL || s->failed) {
    return 0;
  }
  if (t->kind == LANG_TYPE_NAMED && t->path.parts != NULL &&
      t->path.count == 1u && t->path.parts[0] != NULL) {
    const char *name = t->path.parts[0];
    LangTypeKind bk;
    if (!lang_builtin_type_kind(name, &bk) &&
        lang_tuple_name_arity(name) == 0) {
      SemaSymbol *sym = find_type_symbol(s, name);
      if (sym != NULL && sym->kind != SYM_GENERIC_PARAM && sym->item != NULL &&
          (sym->kind == SYM_STRUCT || sym->kind == SYM_ENUM ||
           sym->kind == SYM_TYPE_ALIAS) &&
          !sym->item->is_pub) {
        int same_module =
            sym->item->src_path == NULL || s->cur_path == NULL ||
            strcmp(sym->item->src_path, s->cur_path) == 0;
        if (same_module) {
          sema_error(s, t->span, "E0371",
                     "public interface exposes private type '%s'", name);
          return 0;
        }
      }
    }
  }
  if (sema_check_pub_type_refs(s, t->elem) == 0) {
    return 0;
  }
  for (size_t i = 0; i < t->n_generic_args; i++) {
    if (sema_check_pub_type_refs(s, t->generic_args[i]) == 0) {
      return 0;
    }
  }
  for (size_t i = 0; i < t->n_param_types; i++) {
    if (sema_check_pub_type_refs(s, t->param_types[i]) == 0) {
      return 0;
    }
  }
  if (t->return_type != NULL &&
      sema_check_pub_type_refs(s, t->return_type) == 0) {
    return 0;
  }
  return 1;
}

static void sema_check_pub_interface(Sema *s) {
  for (size_t i = 0; i < s->mod->n_items && !s->failed; i++) {
    LangItem *it = s->mod->items[i];
    s->cur_path = it->src_path;
    if (it->kind == LANG_ITEM_TRAIT) {
      for (size_t m = 0; m < it->as.methods.n_methods && !s->failed; m++) {
        LangItem *mi = it->as.methods.methods[m];
        if (mi == NULL) {
          continue;
        }
        for (size_t p = 0; p < mi->as.fn.n_params && !s->failed; p++) {
          (void)sema_check_pub_type_refs(s, mi->as.fn.params[p].type);
        }
        (void)sema_check_pub_type_refs(s, mi->as.fn.return_type);
      }
      continue;
    }
    if (!it->is_pub) {
      continue;
    }
    switch (it->kind) {
      case LANG_ITEM_FN:
        for (size_t p = 0; p < it->as.fn.n_params && !s->failed; p++) {
          (void)sema_check_pub_type_refs(s, it->as.fn.params[p].type);
        }
        (void)sema_check_pub_type_refs(s, it->as.fn.return_type);
        break;
      case LANG_ITEM_EXTERN:
        for (size_t p = 0; p < it->as.extern_decl.n_params && !s->failed;
             p++) {
          (void)sema_check_pub_type_refs(s,
                                         it->as.extern_decl.params[p].type);
        }
        (void)sema_check_pub_type_refs(s, it->as.extern_decl.return_type);
        break;
      case LANG_ITEM_STRUCT:
        for (size_t f = 0; f < it->as.struct_decl.n_fields && !s->failed;
             f++) {
          (void)sema_check_pub_type_refs(s,
                                         it->as.struct_decl.fields[f].type);
        }
        break;
      case LANG_ITEM_ENUM:
        for (size_t v = 0; v < it->as.enum_decl.n_variants && !s->failed;
             v++) {
          const LangVariant *var = &it->as.enum_decl.variants[v];
          for (size_t p = 0; p < var->n_payload && !s->failed; p++) {
            (void)sema_check_pub_type_refs(s, var->payload[p]);
          }
        }
        break;
      case LANG_ITEM_TYPE:
        (void)sema_check_pub_type_refs(s, it->as.type_decl.type);
        break;
      case LANG_ITEM_CONST:
      case LANG_ITEM_GLOBAL:
        (void)sema_check_pub_type_refs(s, it->as.const_decl.type);
        break;
      default:
        break;
    }
  }
}


/* ---------------------------------------------------------------------- */
/* By-value recursive aggregate detection                                   */
/* ---------------------------------------------------------------------- */

#define SEMA_RECURSION_MAX_DEPTH 64u
#define SEMA_RECURSION_MAX_BINDS 64u

typedef struct SemaCycleBind {
  const char *name;
  const LangType *type; /* NULL when an unbound template parameter */
} SemaCycleBind;

typedef struct SemaCycleCtx {
  Sema *s;
  LangItem *active[64];
  size_t n_active;
  SemaCycleBind binds[SEMA_RECURSION_MAX_BINDS];
  size_t n_binds;
} SemaCycleCtx;

static const LangType *sema_cycle_lookup_bind(const SemaCycleCtx *ctx,
                                              const char *name) {
  for (size_t i = ctx->n_binds; i > 0; i--) {
    if (ctx->binds[i - 1u].name != NULL &&
        strcmp(ctx->binds[i - 1u].name, name) == 0) {
      return ctx->binds[i - 1u].type;
    }
  }
  return NULL;
}

static int sema_cycle_type(SemaCycleCtx *ctx, const LangType *t,
                           unsigned depth, int in_generic_bind);

static int sema_cycle_item(SemaCycleCtx *ctx, LangItem *item,
                           const LangType *occurrence) {
  if (item == NULL ||
      (item->kind != LANG_ITEM_STRUCT && item->kind != LANG_ITEM_ENUM)) {
    return 0;
  }
  for (size_t i = 0; i < ctx->n_active; i++) {
    if (ctx->active[i] == item) {
      return 1;
    }
  }
  if (ctx->n_active >= sizeof(ctx->active) / sizeof(ctx->active[0])) {
    return 0;
  }
  size_t saved_binds = ctx->n_binds;
  if (item->n_generics > 0) {
    size_t nargs = occurrence != NULL ? occurrence->n_generic_args : 0;
    for (size_t i = 0; i < item->n_generics; i++) {
      if (ctx->n_binds >= SEMA_RECURSION_MAX_BINDS) {
        break;
      }
      ctx->binds[ctx->n_binds].name = item->generics[i].name;
      ctx->binds[ctx->n_binds].type = i < nargs ? occurrence->generic_args[i]
                                                : NULL;
      ctx->n_binds++;
    }
  }
  ctx->active[ctx->n_active++] = item;
  int found = 0;
  if (item->kind == LANG_ITEM_STRUCT) {
    for (size_t i = 0; i < item->as.struct_decl.n_fields && !found; i++) {
      found = sema_cycle_type(ctx, item->as.struct_decl.fields[i].type, 0u,
                              0);
    }
  } else {
    for (size_t v = 0; v < item->as.enum_decl.n_variants && !found; v++) {
      const LangVariant *var = &item->as.enum_decl.variants[v];
      for (size_t p = 0; p < var->n_payload && !found; p++) {
        found = sema_cycle_type(ctx, var->payload[p], 0u, 0);
      }
    }
  }
  ctx->n_active--;
  ctx->n_binds = saved_binds;
  return found;
}

/* Returns 1 when `t` contains a by-value reference back to an active
 * aggregate item. Generic parameters are substituted through `ctx->binds`
 * so `struct A[T] { x: T }; struct B { a: A[B] }` is detected too. */
static int sema_cycle_type(SemaCycleCtx *ctx, const LangType *t,
                           unsigned depth, int in_generic_bind) {
  if (t == NULL || depth > SEMA_RECURSION_MAX_DEPTH) {
    return 0;
  }
  if (lang_type_is_box(t, NULL) || lang_type_is_ptr(t, NULL)) {
    /* Heap/raw-pointer indirection breaks by-value aggregate recursion. */
    return 0;
  }
  switch (t->kind) {
    case LANG_TYPE_ARRAY:
      return sema_cycle_type(ctx, t->elem, depth + 1u, in_generic_bind);
    case LANG_TYPE_FN: {
      /* Function values do not store captures by value in the current ABI. */
      return 0;
    }
    case LANG_TYPE_NAMED: {
      if (t->path.count != 1 || t->path.parts == NULL ||
          t->path.parts[0] == NULL) {
        return 0;
      }
      const char *name = t->path.parts[0];
      const LangType *bound = sema_cycle_lookup_bind(ctx, name);
      if (bound != NULL) {
        if (!in_generic_bind) {
          return sema_cycle_type(ctx, bound, depth + 1u, 1);
        }
        return 0;
      }
      if (in_generic_bind) {
        /* Unknown generic parameter inside a substituted argument: stop. */
        SemaSymbol *gsym = find_type_symbol(ctx->s, name);
        if (gsym != NULL && gsym->kind == SYM_GENERIC_PARAM) {
          return 0;
        }
      }
      SemaSymbol *sym = find_type_symbol(ctx->s, name);
      if (sym == NULL || sym->item == NULL) {
        return 0;
      }
      if (sym->item->kind != LANG_ITEM_STRUCT &&
          sym->item->kind != LANG_ITEM_ENUM) {
        return 0;
      }
      return sema_cycle_item(ctx, sym->item, t);
    }
    default:
      return 0;
  }
}

static void sema_check_recursive_aggregates(Sema *s) {
  if (s == NULL || s->mod == NULL) {
    return;
  }
  for (size_t i = 0; i < s->mod->n_items && !s->failed; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || it->name == NULL ||
        (it->kind != LANG_ITEM_STRUCT && it->kind != LANG_ITEM_ENUM)) {
      continue;
    }
    SemaCycleCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.s = s;
    if (sema_cycle_item(&ctx, it, NULL)) {
      s->cur_path = it->src_path;
      sema_error(s, it->name_span, "E0200",
                 "recursive aggregate type '%s' has infinite size; "
                 "by-value recursion requires explicit indirection "
                 "such as Box[T]",
                 it->name);
      return;
    }
  }
}

static LangItem *sema_find_drop_decl(Sema *s, const LangType *t) {
  if (s == NULL || s->mod == NULL || t == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_DROP ||
        it->as.drop_decl.type == NULL) {
      continue;
    }
    if (sema_type_equal(it->as.drop_decl.type, t)) {
      return it;
    }
  }
  return NULL;
}

static int sema_type_contains_drop(Sema *s, const LangType *t,
                                   unsigned depth) {
  if (s == NULL || t == NULL || depth > 64u) {
    return 0;
  }
  if (sema_find_drop_decl(s, t) != NULL) {
    return 1;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (!lang_tuple_type_elements(t, &elems, &nelems)) {
      return 0;
    }
    for (size_t i = 0; i < nelems; i++) {
      if (sema_type_contains_drop(s, elems[i], depth + 1u)) {
        return 1;
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return sema_type_contains_drop(s, t->elem, depth + 1u);
  }
  if (t->kind != LANG_TYPE_NAMED || t->path.count != 1 ||
      t->path.parts == NULL || t->path.parts[0] == NULL) {
    return 0;
  }
  SemaSymbol *sym = find_type_symbol(s, t->path.parts[0]);
  if (sym == NULL || sym->item == NULL) {
    return 0;
  }
  LangItem *it = sym->item;
  if (it->kind == LANG_ITEM_TYPE) {
    return sema_type_contains_drop(s, it->as.type_decl.type, depth + 1u);
  }
  if (it->kind == LANG_ITEM_STRUCT) {
    for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
      if (sema_type_contains_drop(s, it->as.struct_decl.fields[f].type,
                                  depth + 1u)) {
        return 1;
      }
    }
  } else if (it->kind == LANG_ITEM_ENUM) {
    for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
      const LangVariant *var = &it->as.enum_decl.variants[v];
      for (size_t p = 0; p < var->n_payload; p++) {
        if (sema_type_contains_drop(s, var->payload[p], depth + 1u)) {
          return 1;
        }
      }
    }
  }
  return 0;
}

static int sema_item_has_drop_decl(Sema *s, const LangItem *it) {
  if (s == NULL || s->mod == NULL || it == NULL || it->name == NULL ||
      (it->kind != LANG_ITEM_STRUCT && it->kind != LANG_ITEM_ENUM)) {
    return 0;
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *d = s->mod->items[i];
    if (d == NULL || d->kind != LANG_ITEM_DROP ||
        d->as.drop_decl.type == NULL || d->as.drop_decl.type->is_view) {
      continue;
    }
    const LangType *dt = d->as.drop_decl.type;
    if (dt->kind == LANG_TYPE_NAMED &&
        dt->path.count > 0 && dt->path.parts != NULL &&
        dt->path.parts[dt->path.count - 1u] != NULL &&
        strcmp(dt->path.parts[dt->path.count - 1u], it->name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int sema_type_contains_linear(Sema *s, const LangType *t,
                                     unsigned depth) {
  if (s == NULL || t == NULL || depth > 64u) {
    return depth > 64u;
  }
  if (t->is_linear) {
    return 1;
  }
  if (t->is_view) {
    return 0;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (!lang_tuple_type_elements(t, &elems, &nelems)) {
      return 0;
    }
    for (size_t i = 0; i < nelems; i++) {
      if (sema_type_contains_linear(s, elems[i], depth + 1u)) {
        return 1;
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return sema_type_contains_linear(s, t->elem, depth + 1u);
  }
  if (t->kind != LANG_TYPE_NAMED || t->is_ptr || t->is_box || t->is_dyn) {
    return 0;
  }
  LangItem *it = sema_lookup_nominal_item(s, t);
  if (it == NULL) {
    return 0;
  }
  if (it->is_linear) {
    return 1;
  }
  if (it->kind == LANG_ITEM_TYPE) {
    return sema_type_contains_linear(s, it->as.type_decl.type, depth + 1u);
  }
  if (it->kind == LANG_ITEM_STRUCT) {
    for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
      if (sema_type_contains_linear(s, it->as.struct_decl.fields[f].type,
                                    depth + 1u)) {
        return 1;
      }
    }
  } else if (it->kind == LANG_ITEM_ENUM) {
    for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
      const LangVariant *var = &it->as.enum_decl.variants[v];
      for (size_t p = 0; p < var->n_payload; p++) {
        if (sema_type_contains_linear(s, var->payload[p], depth + 1u)) {
          return 1;
        }
      }
    }
  }
  return 0;
}

static int sema_type_copy_allowed(Sema *s, const LangType *t,
                                  unsigned depth, const char **reason) {
  if (reason != NULL) {
    *reason = "type is not Copy";
  }
  if (t == NULL) {
    return 0;
  }
  if (depth > 64u) {
    if (reason != NULL) {
      *reason = "recursive type exceeds @derive(Copy) depth bound";
    }
    return 0;
  }
  if (t->is_view) {
    if (reason != NULL) {
      *reason = "view types are not Copy";
    }
    return 0;
  }
  if (t->is_ptr) {
    return 1;
  }
  if (t->is_linear) {
    if (reason != NULL) {
      *reason = "linear types are not Copy";
    }
    return 0;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (!lang_tuple_type_elements(t, &elems, &nelems)) {
      return 0;
    }
    for (size_t i = 0; i < nelems; i++) {
      if (!sema_type_copy_allowed(s, elems[i], depth + 1u, reason)) {
        return 0;
      }
    }
    return 1;
  }
  switch (t->kind) {
    case LANG_TYPE_BOOL:
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
    case LANG_TYPE_F32:
    case LANG_TYPE_F64:
    case LANG_TYPE_FN:
      return 1;
    case LANG_TYPE_VOID:
      if (reason != NULL) {
        *reason = "void is not Copy";
      }
      return 0;
    case LANG_TYPE_STR:
      if (reason != NULL) {
        *reason = "str is not Copy";
      }
      return 0;
    case LANG_TYPE_ARRAY:
      return sema_type_copy_allowed(s, t->elem, depth + 1u, reason);
    case LANG_TYPE_NAMED: {
      if (t->is_box) {
        if (reason != NULL) {
          *reason = "Box[T] is not Copy";
        }
        return 0;
      }
      if (t->is_dyn) {
        if (reason != NULL) {
          *reason = "trait objects are not Copy";
        }
        return 0;
      }
      LangBuiltinGeneric bg = LANG_BG_NONE;
      if (lang_type_is_builtin_generic(t, &bg)) {
        if (reason != NULL) {
          *reason = "builtin container types are not Copy";
        }
        return 0;
      }
      LangItem *it = sema_lookup_nominal_item(s, t);
      if (it == NULL) {
        if (reason != NULL) {
          *reason = "type is not Copy";
        }
        return 0;
      }
      if (it->is_linear) {
        if (reason != NULL) {
          *reason = "linear types are not Copy";
        }
        return 0;
      }
      if (it->kind == LANG_ITEM_TYPE) {
        if (it->as.type_decl.type == NULL) {
          return 0;
        }
        return sema_type_copy_allowed(s, it->as.type_decl.type, depth + 1u,
                                      reason);
      }
      if (it->kind != LANG_ITEM_STRUCT && it->kind != LANG_ITEM_ENUM) {
        return 0;
      }
      if (it->n_generics > 0 || t->n_generic_args > 0) {
        if (reason != NULL) {
          *reason = "generic aggregate types are not supported by "
                    "@derive(Copy)";
        }
        return 0;
      }
      if (!it->is_copy && !it->derive_copy) {
        if (reason != NULL) {
          *reason = "type is not Copy; mark it copy or @derive(Copy)";
        }
        return 0;
      }
      if (sema_item_has_drop_decl(s, it)) {
        if (reason != NULL) {
          *reason = "type has a drop declaration";
        }
        return 0;
      }
      if (sema_type_contains_drop(s, t, 0u)) {
        if (reason != NULL) {
          *reason = "type contains a drop-typed value";
        }
        return 0;
      }
      if (sema_type_contains_linear(s, t, 0u)) {
        if (reason != NULL) {
          *reason = "type contains a linear value";
        }
        return 0;
      }
      if (it->kind == LANG_ITEM_STRUCT) {
        for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
          if (!sema_type_copy_allowed(
                  s, it->as.struct_decl.fields[f].type, depth + 1u, reason)) {
            return 0;
          }
        }
      } else {
        for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
          const LangVariant *var = &it->as.enum_decl.variants[v];
          for (size_t p = 0; p < var->n_payload; p++) {
            if (!sema_type_copy_allowed(s, var->payload[p], depth + 1u,
                                        reason)) {
              return 0;
            }
          }
        }
      }
      return 1;
    }
    default:
      return 0;
  }
}

static int sema_type_eq_allowed(Sema *s, const LangType *t,
                                unsigned depth, const char **reason) {
  if (reason != NULL) {
    *reason = "type is not comparable under @derive(Eq)";
  }
  if (t == NULL) {
    return 0;
  }
  if (depth > 64u) {
    if (reason != NULL) {
      *reason = "recursive type exceeds @derive(Eq) depth bound";
    }
    return 0;
  }
  if (t->is_view) {
    if (reason != NULL) {
      *reason = "view types are not supported by @derive(Eq)";
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_BOOL || t->kind == LANG_TYPE_STR ||
      lang_type_is_integer(t) || lang_type_is_float(t)) {
    return 1;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (!lang_tuple_type_elements(t, &elems, &nelems)) {
      return 0;
    }
    for (size_t i = 0; i < nelems; i++) {
      if (!sema_type_eq_allowed(s, elems[i], depth + 1u, reason)) {
        return 0;
      }
    }
    return 1;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    if (reason != NULL) {
      *reason = "array types are not supported by @derive(Eq)";
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_FN) {
    if (reason != NULL) {
      *reason = "function values are not supported by @derive(Eq)";
    }
    return 0;
  }
  if (t->kind != LANG_TYPE_NAMED) {
    if (reason != NULL) {
      *reason = "only bool, numeric, str, tuples, and @derive(Eq) "
                "aggregates are supported";
    }
    return 0;
  }
  if (t->is_ptr) {
    if (reason != NULL) {
      *reason = "raw pointer types are not supported by @derive(Eq)";
    }
    return 0;
  }
  if (t->is_box) {
    if (reason != NULL) {
      *reason = "Box[T] is not supported by @derive(Eq)";
    }
    return 0;
  }
  if (t->is_dyn) {
    if (reason != NULL) {
      *reason = "trait objects are not supported by @derive(Eq)";
    }
    return 0;
  }
  LangBuiltinGeneric bg = LANG_BG_NONE;
  if (lang_type_is_builtin_generic(t, &bg)) {
    if (reason != NULL) {
      *reason = "builtin container types are not supported by @derive(Eq)";
    }
    return 0;
  }
  if (sema_type_contains_linear(s, t, 0u)) {
    if (reason != NULL) {
      *reason = "linear types are not supported by @derive(Eq)";
    }
    return 0;
  }
  LangItem *it = sema_lookup_nominal_item(s, t);
  if (it == NULL) {
    if (reason != NULL) {
      *reason = "type is not comparable under @derive(Eq)";
    }
    return 0;
  }
  if (it->kind == LANG_ITEM_TYPE) {
    if (it->as.type_decl.type == NULL) {
      return 0;
    }
    return sema_type_eq_allowed(s, it->as.type_decl.type, depth + 1u, reason);
  }
  if (it->kind != LANG_ITEM_STRUCT && it->kind != LANG_ITEM_ENUM) {
    return 0;
  }
  if (it->n_generics > 0 || t->n_generic_args > 0) {
    if (reason != NULL) {
      *reason = "generic aggregate types are not supported by @derive(Eq)";
    }
    return 0;
  }
  if (!it->derive_eq) {
    if (reason != NULL) {
      *reason = "type does not @derive(Eq)";
    }
    return 0;
  }
  if (it->kind == LANG_ITEM_STRUCT) {
    for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
      if (!sema_type_eq_allowed(s, it->as.struct_decl.fields[f].type,
                                depth + 1u, reason)) {
        return 0;
      }
    }
  } else {
    for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
      const LangVariant *var = &it->as.enum_decl.variants[v];
      for (size_t p = 0; p < var->n_payload; p++) {
        if (!sema_type_eq_allowed(s, var->payload[p], depth + 1u, reason)) {
          return 0;
        }
      }
    }
  }
  return 1;
}

static LangSpan sema_derive_span(const LangItem *it, int copy_derive) {
  LangSpan sp = copy_derive ? it->derive_copy_span : it->derive_eq_span;
  if (sp.line == 0) {
    sp = it->name_span;
  }
  return sp;
}

static int sema_validate_derives(Sema *s) {
  if (s == NULL || s->mod == NULL) {
    return 1;
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL || (it->kind != LANG_ITEM_STRUCT &&
                       it->kind != LANG_ITEM_ENUM)) {
      continue;
    }
    if (!it->derive_copy && !it->derive_eq) {
      continue;
    }
    const char *tn = it->name != NULL ? it->name : "?";
    if (it->derive_copy) {
      LangSpan dsp = sema_derive_span(it, 1);
      if (it->n_generics > 0) {
        sema_error(s, dsp, "E0200",
                   "generic type '%s' cannot @derive(Copy)", tn);
        return 0;
      }
      if (it->is_linear || sema_item_has_drop_decl(s, it)) {
        sema_error(s, dsp, "E0200",
                   "linear or drop-typed type '%s' cannot @derive(Copy)", tn);
        return 0;
      }
      if (it->kind == LANG_ITEM_STRUCT) {
        for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
          LangField *fld = &it->as.struct_decl.fields[f];
          if (sema_type_contains_linear(s, fld->type, 0u) ||
              sema_type_contains_drop(s, fld->type, 0u)) {
            sema_error(s, fld->span, "E0200",
                       "field '%s' of @derive(Copy) type '%s' contains a "
                       "linear or drop-typed value",
                       fld->name != NULL ? fld->name : "?", tn);
            return 0;
          }
          const char *why = NULL;
          if (!sema_type_copy_allowed(s, fld->type, 0u, &why)) {
            char fb[128];
            lang_type_format(fld->type, fb, sizeof(fb));
            sema_error(s, fld->span, "E0200",
                       "field '%s' of @derive(Copy) type '%s' has non-Copy "
                       "type '%s': %s",
                       fld->name != NULL ? fld->name : "?", tn, fb,
                       why != NULL ? why : "type is not Copy");
            return 0;
          }
        }
      } else {
        for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
          LangVariant *var = &it->as.enum_decl.variants[v];
          for (size_t p = 0; p < var->n_payload; p++) {
            if (sema_type_contains_linear(s, var->payload[p], 0u) ||
                sema_type_contains_drop(s, var->payload[p], 0u)) {
              sema_error(s, var->span, "E0200",
                         "payload %zu of variant '%s' in @derive(Copy) type "
                         "'%s' contains a linear or drop-typed value",
                         p, var->name != NULL ? var->name : "?", tn);
              return 0;
            }
            const char *why = NULL;
            if (!sema_type_copy_allowed(s, var->payload[p], 0u, &why)) {
              char pb[128];
              lang_type_format(var->payload[p], pb, sizeof(pb));
              sema_error(s, var->span, "E0200",
                         "payload %zu of variant '%s' in @derive(Copy) type "
                         "'%s' has non-Copy type '%s': %s",
                         p, var->name != NULL ? var->name : "?", tn, pb,
                         why != NULL ? why : "type is not Copy");
              return 0;
            }
          }
        }
      }
    }
    if (it->derive_eq) {
      LangSpan dsp = sema_derive_span(it, 0);
      if (it->n_generics > 0) {
        sema_error(s, dsp, "E0200",
                   "generic type '%s' cannot @derive(Eq)", tn);
        return 0;
      }
      if (it->kind == LANG_ITEM_STRUCT) {
        for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
          LangField *fld = &it->as.struct_decl.fields[f];
          const char *why = NULL;
          if (!sema_type_eq_allowed(s, fld->type, 0u, &why)) {
            char fb[128];
            lang_type_format(fld->type, fb, sizeof(fb));
            sema_error(s, fld->span, "E0200",
                       "field '%s' of @derive(Eq) type '%s' has "
                       "non-comparable type '%s': %s",
                       fld->name != NULL ? fld->name : "?", tn, fb,
                       why != NULL ? why : "type is not comparable");
            return 0;
          }
        }
      } else {
        for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
          LangVariant *var = &it->as.enum_decl.variants[v];
          for (size_t p = 0; p < var->n_payload; p++) {
            const char *why = NULL;
            if (!sema_type_eq_allowed(s, var->payload[p], 0u, &why)) {
              char pb[128];
              lang_type_format(var->payload[p], pb, sizeof(pb));
              sema_error(s, var->span, "E0200",
                         "payload %zu of variant '%s' in @derive(Eq) type "
                         "'%s' has non-comparable type '%s': %s",
                         p, var->name != NULL ? var->name : "?", tn, pb,
                         why != NULL ? why : "type is not comparable");
              return 0;
            }
          }
        }
      }
    }
  }
  for (size_t i = 0; i < s->mod->n_items; i++) {
    LangItem *it = s->mod->items[i];
    if (it != NULL && it->derive_copy &&
        (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM)) {
      it->is_copy = 1;
    }
  }
  return 1;
}

static void sema_validate_drop_usage(Sema *s) {
  if (s == NULL || s->mod == NULL) {
    return;
  }
  for (size_t i = 0; i < s->mod->n_items && !s->failed; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL) {
      continue;
    }
    if (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM) {
      int has_drop = 0;
      LangSpan field_span = it->span;
      if (it->kind == LANG_ITEM_STRUCT) {
        for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
          LangField *fld = &it->as.struct_decl.fields[f];
          if (sema_type_contains_drop(s, fld->type, 0u)) {
            has_drop = 1;
            field_span = fld->span;
            break;
          }
        }
      } else {
        for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
          LangVariant *var = &it->as.enum_decl.variants[v];
          for (size_t p = 0; p < var->n_payload; p++) {
            if (sema_type_contains_drop(s, var->payload[p], 0u)) {
              has_drop = 1;
              field_span = var->span;
              break;
            }
          }
          if (has_drop) {
            break;
          }
        }
      }
      if (has_drop && it->n_generics > 0 &&
          lang_tuple_name_arity(it->name) == 0) {
        sema_error(s, field_span, "E0200",
                   "generic aggregate '%s' cannot contain drop-typed "
                   "fields or payloads; use a concrete aggregate type",
                   it->name != NULL ? it->name : "?");
        return;
      }
      if (has_drop && it->is_copy) {
        sema_error(s, field_span, "E0200",
                   "copy aggregate '%s' cannot contain drop-typed fields "
                   "or payloads",
                   it->name != NULL ? it->name : "?");
        return;
      }
    } else if (it->kind == LANG_ITEM_CONST ||
               it->kind == LANG_ITEM_GLOBAL) {
      if (sema_type_contains_drop(s, it->as.const_decl.type, 0u)) {
        sema_error(s, it->span, "E0200",
                   "globals and constants of drop type are not supported");
        return;
      }
    }
  }
}

static int sema_guard_methods_bad(Sema *s, const LangItem *owner) {
  if (owner == NULL) {
    return 0;
  }
  for (size_t m = 0; m < owner->as.methods.n_methods; m++) {
    const LangItem *mi = owner->as.methods.methods[m];
    if (mi == NULL || mi->kind != LANG_ITEM_FN) {
      continue;
    }
    for (size_t p = 0; p < mi->as.fn.n_params; p++) {
      if (sema_type_contains_guard(mi->as.fn.params[p].type, 0u)) {
        sema_error(s, mi->as.fn.params[p].span, "E0200",
                   "guard types cannot appear in method signatures");
        return 1;
      }
    }
    if (sema_type_contains_guard(mi->as.fn.return_type, 0u)) {
      sema_error(s, mi->as.fn.return_type->span, "E0200",
                 "guard types cannot appear in method signatures");
      return 1;
    }
  }
  return 0;
}

static void sema_validate_guard_usage(Sema *s) {
  if (s == NULL || s->mod == NULL) {
    return;
  }
  for (size_t i = 0; i < s->mod->n_items && !s->failed; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL) {
      continue;
    }
    if (it->kind == LANG_ITEM_FN || it->kind == LANG_ITEM_EXTERN) {
      LangParam *params = it->kind == LANG_ITEM_FN
                              ? it->as.fn.params
                              : it->as.extern_decl.params;
      size_t np = it->kind == LANG_ITEM_FN ? it->as.fn.n_params
                                           : it->as.extern_decl.n_params;
      LangType *ret = it->kind == LANG_ITEM_FN
                          ? it->as.fn.return_type
                          : it->as.extern_decl.return_type;
      for (size_t p = 0; p < np; p++) {
        if (sema_type_contains_guard(params[p].type, 0u)) {
          sema_error(s, params[p].span, "E0200",
                     "guard types cannot appear in function signatures; "
                     "guards are local-only linear values");
          return;
        }
      }
      if (sema_type_contains_guard(ret, 0u)) {
        sema_error(s, ret->span, "E0200",
                   "guard types cannot appear in function signatures; "
                   "guards are local-only linear values");
        return;
      }
    } else if (it->kind == LANG_ITEM_STRUCT) {
      for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
        if (sema_type_contains_guard(it->as.struct_decl.fields[f].type,
                                     0u)) {
          sema_error(s, it->as.struct_decl.fields[f].span, "E0200",
                     "guard types cannot be stored in struct fields");
          return;
        }
      }
    } else if (it->kind == LANG_ITEM_ENUM) {
      for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
        LangVariant *var = &it->as.enum_decl.variants[v];
        for (size_t p = 0; p < var->n_payload; p++) {
          if (sema_type_contains_guard(var->payload[p], 0u)) {
            sema_error(s, var->span, "E0200",
                       "guard types cannot be stored in enum payloads");
            return;
          }
        }
      }
    } else if (it->kind == LANG_ITEM_TYPE) {
      if (sema_type_contains_guard(it->as.type_decl.type, 0u)) {
        sema_error(s, it->span, "E0200",
                   "guard types cannot be aliased as named types");
        return;
      }
    } else if (it->kind == LANG_ITEM_CONST ||
               it->kind == LANG_ITEM_GLOBAL) {
      if (sema_type_contains_guard(it->as.const_decl.type, 0u)) {
        sema_error(s, it->span, "E0200",
                   "globals and constants cannot have guard type");
        return;
      }
    } else if (it->kind == LANG_ITEM_TRAIT || it->kind == LANG_ITEM_IMPL) {
      if (sema_guard_methods_bad(s, it)) {
        return;
      }
    }
  }
}

static int sema_resolve_service_signature(Sema *s, LangItem *it) {
  if (it == NULL || it->kind != LANG_ITEM_SERVICE) {
    return 1;
  }
  for (size_t m = 0; m < it->as.service_decl.n_methods; m++) {
    LangItem *mi = it->as.service_decl.methods[m];
    if (mi == NULL || mi->kind != LANG_ITEM_FN) {
      continue;
    }
    for (size_t prev = 0; prev < m; prev++) {
      LangItem *pi = it->as.service_decl.methods[prev];
      if (pi != NULL && pi->kind == LANG_ITEM_FN && pi->name != NULL &&
          mi->name != NULL && strcmp(pi->name, mi->name) == 0) {
        sema_error(s, mi->name_span, "E0100",
                   "duplicate operation '%s' in service '%s'", mi->name,
                   it->name != NULL ? it->name : "?");
        return 0;
      }
    }
    if (mi->n_generics > 0) {
      sema_error(s, mi->name_span, "E0200",
                 "service operation '%s' cannot be generic",
                 mi->name != NULL ? mi->name : "?");
      return 0;
    }
    if (mi->as.fn.n_needs > 0 || mi->as.fn.n_provides > 0) {
      sema_error(s, mi->name_span, "E0200",
                 "service operation '%s' cannot declare effects",
                 mi->name != NULL ? mi->name : "?");
      return 0;
    }
    if (!resolve_fn_signature(s, mi)) {
      return 0;
    }
  }
  return 1;
}

static int sema_resolve_provider_signature(Sema *s, LangItem *it) {
  if (it == NULL || it->kind != LANG_ITEM_PROVIDER) {
    return 1;
  }
  for (size_t m = 0; m < it->as.provider_decl.n_methods; m++) {
    LangItem *mi = it->as.provider_decl.methods[m];
    if (mi == NULL || mi->kind != LANG_ITEM_FN) {
      continue;
    }
    for (size_t prev = 0; prev < m; prev++) {
      LangItem *pi = it->as.provider_decl.methods[prev];
      if (pi != NULL && pi->kind == LANG_ITEM_FN && pi->name != NULL &&
          mi->name != NULL && strcmp(pi->name, mi->name) == 0) {
        sema_error(s, mi->name_span, "E0100",
                   "duplicate operation '%s' in provider '%s'", mi->name,
                   it->name != NULL ? it->name : "?");
        return 0;
      }
    }
    if (mi->n_generics > 0) {
      sema_error(s, mi->name_span, "E0373",
                 "provider operation '%s' cannot be generic",
                 mi->name != NULL ? mi->name : "?");
      return 0;
    }
    if (mi->as.fn.n_needs > 0 || mi->as.fn.n_provides > 0) {
      sema_error(s, mi->name_span, "E0373",
                 "provider operation '%s' cannot declare effects",
                 mi->name != NULL ? mi->name : "?");
      return 0;
    }
    if (!resolve_fn_signature(s, mi)) {
      return 0;
    }
  }
  return 1;
}

static int sema_fn_signatures_equal(const LangItem *svc_m,
                                    const LangItem *prov_m) {
  if (svc_m == NULL || prov_m == NULL) {
    return 0;
  }
  if (svc_m->as.fn.n_params != prov_m->as.fn.n_params) {
    return 0;
  }
  for (size_t p = 0; p < svc_m->as.fn.n_params; p++) {
    const LangParam *a = &svc_m->as.fn.params[p];
    const LangParam *b = &prov_m->as.fn.params[p];
    if (a->is_mut != b->is_mut || a->is_move != b->is_move) {
      return 0;
    }
    if (a->type == NULL || b->type == NULL ||
        !sema_type_equal(a->type, b->type)) {
      return 0;
    }
  }
  if ((svc_m->as.fn.return_type == NULL) !=
      (prov_m->as.fn.return_type == NULL)) {
    return 0;
  }
  if (svc_m->as.fn.return_type != NULL &&
      !sema_type_equal(svc_m->as.fn.return_type,
                       prov_m->as.fn.return_type)) {
    return 0;
  }
  return 1;
}

static int sema_validate_provider(Sema *s, LangItem *it,
                                  LangItem **out_service) {
  if (out_service != NULL) {
    *out_service = NULL;
  }
  LangItem *svc = sema_resolve_service_path(s, &it->as.provider_decl.service);
  if (svc == NULL) {
    char pb[160];
    sema_format_path_buf(&it->as.provider_decl.service, pb, sizeof(pb));
    if (it->as.provider_decl.service.count == 1u &&
        it->as.provider_decl.service.parts != NULL &&
        it->as.provider_decl.service.parts[0] != NULL) {
      for (size_t i = 0; i < s->mod->n_items; i++) {
        LangItem *other = s->mod->items[i];
        if (other != NULL && other->name != NULL &&
            strcmp(other->name, it->as.provider_decl.service.parts[0]) == 0 &&
            other->kind != LANG_ITEM_SERVICE) {
          sema_error(s, it->as.provider_decl.service_span, "E0373",
                     "provider '%s' target '%s' is not a service",
                     it->name != NULL ? it->name : "?", pb);
          return 0;
        }
      }
    }
    sema_error(s, it->as.provider_decl.service_span, "E0100",
               "undefined service '%s'", pb);
    return 0;
  }
  if (out_service != NULL) {
    *out_service = svc;
  }
  for (size_t m = 0; m < svc->as.service_decl.n_methods; m++) {
    LangItem *sm = svc->as.service_decl.methods[m];
    if (sm == NULL || sm->kind != LANG_ITEM_FN || sm->name == NULL) {
      continue;
    }
    LangItem *pm = NULL;
    for (size_t k = 0; k < it->as.provider_decl.n_methods; k++) {
      LangItem *cand = it->as.provider_decl.methods[k];
      if (cand != NULL && cand->kind == LANG_ITEM_FN && cand->name != NULL &&
          strcmp(cand->name, sm->name) == 0) {
        pm = cand;
        break;
      }
    }
    if (pm == NULL) {
      sema_error(s, it->span, "E0373",
                 "provider '%s' is missing operation '%s' of service '%s'",
                 it->name != NULL ? it->name : "?", sm->name,
                 svc->name != NULL ? svc->name : "?");
      return 0;
    }
    if (!sema_fn_signatures_equal(sm, pm)) {
      sema_error(s, pm->name_span, "E0373",
                 "provider operation '%s' of '%s' does not match service "
                 "'%s' signature",
                 pm->name != NULL ? pm->name : "?",
                 it->name != NULL ? it->name : "?",
                 svc->name != NULL ? svc->name : "?");
      return 0;
    }
  }
  for (size_t k = 0; k < it->as.provider_decl.n_methods; k++) {
    LangItem *pm = it->as.provider_decl.methods[k];
    if (pm == NULL || pm->kind != LANG_ITEM_FN || pm->name == NULL) {
      continue;
    }
    int known = 0;
    for (size_t m = 0; m < svc->as.service_decl.n_methods; m++) {
      LangItem *sm = svc->as.service_decl.methods[m];
      if (sm != NULL && sm->kind == LANG_ITEM_FN && sm->name != NULL &&
          strcmp(sm->name, pm->name) == 0) {
        known = 1;
        break;
      }
    }
    if (!known) {
      sema_error(s, pm->name_span, "E0373",
                 "provider '%s' has extra operation '%s' not declared by "
                 "service '%s'",
                 it->name != NULL ? it->name : "?", pm->name,
                 svc->name != NULL ? svc->name : "?");
      return 0;
    }
  }
  return 1;
}

static int sema_validate_effect_clauses(Sema *s, const LangNamePath *needs,
                                        size_t n_needs,
                                        const LangEffectProvide *provides,
                                        size_t n_provides) {
  for (size_t i = 0; i < n_needs; i++) {
    if (sema_resolve_service_path(s, &needs[i]) == NULL) {
      char eb[160];
      sema_format_path_buf(&needs[i], eb, sizeof(eb));
      sema_error(s, needs[i].span, "E0100", "undefined service '%s'", eb);
      return 0;
    }
  }
  for (size_t i = 0; i < n_provides; i++) {
    const LangEffectProvide *pv = &provides[i];
    LangItem *svc = sema_resolve_service_path(s, &pv->service);
    if (svc == NULL) {
      char eb[160];
      sema_format_path_buf(&pv->service, eb, sizeof(eb));
      sema_error(s, pv->service.span, "E0100", "undefined service '%s'", eb);
      return 0;
    }
    for (size_t prev = 0; prev < i; prev++) {
      if (sema_path_effect_equal(&provides[prev].service, &pv->service)) {
        char eb[160];
        sema_format_path_buf(&pv->service, eb, sizeof(eb));
        sema_error(s, pv->span, "E0373",
                   "duplicate provider binding for service '%s'", eb);
        return 0;
      }
    }
    if (!pv->has_provider) {
      continue;
    }
    LangItem *prov = sema_resolve_provider_path(s, &pv->provider);
    if (prov == NULL) {
      char pb[160];
      sema_format_path_buf(&pv->provider, pb, sizeof(pb));
      sema_error(s, pv->provider.span, "E0100", "undefined provider '%s'",
                 pb);
      return 0;
    }
    LangItem *prov_svc =
        sema_resolve_service_path(s, &prov->as.provider_decl.service);
    if (prov_svc != svc) {
      sema_error(s, pv->span, "E0373",
                 "provider '%s' does not implement service '%s'",
                 prov->name != NULL ? prov->name : "?",
                 svc->name != NULL ? svc->name : "?");
      return 0;
    }
  }
  return 1;
}

static int sema_validate_effects(Sema *s) {
  for (size_t i = 0; i < s->mod->n_items && !s->failed; i++) {
    LangItem *it = s->mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_PROVIDER) {
      s->cur_path = it->src_path;
      (void)sema_validate_provider(s, it, NULL);
    }
  }
  for (size_t i = 0; i < s->mod->n_items && !s->failed; i++) {
    LangItem *it = s->mod->items[i];
    if (it == NULL) {
      continue;
    }
    s->cur_path = it->src_path;
    if (it->kind == LANG_ITEM_FN) {
      (void)sema_validate_effect_clauses(s, it->as.fn.needs,
                                         it->as.fn.n_needs,
                                         it->as.fn.provides,
                                         it->as.fn.n_provides);
    } else if (it->kind == LANG_ITEM_TEST) {
      (void)sema_validate_effect_clauses(s, it->as.test_decl.needs,
                                         it->as.test_decl.n_needs,
                                         it->as.test_decl.provides,
                                         it->as.test_decl.n_provides);
    } else if (it->kind == LANG_ITEM_IMPL || it->kind == LANG_ITEM_TRAIT) {
      for (size_t m = 0; m < it->as.methods.n_methods && !s->failed; m++) {
        LangItem *mi = it->as.methods.methods[m];
        if (mi != NULL && mi->kind == LANG_ITEM_FN) {
          (void)sema_validate_effect_clauses(s, mi->as.fn.needs,
                                             mi->as.fn.n_needs,
                                             mi->as.fn.provides,
                                             mi->as.fn.n_provides);
        }
      }
    }
  }
  return !s->failed;
}

static int sema_check_once(LangModule *module, LangDiag *diag) {
  if (module == NULL) {
    return 0;
  }
  LangDiag local_diag;
  LangDiag *d = diag != NULL ? diag : &local_diag;
  lang_diag_init(d);
  Sema s;
  memset(&s, 0, sizeof(s));
  s.mod = module;
  s.diag = d;
  s.arena = &module->arena;
  for (int i = 0; i < (int)LANG_TYPE_NAMED; i++) {
    s.prims[i] = NULL;
  }
  if (lang_module_prepare_tuples(module) != 0) {
    sema_error(&s, (LangSpan){.line = 1, .column = 1, .end_line = 1,
                              .end_column = 2},
               "E0000", "out of memory preparing tuple types");
    free(s.syms);
    return 1;
  }

  /* Pass 1: register top-level names (forward references allowed). */
  for (size_t i = 0; i < module->n_items; i++) {
    LangItem *it = module->items[i];
    s.cur_path = it->src_path;
    const char *nm = it->name != NULL ? it->name : "";
    if (lang_tuple_template_arity(nm) > 0 && it->span.line != 0) {
      sema_error(&s, it->name_span, "E0100",
                 "identifier '%s' starts the reserved compiler tuple prefix",
                 nm);
      break;
    }
    SemaSymKind kind;
    switch (it->kind) {
      case LANG_ITEM_FN:
      case LANG_ITEM_EXTERN:
        kind = SYM_FN;
        break;
      case LANG_ITEM_STRUCT:
        kind = SYM_STRUCT;
        break;
      case LANG_ITEM_ENUM:
        kind = SYM_ENUM;
        break;
      case LANG_ITEM_TRAIT:
        kind = SYM_TRAIT;
        break;
      case LANG_ITEM_TYPE:
        kind = SYM_TYPE_ALIAS;
        break;
      case LANG_ITEM_CONST:
        kind = SYM_CONST;
        break;
      case LANG_ITEM_GLOBAL:
        kind = SYM_GLOBAL;
        break;
      case LANG_ITEM_SERVICE:
        kind = SYM_SERVICE;
        break;
      case LANG_ITEM_PROVIDER:
        kind = SYM_PROVIDER;
        break;
      default:
        continue;
    }
    if (it->name == NULL) {
      continue;
    }
    if (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
        it->kind == LANG_ITEM_TYPE) {
      LangTypeKind bk;
      if (lang_builtin_type_kind(it->name, &bk)) {
        sema_error(&s, it->name_span, "E0100",
                   "cannot redefine built-in type '%s'", it->name);
        break;
      }
    }
    if (!sema_push_symbol(&s, nm, kind, it->name_span, it, NULL)) {
      break;
    }
  }
  if (!s.failed) {
    register_prelude_builtins(&s);
  }
  if (!s.failed) {
    sema_check_pub_interface(&s);
  }
  if (!s.failed) {
    /* Duplicate fields and enum variants. */
    for (size_t i = 0; i < module->n_items && !s.failed; i++) {
      LangItem *it = module->items[i];
      s.cur_path = it->src_path;
      if (it->kind == LANG_ITEM_STRUCT) {
        for (size_t f = 0; f < it->as.struct_decl.n_fields && !s.failed;
             f++) {
          for (size_t g = 0; g < f; g++) {
            if (strcmp(it->as.struct_decl.fields[f].name,
                       it->as.struct_decl.fields[g].name) == 0) {
              sema_error(&s, it->as.struct_decl.fields[f].span, "E0100",
                         "duplicate field '%s' in struct '%s'",
                         it->as.struct_decl.fields[f].name, it->name);
              break;
            }
          }
        }
      } else if (it->kind == LANG_ITEM_ENUM) {
        for (size_t v = 0; v < it->as.enum_decl.n_variants && !s.failed;
             v++) {
          for (size_t w = 0; w < v; w++) {
            if (strcmp(it->as.enum_decl.variants[v].name,
                       it->as.enum_decl.variants[w].name) == 0) {
              sema_error(&s, it->as.enum_decl.variants[v].span, "E0100",
                         "duplicate variant '%s' in enum '%s'",
                         it->as.enum_decl.variants[v].name, it->name);
              break;
            }
          }
        }
      } else if (it->kind == LANG_ITEM_TEST) {
        const char *tname = it->as.test_decl.test_name;
        for (size_t j = 0; j < i && !s.failed; j++) {
          LangItem *prev = module->items[j];
          if (prev == NULL || prev->kind != LANG_ITEM_TEST) {
            continue;
          }
          const char *pname = prev->as.test_decl.test_name;
          if (tname == NULL || pname == NULL || strcmp(tname, pname) != 0) {
            continue;
          }
          int same_module =
              (prev->src_path == NULL && it->src_path == NULL) ||
              (prev->src_path != NULL && it->src_path != NULL &&
               strcmp(prev->src_path, it->src_path) == 0);
          if (same_module) {
            sema_error(&s, it->name_span, "E0100",
                       "duplicate test name '%s'", tname);
            break;
          }
        }
      }
    }
  }

  /* Pass 2: resolve declaration signatures and aliases. */
  for (size_t i = 0; i < module->n_items && !s.failed; i++) {
    LangItem *it = module->items[i];
    s.cur_path = it->src_path;
    switch (it->kind) {
      case LANG_ITEM_FN:
      case LANG_ITEM_EXTERN:
        (void)resolve_fn_signature(&s, it);
        break;
      case LANG_ITEM_STRUCT:
        (void)resolve_struct_signature(&s, it);
        break;
      case LANG_ITEM_ENUM:
        (void)resolve_enum_signature(&s, it);
        break;
      case LANG_ITEM_TYPE: {
        SemaSymbol *sym = find_type_symbol(&s, it->name);
        if (sym != NULL && sym->kind == SYM_TYPE_ALIAS) {
          (void)sema_resolve_alias_symbol(&s, sym);
        }
        break;
      }
      case LANG_ITEM_TRAIT:
        (void)sema_resolve_trait_signature(&s, it);
        break;
      case LANG_ITEM_IMPL:
        (void)sema_resolve_impl_signature(&s, it);
        break;
      case LANG_ITEM_SERVICE:
        (void)sema_resolve_service_signature(&s, it);
        break;
      case LANG_ITEM_PROVIDER:
        (void)sema_resolve_provider_signature(&s, it);
        break;
      case LANG_ITEM_DROP: {
        LangType *dt = sema_resolve_type(&s, it->as.drop_decl.type);
        if (dt == NULL) {
          break;
        }
        it->as.drop_decl.type = dt;
        if (dt->kind != LANG_TYPE_NAMED) {
          char db[128];
          lang_type_format(dt, db, sizeof(db));
          sema_error(&s, it->span, "E0200",
                     "drop target '%s' must be a struct or enum type", db);
          break;
        }
        const char *tname = dt->path.count > 0 ? dt->path.parts[dt->path.count - 1u] : NULL;
        SemaSymbol *tsym = tname != NULL ? find_type_symbol(&s, tname) : NULL;
        if (tsym == NULL ||
            (tsym->kind != SYM_STRUCT && tsym->kind != SYM_ENUM)) {
          sema_error(&s, it->span, "E0200",
                     "drop target must be a struct or enum type");
          break;
        }
        if (tsym->item != NULL && tsym->item->is_copy) {
          sema_error(&s, it->span, "E0200",
                     "cannot declare drop for copy type '%s'", tname);
          break;
        }
        if (dt->n_generic_args == 0 &&
            tsym->item != NULL && tsym->item->n_generics > 0) {
          sema_error(&s, it->span, "E0200",
                     "drop declaration requires concrete generic arguments "
                     "for type '%s'", tname);
          break;
        }
        for (size_t j = 0; j < i; j++) {
          LangItem *prev = s.mod->items[j];
          if (prev != NULL && prev->kind == LANG_ITEM_DROP &&
              prev->as.drop_decl.type != NULL &&
              sema_type_equal(prev->as.drop_decl.type, dt)) {
            sema_error(&s, it->span, "E0100",
                       "duplicate drop declaration for '%s'", tname);
            break;
          }
        }
        break;
      }
      case LANG_ITEM_CONST:
      case LANG_ITEM_GLOBAL: {
        LangType *ty = sema_resolve_type(&s, it->as.const_decl.type);
        if (ty == NULL) {
          break;
        }
        it->as.const_decl.type = ty;
        SemaSymbol *sym = find_value_symbol(&s, it->name);
        if (sym != NULL) {
          sym->type = ty;
        }
        break;
      }
      default:
        break;
    }
  }

  if (!s.failed) {
    (void)sema_validate_effects(&s);
  }
  if (!s.failed) {
    (void)sema_validate_derives(&s);
  }
  if (!s.failed) {
    sema_validate_drop_usage(&s);
  }
  if (!s.failed) {
    sema_validate_guard_usage(&s);
  }
  if (!s.failed) {
    sema_check_recursive_aggregates(&s);
  }

  /* Pass 2b: normalize impl receivers, validate trait impls and coherence. */
  for (size_t i = 0; i < module->n_items && !s.failed; i++) {
    LangItem *it = module->items[i];
    if (it != NULL && it->kind == LANG_ITEM_IMPL) {
      s.cur_path = it->src_path;
      (void)sema_attach_default_methods(&s, it);
      (void)sema_normalize_impl_methods(&s, it);
    }
  }
  if (!s.failed) {
    (void)sema_validate_impls(&s);
  }

  /* Pass 3: check initializers and bodies. */
  for (size_t i = 0; i < module->n_items && !s.failed; i++) {
    LangItem *it = module->items[i];
    s.cur_path = it->src_path;
    switch (it->kind) {
      case LANG_ITEM_FN: {
        if (it->as.fn.body != NULL) {
          (void)check_fn_body(&s, it, it->as.fn.params, it->as.fn.n_params,
                              it->as.fn.body, it->as.fn.return_type);
        }
        break;
      }
      case LANG_ITEM_CONST:
      case LANG_ITEM_GLOBAL: {
        SemaSymbol *sym = find_value_symbol(&s, it->name);
        LangType *ty = sym != NULL ? sym->type : NULL;
        LangType *vt = check_expr(&s, it->as.const_decl.init, ty);
        if (vt != NULL && ty != NULL) {
          (void)sema_check_expected(&s, ty, vt,
                                    it->as.const_decl.init->span,
                                    "initializer type mismatch");
        }
        break;
      }
      case LANG_ITEM_DROP: {
        LangType *dt = it->as.drop_decl.type;
        if (dt != NULL && it->as.drop_decl.body != NULL) {
          s.cur_fn = NULL;
          s.cur_return = sema_prim(&s, LANG_TYPE_VOID);
          s.loop_depth = 0;
          s.n_loop_labels = 0;
          s.defer_depth = 0;
          s.drop_depth++;
          LangType *saved_drop_type = s.cur_drop_type;
          s.cur_drop_type = dt;
          sema_enter_scope(&s);
          (void)sema_push_symbol(&s, "self", SYM_VAR, it->span, NULL, dt);
          (void)check_block(&s, it->as.drop_decl.body, 0);
          sema_leave_scope(&s);
          s.cur_drop_type = saved_drop_type;
          s.drop_depth--;
          s.cur_fn = NULL;
          s.cur_return = NULL;
        }
        break;
      }
      case LANG_ITEM_IMPL: {
        sema_enter_scope(&s);
        s.cur_impl = it;
        int impl_ok = resolve_generic_scope(&s, it);
        for (size_t a = 0; impl_ok && a < it->as.methods.n_assoc; a++) {
          LangAssocType *at = &it->as.methods.assoc[a];
          if (at->name != NULL) {
            impl_ok = sema_push_symbol(&s, at->name, SYM_ASSOC_TYPE,
                                       at->span, it, at->type);
          }
        }
        for (size_t m = 0; impl_ok && m < it->as.methods.n_methods; m++) {
          LangItem *mi = it->as.methods.methods[m];
          if (mi != NULL && mi->kind == LANG_ITEM_FN &&
              mi->as.fn.body != NULL) {
            (void)check_fn_body(&s, mi, mi->as.fn.params, mi->as.fn.n_params,
                                mi->as.fn.body, mi->as.fn.return_type);
          }
        }
        s.cur_impl = NULL;
        sema_leave_scope(&s);
        break;
      }
      case LANG_ITEM_TEST: {
        if (it->as.test_decl.body != NULL) {
          LangType *test_ret = it->as.test_decl.return_type;
          if (test_ret != NULL) {
            test_ret = sema_resolve_type(&s, test_ret);
            if (test_ret == NULL) {
              break;
            }
            it->as.test_decl.return_type = test_ret;
            if (test_ret->kind != LANG_TYPE_VOID &&
                test_ret->kind != LANG_TYPE_BOOL) {
              char tb[128];
              lang_type_format(test_ret, tb, sizeof(tb));
              sema_error(&s, it->span, "E0200",
                         "test return type must be void or bool, found %s",
                         tb);
              break;
            }
          }
          s.cur_fn = it;
          s.cur_return = test_ret != NULL
                             ? test_ret
                             : sema_prim(&s, LANG_TYPE_VOID);
          s.cur_needs = it->as.test_decl.needs;
          s.n_cur_needs = it->as.test_decl.n_needs;
          s.cur_provides = it->as.test_decl.provides;
          s.n_cur_provides = it->as.test_decl.n_provides;
          s.loop_depth = 0;
          s.n_loop_labels = 0;
          s.defer_depth = 0;
          sema_enter_scope(&s);
          int ok = 1;
          for (size_t p = 0; p < it->as.test_decl.n_params && ok; p++) {
            LangType *pt = sema_resolve_type(
                &s, it->as.test_decl.params[p].type);
            if (pt == NULL) {
              ok = 0;
              break;
            }
            it->as.test_decl.params[p].type = pt;
            ok = sema_push_symbol(&s, it->as.test_decl.params[p].name,
                                  SYM_VAR, it->as.test_decl.params[p].span,
                                  NULL, pt);
          }
          if (ok) {
            ok = check_block(&s, it->as.test_decl.body, 0);
          }
          sema_leave_scope(&s);
          s.cur_fn = NULL;
          s.cur_return = NULL;
          s.cur_needs = NULL;
          s.n_cur_needs = 0;
          s.cur_provides = NULL;
          s.n_cur_provides = 0;
          (void)ok;
        }
        break;
      }
      default:
        break;
    }
  }

  int failed = s.failed;
  free(s.syms);
  return failed ? 1 : 0;
}

int lang_check_module(LangModule *module, LangDiag *diag) {
  if (module == NULL) {
    return 0;
  }
  LangDiag local_diag;
  LangDiag *d = diag != NULL ? diag : &local_diag;
  if (lang_effects_prepare(module, d) != 0) {
    return 1;
  }
  if (sema_link_interp_helpers(module, d) != 0) {
    return 1;
  }
  int rc = sema_check_once(module, d);
  if (rc != 0) {
    return rc;
  }
  size_t created = 0;
  if (lang_monomorphize_module(module, 1, &created, d) != 0) {
    return 1;
  }
  if (created > 0) {
    rc = sema_check_once(module, d);
  }
  return rc;
}
