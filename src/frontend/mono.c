#include "marker.h"
#include "mono.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct MonoInst {
  LangItem *tmpl;
  LangItem *inst;
  LangType **args;
  size_t n_args;
  const char *key;
  const char *name;
} MonoInst;

typedef struct DynVariant {
  LangType *type;
  const char *vname;
} DynVariant;

typedef struct DynTrait {
  const char *key;
  const char *trait;
  const char *enum_name;
  LangType **trait_args;
  size_t n_trait_args;
  LangAssocType *assoc_bindings;
  size_t n_assoc_bindings;
  DynVariant *vars;
  size_t n_vars;
  size_t cap_vars;
} DynTrait;

typedef struct DynUpcast {
  size_t src_idx;
  size_t dst_idx;
  const char *fn_name;
} DynUpcast;

typedef struct Mono {
  LangModule *mod;
  LangDiag *diag;
  DynTrait *dyns;
  size_t n_dyns;
  size_t cap_dyns;
  DynUpcast *upcasts;
  size_t n_upcasts;
  size_t cap_upcasts;
  size_t n_orig;
  MonoInst *insts;
  size_t n_insts;
  size_t cap_insts;
  LangItem **new_items;
  size_t n_new;
  size_t cap_new;
  LangType *cur_ret;
  int failed;
  int rewrite_str_ops;
  unsigned type_depth;
  unsigned item_depth;
} Mono;

typedef struct EnvEntry {
  const char *name;
  LangType *type;
} EnvEntry;

typedef struct Env {
  EnvEntry *items;
  size_t n;
  size_t cap;
} Env;

typedef struct StrBuf {
  char *data;
  size_t len;
  size_t cap;
  int oom;
} StrBuf;

static LangExpr *clone_expr(Mono *m, const LangExpr *e, const LangItem *owner,
                            LangType **args, size_t n_args);
static LangBlock *clone_block(Mono *m, const LangBlock *b,
                              const LangItem *owner, LangType **args,
                              size_t n_args);
static LangStmt *clone_stmt(Mono *m, const LangStmt *st, const LangItem *owner,
                            LangType **args, size_t n_args);
static LangPattern *clone_pattern(Mono *m, const LangPattern *p,
                                  const LangItem *owner, LangType **args,
                                  size_t n_args);
static LangType *subst_type(Mono *m, LangType *t,
                            const LangItem *owner, LangType **args,
                            size_t n_args, unsigned depth);
static LangType *map_type(Mono *m, LangType *t);
static int mono_type_keys_equal(const LangType *a, const LangType *b);
static int unify_template_type(Mono *m, const LangType *pat,
                               LangType *actual, const LangItem *owner,
                               LangType **targs, size_t n_targs);
static LangItem *instantiate(Mono *m, LangItem *tmpl, LangType **args,
                             size_t n_args, LangSpan span);
static LangItem *mono_instantiate_impl_method(Mono *m, LangItem *impl,
                                              size_t impl_idx,
                                              LangItem *mi, size_t mi_idx,
                                              LangType **iargs, size_t ni,
                                              LangType **margs, size_t nm);
static void rewrite_expr(Mono *m, Env *env, LangExpr *e,
                         LangType *expected);
static void rewrite_block(Mono *m, Env *env, LangBlock *b);
static void rewrite_item(Mono *m, LangItem *it);
static int type_has_generic_names(Mono *m, LangType *t, LangItem *owner,
                                  unsigned depth);
static const char *dyn_enum_name_for_type(Mono *m, const LangType *dyn_ty);
static DynTrait *dyn_find_by_enum_name(Mono *m, const char *enum_name,
                                       size_t *out_idx);
static const char *dyn_register_variant_idx(Mono *m, size_t dyn_idx,
                                            LangType *concrete, LangSpan span);
static const char *dyn_register_upcast(Mono *m, size_t src_idx, size_t dst_idx);
static int type_is_dyn_enum(const LangType *t);
static void dyn_apply_coerce(Mono *m, Env *env, LangExpr *e, LangType *target);
static void dyn_finish(Mono *m);

static void *m_alloc(Mono *m, size_t size) {
  void *p = lang_arena_alloc(&m->mod->arena, size);
  if (p == NULL) {
    m->failed = 1;
  }
  return p;
}

static char *m_strdup(Mono *m, const char *s) {
  if (s == NULL) {
    return NULL;
  }
  char *p = lang_arena_strndup(&m->mod->arena, s, strlen(s));
  if (p == NULL) {
    m->failed = 1;
  }
  return p;
}

static void m_error(Mono *m, LangSpan span, const char *code,
                    const char *fmt, ...) {
  if (m->failed || (m->diag != NULL && m->diag->has_error)) {
    return;
  }
  char buf[LANG_DIAG_MAX_MESSAGE];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) {
    buf[0] = '\0';
  }
  const char *file = m->mod->path != NULL ? m->mod->path : "<input>";
  if (m->diag != NULL) {
    (void)lang_diag_set(m->diag, code, file, span, "%s", buf);
  }
  m->failed = 1;
}

/* ---- string buffer ---------------------------------------------------- */

static void sb_reserve(StrBuf *sb, size_t extra) {
  if (sb->oom) {
    return;
  }
  if (sb->len + extra + 1u <= sb->cap) {
    return;
  }
  size_t cap = sb->cap == 0 ? 64u : sb->cap;
  while (cap < sb->len + extra + 1u) {
    if (cap > SIZE_MAX / 2u) {
      sb->oom = 1;
      return;
    }
    cap *= 2u;
  }
  char *nd = (char *)realloc(sb->data, cap);
  if (nd == NULL) {
    sb->oom = 1;
    return;
  }
  sb->data = nd;
  sb->cap = cap;
}

static void sb_puts(StrBuf *sb, const char *s) {
  if (s == NULL) {
    s = "?";
  }
  size_t n = strlen(s);
  sb_reserve(sb, n);
  if (sb->oom) {
    return;
  }
  memcpy(sb->data + sb->len, s, n);
  sb->len += n;
  sb->data[sb->len] = '\0';
}

static void sb_putc(StrBuf *sb, char c) {
  sb_reserve(sb, 1u);
  if (sb->oom) {
    return;
  }
  sb->data[sb->len++] = c;
  sb->data[sb->len] = '\0';
}

static void sb_printf(StrBuf *sb, const char *fmt, ...) {
  char tmp[128];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n > 0) {
    sb_puts(sb, tmp);
  }
}

static void sb_free(StrBuf *sb) {
  free(sb->data);
  sb->data = NULL;
  sb->len = 0;
  sb->cap = 0;
  sb->oom = 0;
}

static const char *prim_kind_name(LangTypeKind k) {
  switch (k) {
    case LANG_TYPE_VOID:
      return "void";
    case LANG_TYPE_BOOL:
      return "bool";
    case LANG_TYPE_I8:
      return "i8";
    case LANG_TYPE_I16:
      return "i16";
    case LANG_TYPE_I32:
      return "i32";
    case LANG_TYPE_I64:
      return "i64";
    case LANG_TYPE_U8:
      return "u8";
    case LANG_TYPE_U16:
      return "u16";
    case LANG_TYPE_U32:
      return "u32";
    case LANG_TYPE_U64:
      return "u64";
    case LANG_TYPE_ISIZE:
      return "isize";
    case LANG_TYPE_USIZE:
      return "usize";
    case LANG_TYPE_F32:
      return "f32";
    case LANG_TYPE_F64:
      return "f64";
    case LANG_TYPE_STR:
      return "str";
    default:
      return "?";
  }
}

static void type_key_into(StrBuf *sb, const LangType *t) {
  if (t == NULL) {
    sb_puts(sb, "_");
    return;
  }
  if (t->is_view) {
    sb_puts(sb, t->view_mut ? "vmut_" : "view_");
  }
  switch (t->kind) {
    case LANG_TYPE_VOID:
      sb_puts(sb, "void");
      return;
    case LANG_TYPE_BOOL:
      sb_puts(sb, "bool");
      return;
    case LANG_TYPE_I8:
      sb_puts(sb, "i8");
      return;
    case LANG_TYPE_I16:
      sb_puts(sb, "i16");
      return;
    case LANG_TYPE_I32:
      sb_puts(sb, "i32");
      return;
    case LANG_TYPE_I64:
      sb_puts(sb, "i64");
      return;
    case LANG_TYPE_U8:
      sb_puts(sb, "u8");
      return;
    case LANG_TYPE_U16:
      sb_puts(sb, "u16");
      return;
    case LANG_TYPE_U32:
      sb_puts(sb, "u32");
      return;
    case LANG_TYPE_U64:
      sb_puts(sb, "u64");
      return;
    case LANG_TYPE_ISIZE:
      sb_puts(sb, "isize");
      return;
    case LANG_TYPE_USIZE:
      sb_puts(sb, "usize");
      return;
    case LANG_TYPE_F32:
      sb_puts(sb, "f32");
      return;
    case LANG_TYPE_F64:
      sb_puts(sb, "f64");
      return;
    case LANG_TYPE_STR:
      sb_puts(sb, "str");
      return;
    case LANG_TYPE_ERROR:
      sb_puts(sb, "error");
      return;
    case LANG_TYPE_ARRAY:
      sb_putc(sb, 'a');
      sb_printf(sb, "%lld", (long long)t->array_len);
      sb_putc(sb, '_');
      type_key_into(sb, t->elem);
      return;
    case LANG_TYPE_FN:
      sb_puts(sb, "fn_");
      for (size_t i = 0; i < t->n_param_types; i++) {
        type_key_into(sb, t->param_types[i]);
        sb_putc(sb, '_');
      }
      sb_puts(sb, "r_");
      type_key_into(sb, t->return_type);
      return;
    case LANG_TYPE_NAMED: {
      if (t->path.count == 1 && t->path.parts != NULL &&
          t->path.parts[0] != NULL && t->n_generic_args == 0) {
        LangTypeKind bk;
        if (lang_builtin_type_kind(t->path.parts[0], &bk)) {
          sb_puts(sb, prim_kind_name(bk));
          return;
        }
      }
      sb_puts(sb, "N");
      for (size_t i = 0; i < t->path.count; i++) {
        if (i > 0) {
          sb_puts(sb, "::");
        }
        sb_puts(sb, t->path.parts != NULL ? t->path.parts[i] : "?");
      }
      if (t->n_generic_args > 0) {
        sb_putc(sb, '<');
        for (size_t i = 0; i < t->n_generic_args; i++) {
          if (i > 0) {
            sb_putc(sb, ',');
          }
          type_key_into(sb, t->generic_args[i]);
        }
        sb_putc(sb, '>');
      }
      return;
    }
  }
}

static char *type_key(const LangType *t) {
  StrBuf sb;
  memset(&sb, 0, sizeof(sb));
  type_key_into(&sb, t);
  if (sb.oom) {
    sb_free(&sb);
    return NULL;
  }
  return sb.data != NULL ? sb.data : (char *)calloc(1, 1);
}

static int mono_builtin_bound_name(const char *name) {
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

static const LangItem *mono_find_trait_decl(const Mono *m, const char *name) {
  if (m == NULL || m->mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_TRAIT && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static int mono_type_implements(Mono *m, const char *trait_name,
                                LangType *arg,
                                LangType **bound_args, size_t n_bound_args) {
  if (m == NULL || m->mod == NULL || trait_name == NULL || arg == NULL) {
    return 0;
  }
  char *want = type_key(arg);
  if (want == NULL) {
    return 0;
  }
  int found = 0;
  for (size_t i = 0; i < m->n_orig && !found; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, trait_name) != 0) {
      continue;
    }
    if (it->n_generics > 0) {
      size_t ni = it->n_generics;
      LangType **iargs = (LangType **)calloc(ni, sizeof(LangType *));
      if (iargs == NULL) {
        continue;
      }
      int match = unify_template_type(m, it->as.methods.for_type, arg, it,
                                      iargs, ni);
      if (match) {
        for (size_t k = 0; k < ni; k++) {
          if (iargs[k] == NULL) {
            match = 0;
            break;
          }
        }
      }
      if (match && it->as.methods.n_trait_args == n_bound_args) {
        for (size_t b = 0; b < n_bound_args && match; b++) {
          LangType *ta = it->as.methods.trait_args[b];
          if (ta != NULL) {
            ta = subst_type(m, ta, it, iargs, ni, 0);
            if (ta == NULL || !mono_type_keys_equal(ta, bound_args[b])) {
              match = 0;
            }
          }
        }
      }
      free(iargs);
      if (match) {
        found = 1;
      }
      continue;
    }
    if (it->as.methods.n_trait_args != n_bound_args) {
      continue;
    }
    char *have = type_key(it->as.methods.for_type);
    if (have != NULL && strcmp(have, want) == 0) {
      int ok = 1;
      for (size_t b = 0; b < n_bound_args && ok; b++) {
        if (it->as.methods.trait_args[b] != NULL &&
            !mono_type_keys_equal(it->as.methods.trait_args[b],
                                  bound_args[b])) {
          ok = 0;
        }
      }
      if (ok) {
        found = 1;
      }
    }
    free(have);
  }
  free(want);
  return found;
}

typedef struct MonoMarkerCtx {
  Mono *m;
  const LangItem *bounds_owner;
} MonoMarkerCtx;

static const char *mono_marker_path_last(const LangNamePath *path) {
  if (path == NULL || path->count == 0 || path->parts == NULL) {
    return NULL;
  }
  return path->parts[path->count - 1u];
}

static int mono_marker_generic_param(void *ctx, LangType *t,
                                     LangMarker marker, int *out) {
  MonoMarkerCtx *mc = (MonoMarkerCtx *)ctx;
  if (mc == NULL || mc->bounds_owner == NULL || t == NULL ||
      t->kind != LANG_TYPE_NAMED || t->path.count != 1 ||
      t->path.parts == NULL || t->path.parts[0] == NULL ||
      t->n_generic_args != 0) {
    return 0;
  }
  const LangItem *owner = mc->bounds_owner;
  for (size_t g = 0; g < owner->n_generics; g++) {
    if (owner->generics[g].name == NULL ||
        strcmp(owner->generics[g].name, t->path.parts[0]) != 0) {
      continue;
    }
    if (out != NULL) {
      *out = 0;
    }
    for (size_t b = 0; b < owner->generics[g].n_bounds; b++) {
      const char *bn =
          mono_marker_path_last(&owner->generics[g].bounds[b].path);
      if (bn != NULL &&
          lang_marker_trait_implies(mc->m->mod, bn, marker, 0)) {
        if (out != NULL) {
          *out = 1;
        }
        break;
      }
    }
    return 1;
  }
  return 0;
}

static int mono_marker_lookup_nominal(void *ctx, LangType *t,
                                      const LangItem **out_item,
                                      LangType ***out_args,
                                      size_t *out_n_args) {
  MonoMarkerCtx *mc = (MonoMarkerCtx *)ctx;
  if (mc == NULL || mc->m == NULL || mc->m->mod == NULL || t == NULL ||
      t->kind != LANG_TYPE_NAMED) {
    return 0;
  }
  Mono *m = mc->m;
  if (t->mono_template != NULL) {
    for (size_t i = 0; i < m->n_orig; i++) {
      LangItem *it = m->mod->items[i];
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
  const char *name = mono_marker_path_last(&t->path);
  if (name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it != NULL && it->name != NULL && strcmp(it->name, name) == 0 &&
        (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
         it->kind == LANG_ITEM_TYPE)) {
      if (out_item != NULL) {
        *out_item = it;
      }
      if (out_args != NULL) {
        *out_args = t->generic_args;
      }
      if (out_n_args != NULL) {
        *out_n_args = t->n_generic_args;
      }
      return 1;
    }
  }
  return 0;
}

static LangType *mono_marker_subst(void *ctx, LangType *t,
                                   const LangItem *item, LangType **args,
                                   size_t n_args) {
  MonoMarkerCtx *mc = (MonoMarkerCtx *)ctx;
  if (mc == NULL || mc->m == NULL || t == NULL || item == NULL) {
    return t;
  }
  return subst_type(mc->m, t, item, args, n_args, 0);
}

static int mono_marker_satisfied_depth(Mono *m, const LangItem *bounds_owner,
                                       LangType *t, LangMarker marker,
                                       unsigned depth);

static int mono_marker_explicit(void *ctx, LangType *t, LangMarker marker,
                                unsigned depth) {
  MonoMarkerCtx *mc = (MonoMarkerCtx *)ctx;
  if (mc == NULL || mc->m == NULL || mc->m->mod == NULL || t == NULL ||
      depth > 48u) {
    return 0;
  }
  Mono *m = mc->m;
  const char *mname = lang_marker_name(marker);
  for (size_t i = 0; i < m->n_orig; i++) {
    const LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, mname) != 0 || it->as.methods.for_type == NULL ||
        !it->as.methods.is_unchecked || it->as.methods.n_trait_args != 0) {
      continue;
    }
    size_t ni = it->n_generics;
    LangType **args = NULL;
    int match = 0;
    if (ni == 0) {
      char *want = type_key(t);
      char *have = type_key(it->as.methods.for_type);
      match = want != NULL && have != NULL && strcmp(want, have) == 0;
      free(want);
      free(have);
    } else {
      args = (LangType **)calloc(ni, sizeof(LangType *));
      if (args == NULL) {
        continue;
      }
      match = unify_template_type(m, it->as.methods.for_type, t, it, args,
                                  ni);
      if (match) {
        for (size_t g = 0; g < ni; g++) {
          if (args[g] == NULL) {
            match = 0;
            break;
          }
        }
      }
    }
    for (size_t g = 0; match && g < ni; g++) {
      for (size_t b = 0; b < it->generics[g].n_bounds && match; b++) {
        const LangBound *bound = &it->generics[g].bounds[b];
        const LangNamePath *bp = &bound->path;
        const char *bn = bp->count > 0 && bp->parts != NULL
                             ? bp->parts[bp->count - 1u]
                             : NULL;
        if (bn == NULL) {
          continue;
        }
        LangMarker bm;
        if (lang_marker_name_kind(bn, &bm)) {
          if (!mono_marker_satisfied_depth(m, it, args[g], bm, depth + 1u)) {
            match = 0;
          }
          continue;
        }
        LangType **bargs = NULL;
        if (bound->n_type_args > 0) {
          bargs = (LangType **)calloc(bound->n_type_args, sizeof(LangType *));
          if (bargs == NULL) {
            match = 0;
            break;
          }
          for (size_t a = 0; a < bound->n_type_args; a++) {
            bargs[a] = subst_type(m, bound->type_args[a], it, args, ni, 0);
            if (bargs[a] == NULL) {
              match = 0;
              break;
            }
          }
        }
        if (match &&
            !mono_type_implements(m, bn, args[g], bargs,
                                  bound->n_type_args)) {
          match = 0;
        }
        free(bargs);
      }
    }
    free(args);
    if (match) {
      return 1;
    }
  }
  return 0;
}

static int mono_marker_satisfied_depth(Mono *m, const LangItem *bounds_owner,
                                       LangType *t, LangMarker marker,
                                       unsigned depth) {
  if (m == NULL || t == NULL || depth > 48u) {
    return 0;
  }
  MonoMarkerCtx mc;
  mc.m = m;
  mc.bounds_owner = bounds_owner;
  LangMarkerCallbacks cb;
  memset(&cb, 0, sizeof(cb));
  cb.ctx = &mc;
  cb.generic_param = mono_marker_generic_param;
  cb.lookup_nominal = mono_marker_lookup_nominal;
  cb.subst = mono_marker_subst;
  cb.explicit_impl = mono_marker_explicit;
  return lang_marker_satisfied(&cb, t, marker);
}

static int mono_marker_satisfied(Mono *m, const LangItem *bounds_owner,
                                 LangType *t, LangMarker marker) {
  return mono_marker_satisfied_depth(m, bounds_owner, t, marker, 0);
}

static int check_generic_bounds(Mono *m, const LangItem *tmpl,
                                LangType **args, size_t n_args,
                                LangSpan span) {
  if (m == NULL || tmpl == NULL) {
    return 1;
  }
  for (size_t g = 0; g < tmpl->n_generics && g < n_args; g++) {
    if (args[g] == NULL) {
      continue;
    }
    for (size_t b = 0; b < tmpl->generics[g].n_bounds; b++) {
      const LangBound *bound = &tmpl->generics[g].bounds[b];
      const LangNamePath *bp = &bound->path;
      const char *tn = bp->count > 0 && bp->parts != NULL
                           ? bp->parts[bp->count - 1u]
                           : NULL;
      if (tn == NULL) {
        m_error(m, span, "E0100", "invalid trait bound");
        return 0;
      }
      const LangItem *trait = mono_find_trait_decl(m, tn);
      if (trait == NULL) {
        LangMarker bound_marker;
        if (lang_marker_name_kind(tn, &bound_marker)) {
          if (!mono_marker_satisfied(m, NULL, args[g], bound_marker)) {
            char tb[128];
            lang_type_format(args[g], tb, sizeof(tb));
            m_error(m, span, "E0200",
                    "type '%s' does not satisfy trait bound '%s' for "
                    "generic parameter '%s'",
                    tb, tn,
                    tmpl->generics[g].name != NULL
                        ? tmpl->generics[g].name
                        : "?");
            return 0;
          }
          continue;
        }
        if (mono_builtin_bound_name(tn)) {
          continue;
        }
        m_error(m, span, "E0100",
                "undefined trait '%s' in generic bound", tn);
        return 0;
      }
      if (!mono_type_implements(m, tn, args[g],
                                (LangType **)bound->type_args,
                                bound->n_type_args)) {
        char *tk = type_key(args[g]);
        m_error(m, span, "E0200",
                "type '%s' does not satisfy trait bound '%s' for generic "
                "parameter '%s'",
                tk != NULL ? tk : "?",
                tn, tmpl->generics[g].name != NULL
                        ? tmpl->generics[g].name
                        : "?");
        free(tk);
        return 0;
      }
    }
  }
  return 1;
}

static int mono_check_impl_marker(Mono *m, LangItem *it,
                                  LangMarker marker) {
  if (it == NULL || it->as.methods.for_type == NULL) {
    return 0;
  }
  if (!mono_marker_satisfied(m, it, it->as.methods.for_type, marker)) {
    char tb[128];
    lang_type_format(it->as.methods.for_type, tb, sizeof(tb));
    m_error(m, it->span, "E0200",
            "impl of trait '%s' requires type '%s' to satisfy %s",
            it->name != NULL ? it->name : "?", tb,
            lang_marker_name(marker));
    return 0;
  }
  return 1;
}

static int mono_validate_marker_impls(Mono *m) {
  if (m == NULL || m->mod == NULL) {
    return 1;
  }
  for (size_t i = 0; i < m->n_orig && !m->failed; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL) {
      continue;
    }
    LangMarker marker;
    if (lang_marker_name_kind(it->name, &marker)) {
      if (it->as.methods.n_trait_args != 0) {
        m_error(m, it->span, "E0201",
                "trait '%s' expects 0 type argument(s), got %zu",
                lang_marker_name(marker), it->as.methods.n_trait_args);
        return 0;
      }
      if (it->as.methods.n_methods != 0 || it->as.methods.n_assoc != 0) {
        m_error(m, it->span, "E0200",
                "marker trait '%s' cannot declare methods or associated "
                "types", lang_marker_name(marker));
        return 0;
      }
      if (!it->as.methods.is_unchecked &&
          !mono_check_impl_marker(m, it, marker)) {
        return 0;
      }
      continue;
    }
    const LangItem *trait = mono_find_trait_decl(m, it->name);
    if (trait == NULL) {
      continue;
    }
    for (size_t sb = 0; sb < trait->n_supertraits && !m->failed; sb++) {
      const char *sn = mono_marker_path_last(&trait->supertraits[sb].path);
      LangMarker super_marker;
      if (sn != NULL && lang_marker_name_kind(sn, &super_marker)) {
        if (!it->as.methods.is_unchecked &&
            !mono_check_impl_marker(m, it, super_marker)) {
          return 0;
        }
      }
    }
  }
  return m->failed ? 0 : 1;
}

/* ---- module item lookup ------------------------------------------------ */

static const LangItem *find_orig_item(const Mono *m, LangItemKind kind,
                                      const char *name) {
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it != NULL && it->kind == kind && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static LangItem *find_orig_item_mut(const Mono *m, LangItemKind kind,
                                    const char *name) {
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it != NULL && it->kind == kind && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static const LangItem *find_enum_named(const Mono *m, const char *name) {
  const LangItem *it = find_orig_item(m, LANG_ITEM_ENUM, name);
  return it;
}

static const LangItem *find_struct_named(const Mono *m, const char *name) {
  const LangItem *it = find_orig_item(m, LANG_ITEM_STRUCT, name);
  return it;
}

static const LangItem *find_fn_named(const Mono *m, const char *name) {
  return find_orig_item(m, LANG_ITEM_FN, name);
}

static MonoInst *find_inst_by_tmpl(Mono *m, const LangItem *tmpl,
                                   const char *key) {
  for (size_t i = 0; i < m->n_insts; i++) {
    MonoInst *mi = &m->insts[i];
    if (mi->tmpl == tmpl && mi->key != NULL && strcmp(mi->key, key) == 0) {
      return mi;
    }
  }
  return NULL;
}

static MonoInst *find_inst_by_name(Mono *m, const char *name) {
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_insts; i++) {
    if (m->insts[i].name != NULL && strcmp(m->insts[i].name, name) == 0) {
      return &m->insts[i];
    }
  }
  return NULL;
}

static LangItem *instantiate(Mono *m, LangItem *tmpl, LangType **args,
                             size_t n_args, LangSpan span);
static LangItem *mono_instantiate_impl_method(Mono *m, LangItem *impl,
                                              size_t impl_idx,
                                              LangItem *mi, size_t mi_idx,
                                              LangType **iargs, size_t ni,
                                              LangType **margs, size_t nm);

/* ---- type substitution / mapping --------------------------------------- */

static LangNamePath clone_path(Mono *m, const LangNamePath *p) {
  LangNamePath out = *p;
  if (p->count > 0 && p->parts != NULL) {
    const char **parts =
        (const char **)m_alloc(m, sizeof(const char *) * p->count);
    if (parts != NULL) {
      for (size_t i = 0; i < p->count; i++) {
        parts[i] = p->parts[i];
      }
    }
    out.parts = parts;
  }
  return out;
}

static int unify_template_type(Mono *m, const LangType *pat,
                               LangType *actual, const LangItem *owner,
                               LangType **targs, size_t n_targs);

static int mono_impl_specificity(const LangItem *impl) {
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

static const LangItem *mono_trait_find_assoc_owner(
    Mono *m, const LangItem *trait, LangType **targs, size_t ntargs,
    const char *assoc, LangType ***out_args, size_t *out_n_args,
    unsigned depth) {
  if (m == NULL || trait == NULL || assoc == NULL || depth > 32u) {
    return NULL;
  }
  for (size_t a = 0; a < trait->as.methods.n_assoc; a++) {
    if (trait->as.methods.assoc[a].name != NULL &&
        strcmp(trait->as.methods.assoc[a].name, assoc) == 0) {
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
    const LangNamePath *sp = &trait->supertraits[sb].path;
    const char *sn = sp->count > 0 && sp->parts != NULL
                         ? sp->parts[sp->count - 1u]
                         : NULL;
    const LangItem *sup = mono_find_trait_decl(m, sn);
    if (sup == NULL) {
      continue;
    }
    LangType **sargs = NULL;
    size_t nsargs = trait->supertraits[sb].n_type_args;
    if (nsargs > 0) {
      sargs = (LangType **)m_alloc(m, sizeof(LangType *) * nsargs);
      if (sargs == NULL) {
        return NULL;
      }
      for (size_t a = 0; a < nsargs; a++) {
        sargs[a] = subst_type(m, trait->supertraits[sb].type_args[a],
                              trait, targs, ntargs, depth + 1u);
      }
    }
    const LangItem *found = mono_trait_find_assoc_owner(
        m, sup, sargs, nsargs, assoc, out_args, out_n_args, depth + 1u);
    if (found != NULL) {
      return found;
    }
  }
  return NULL;
}

static LangType *mono_resolve_assoc_projection(
    Mono *m, const LangItem *owner, const LangGenericParam *gp,
    const char *assoc, LangType *actual, LangType **owner_args,
    size_t n_owner_args, unsigned depth) {
  if (m == NULL || gp == NULL || assoc == NULL || actual == NULL ||
      depth > 32u) {
    return NULL;
  }
  const LangItem *trait = NULL;
  LangType **want_args = NULL;
  size_t n_want_args = 0;
  for (size_t b = 0; b < gp->n_bounds; b++) {
    const LangBound *bound = &gp->bounds[b];
    const LangNamePath *bp = &bound->path;
    const char *tn = bp->count > 0 && bp->parts != NULL
                         ? bp->parts[bp->count - 1u]
                         : NULL;
    if (tn == NULL) {
      continue;
    }
    const LangItem *cand = mono_find_trait_decl(m, tn);
    if (cand == NULL) {
      continue;
    }
    LangType **bargs = NULL;
    size_t nbargs = bound->n_type_args;
    if (nbargs > 0) {
      bargs = (LangType **)m_alloc(m, sizeof(LangType *) * nbargs);
      if (bargs == NULL) {
        return NULL;
      }
      for (size_t a = 0; a < nbargs; a++) {
        bargs[a] = owner != NULL
                       ? subst_type(m, bound->type_args[a], owner, owner_args,
                                    n_owner_args, depth + 1u)
                       : bound->type_args[a];
      }
    }
    const LangItem *found = mono_trait_find_assoc_owner(
        m, cand, bargs, nbargs, assoc, &want_args, &n_want_args, 0);
    if (found != NULL) {
      trait = found;
      break;
    }
  }
  if (trait == NULL || trait->name == NULL) {
    return NULL;
  }
  LangType *best = NULL;
  int best_spec = -1;
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, trait->name) != 0) {
      continue;
    }
    int spec = mono_impl_specificity(it);
    if (best != NULL && spec <= best_spec) {
      continue;
    }
    size_t ni = it->n_generics;
    LangType **tmp = NULL;
    int match = 0;
    if (ni > 0) {
      tmp = (LangType **)calloc(ni, sizeof(LangType *));
      if (tmp == NULL) {
        m->failed = 1;
        return NULL;
      }
      match = unify_template_type(m, it->as.methods.for_type, actual, it,
                                  tmp, ni);
      if (match) {
        for (size_t k = 0; k < ni; k++) {
          if (tmp[k] == NULL) {
            match = 0;
            break;
          }
        }
      }
    } else {
      char *ka = type_key(it->as.methods.for_type);
      char *kb = type_key(actual);
      match = ka != NULL && kb != NULL && strcmp(ka, kb) == 0;
      free(ka);
      free(kb);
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
      LangType *have = it->as.methods.trait_args[a];
      if (ni > 0 && have != NULL) {
        have = subst_type(m, have, it, tmp, ni, depth + 1u);
      }
      if (want_args == NULL || want_args[a] == NULL || have == NULL ||
          !mono_type_keys_equal(want_args[a], have)) {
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
          bt = subst_type(m, bt, it, tmp, ni, depth + 1u);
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
  return best;
}

static LangType *subst_type(Mono *m, LangType *t, const LangItem *owner,
                            LangType **args, size_t n_args, unsigned depth) {
  if (m->failed || t == NULL) {
    return t;
  }
  if (depth > 64u) {
    m_error(m, t->span, "E0201", "generic type nesting too deep");
    return t;
  }
  if (t->kind == LANG_TYPE_NAMED && t->path.count == 2 &&
      t->path.parts != NULL && t->path.parts[0] != NULL &&
      t->path.parts[1] != NULL && t->n_generic_args == 0 && owner != NULL) {
    for (size_t i = 0; i < owner->n_generics; i++) {
      if (owner->generics[i].name != NULL &&
          strcmp(owner->generics[i].name, t->path.parts[0]) == 0) {
        LangType *actual = i < n_args ? args[i] : NULL;
        if (actual != NULL) {
          LangType *res = mono_resolve_assoc_projection(
              m, owner, &owner->generics[i], t->path.parts[1], actual, args,
              n_args, depth + 1u);
          if (res != NULL) {
            return res;
          }
        }
        return t;
      }
    }
  }
  if (t->kind == LANG_TYPE_NAMED && t->path.count == 1 &&
      t->path.parts != NULL && t->path.parts[0] != NULL && owner != NULL &&
      t->n_generic_args == 0) {
    for (size_t i = 0; i < owner->n_generics; i++) {
      if (owner->generics[i].name != NULL &&
          strcmp(t->path.parts[0], owner->generics[i].name) == 0) {
        if (i < n_args && args[i] != NULL) {
          return args[i];
        }
        return t;
      }
    }
    if (owner->kind == LANG_ITEM_TRAIT || owner->kind == LANG_ITEM_IMPL) {
      for (size_t i = 0; i < owner->as.methods.n_assoc; i++) {
        const LangAssocType *at = &owner->as.methods.assoc[i];
        if (at->name != NULL && strcmp(t->path.parts[0], at->name) == 0 &&
            at->type != NULL) {
          return subst_type(m, at->type, owner, args, n_args, depth + 1u);
        }
      }
    }
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if (t->n_generic_args == 0 && t->n_assoc_bindings == 0) {
      return t;
    }
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
    nt->path = clone_path(m, &t->path);
    if (t->n_generic_args > 0) {
      LangType **ga = (LangType **)m_alloc(
          m, sizeof(LangType *) * t->n_generic_args);
      if (ga == NULL) {
        return t;
      }
      for (size_t i = 0; i < t->n_generic_args; i++) {
        ga[i] = subst_type(m, t->generic_args[i], owner, args, n_args,
                           depth + 1u);
      }
      nt->generic_args = ga;
    }
    if (t->n_assoc_bindings > 0) {
      LangAssocType *ab = (LangAssocType *)m_alloc(
          m, sizeof(LangAssocType) * t->n_assoc_bindings);
      if (ab == NULL) {
        return t;
      }
      for (size_t i = 0; i < t->n_assoc_bindings; i++) {
        ab[i] = t->assoc_bindings[i];
        ab[i].type = subst_type(m, t->assoc_bindings[i].type, owner, args,
                                n_args, depth + 1u);
      }
      nt->assoc_bindings = ab;
    }
    if (nt->is_dyn && nt->dyn_proj_assoc != NULL) {
      for (size_t i = 0; i < nt->n_assoc_bindings; i++) {
        if (nt->assoc_bindings[i].name != NULL &&
            strcmp(nt->assoc_bindings[i].name, nt->dyn_proj_assoc) == 0 &&
            nt->assoc_bindings[i].type != NULL) {
          return nt->assoc_bindings[i].type;
        }
      }
    }
    return nt;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    LangType *ne = subst_type(m, t->elem, owner, args, n_args, depth + 1u);
    if (ne == t->elem) {
      return t;
    }
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
    nt->elem = ne;
    return nt;
  }
  if (t->kind == LANG_TYPE_FN) {
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
    if (t->n_param_types > 0) {
      LangType **ps = (LangType **)m_alloc(
          m, sizeof(LangType *) * t->n_param_types);
      if (ps == NULL) {
        return t;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        ps[i] = subst_type(m, t->param_types[i], owner, args, n_args,
                           depth + 1u);
      }
      nt->param_types = ps;
    }
    nt->return_type = subst_type(m, t->return_type, owner, args, n_args,
                                 depth + 1u);
    return nt;
  }
  return t;
}

static LangType *make_named_type(Mono *m, const char *name, LangSpan span) {
  LangType *t = (LangType *)m_alloc(m, sizeof(LangType));
  if (t == NULL) {
    return NULL;
  }
  memset(t, 0, sizeof(*t));
  t->kind = LANG_TYPE_NAMED;
  t->span = span;
  t->array_len = -1;
  const char **parts = (const char **)m_alloc(m, sizeof(const char *));
  if (parts == NULL) {
    return NULL;
  }
  parts[0] = name;
  t->path.parts = parts;
  t->path.count = 1;
  t->path.span = span;
  return t;
}

static LangType *map_type_depth(Mono *m, LangType *t, unsigned depth) {
  if (m->failed || t == NULL) {
    return t;
  }
  if (depth > 64u) {
    m_error(m, t->span, "E0201", "generic type nesting too deep");
    return t;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if (t->is_dyn) {
      if (t->dyn_proj_assoc != NULL) {
        for (size_t i = 0; i < t->n_assoc_bindings; i++) {
          if (t->assoc_bindings[i].name != NULL &&
              strcmp(t->assoc_bindings[i].name, t->dyn_proj_assoc) == 0 &&
              t->assoc_bindings[i].type != NULL) {
            return map_type_depth(m, t->assoc_bindings[i].type, depth + 1u);
          }
        }
      }
      LangType mapped = *t;
      if (t->n_generic_args > 0) {
        LangType **ga = (LangType **)m_alloc(
            m, sizeof(LangType *) * t->n_generic_args);
        if (ga == NULL) {
          return t;
        }
        for (size_t i = 0; i < t->n_generic_args; i++) {
          ga[i] = map_type_depth(m, t->generic_args[i], depth + 1u);
        }
        mapped.generic_args = ga;
      }
      if (t->n_assoc_bindings > 0) {
        LangAssocType *ab = (LangAssocType *)m_alloc(
            m, sizeof(LangAssocType) * t->n_assoc_bindings);
        if (ab == NULL) {
          return t;
        }
        for (size_t i = 0; i < t->n_assoc_bindings; i++) {
          ab[i] = t->assoc_bindings[i];
          ab[i].type = map_type_depth(m, t->assoc_bindings[i].type, depth + 1u);
        }
        mapped.assoc_bindings = ab;
      }
      const char *en = dyn_enum_name_for_type(m, &mapped);
      if (en == NULL) {
        return t;
      }
      LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
      if (nt == NULL) {
        return t;
      }
      *nt = *t;
      nt->is_dyn = 0;
      const char **parts =
          (const char **)m_alloc(m, sizeof(const char *));
      if (parts == NULL) {
        return t;
      }
      parts[0] = en;
      nt->path.parts = parts;
      nt->path.count = 1;
      nt->generic_args = NULL;
      nt->n_generic_args = 0;
      nt->assoc_bindings = NULL;
      nt->n_assoc_bindings = 0;
      nt->dyn_proj_assoc = NULL;
      return nt;
    }
    if (lang_type_is_box(t, NULL)) {
      LangType *ne = map_type_depth(m, t->generic_args[0], depth + 1u);
      if (ne == t->generic_args[0]) {
        return t;
      }
      LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
      if (nt == NULL) {
        return t;
      }
      *nt = *t;
      LangType **ga = (LangType **)m_alloc(m, sizeof(LangType *));
      if (ga == NULL) {
        return t;
      }
      ga[0] = ne;
      nt->generic_args = ga;
      return nt;
    }
    if (t->n_generic_args == 0 && t->path.count == 2 &&
        t->path.parts != NULL && t->path.parts[0] != NULL &&
        t->path.parts[1] != NULL) {
      const LangItem *alias =
          find_orig_item(m, LANG_ITEM_TYPE, t->path.parts[0]);
      if (alias != NULL && alias->as.type_decl.type != NULL) {
        const LangType *dt = alias->as.type_decl.type;
        const LangAssocType *ab = NULL;
        size_t nab = 0;
        if (dt->is_dyn) {
          ab = dt->assoc_bindings;
          nab = dt->n_assoc_bindings;
        } else if (type_is_dyn_enum(dt)) {
          const DynTrait *d = dyn_find_by_enum_name(
              m, dt->path.parts[dt->path.count - 1u], NULL);
          if (d != NULL) {
            ab = d->assoc_bindings;
            nab = d->n_assoc_bindings;
          }
        }
        for (size_t i = 0; i < nab; i++) {
          if (ab[i].name != NULL &&
              strcmp(ab[i].name, t->path.parts[1]) == 0 &&
              ab[i].type != NULL) {
            return map_type_depth(m, ab[i].type, depth + 1u);
          }
        }
      }
    }
    if (t->n_generic_args == 0 || t->path.count == 0 ||
        t->path.parts == NULL) {
      return t;
    }
    const char *base = t->path.parts[t->path.count - 1u];
    if (base == NULL) {
      return t;
    }
    LangItem *tmpl = NULL;
    if (t->path.count == 1) {
      tmpl = find_orig_item_mut(m, LANG_ITEM_STRUCT, base);
      if (tmpl == NULL) {
        tmpl = find_orig_item_mut(m, LANG_ITEM_ENUM, base);
      }
    }
    if (tmpl == NULL || tmpl->n_generics == 0 ||
        tmpl->n_generics != t->n_generic_args) {
      /* Built-in generic wrappers (chan/mutex/atomic/rwlock/Task/ptr/Box
       * when not resolved as a user declaration) and unresolved generic
       * names still need their type arguments mapped recursively. */
      LangType **ga = (LangType **)m_alloc(
          m, sizeof(LangType *) * t->n_generic_args);
      if (ga == NULL) {
        return t;
      }
      int changed = 0;
      for (size_t i = 0; i < t->n_generic_args; i++) {
        ga[i] = map_type_depth(m, t->generic_args[i], depth + 1u);
        if (ga[i] != t->generic_args[i]) {
          changed = 1;
        }
      }
      if (!changed) {
        return t;
      }
      LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
      if (nt == NULL) {
        return t;
      }
      *nt = *t;
      nt->path = clone_path(m, &t->path);
      nt->generic_args = ga;
      return nt;
    }
    LangType **args = (LangType **)malloc(sizeof(LangType *) *
                                          t->n_generic_args);
    if (args == NULL) {
      m->failed = 1;
      return t;
    }
    for (size_t i = 0; i < t->n_generic_args; i++) {
      args[i] = map_type_depth(m, t->generic_args[i], depth + 1u);
    }
    LangItem *inst = instantiate(m, tmpl, args, t->n_generic_args,
                                 t->span);
    if (inst == NULL) {
      free(args);
      return t;
    }
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      free(args);
      return t;
    }
    *nt = *t;
    LangType **mono_args = NULL;
    if (t->n_generic_args > 0) {
      mono_args = (LangType **)m_alloc(m, sizeof(LangType *) *
                                          t->n_generic_args);
      if (mono_args == NULL) {
        free(args);
        return t;
      }
      for (size_t i = 0; i < t->n_generic_args; i++) {
        mono_args[i] = args[i];
      }
    }
    free(args);
    nt->mono_template = base;
    nt->mono_args = mono_args;
    nt->n_mono_args = t->n_generic_args;
    nt->path.parts = (const char **)m_alloc(
        m, sizeof(const char *) * t->path.count);
    if (nt->path.parts == NULL) {
      return t;
    }
    for (size_t i = 0; i < t->path.count; i++) {
      nt->path.parts[i] = t->path.parts[i];
    }
    nt->path.parts[t->path.count - 1u] = inst->name;
    nt->generic_args = NULL;
    nt->n_generic_args = 0;
    return nt;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    LangType *ne = map_type_depth(m, t->elem, depth + 1u);
    if (ne == t->elem) {
      return t;
    }
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
    nt->elem = ne;
    return nt;
  }
  if (t->kind == LANG_TYPE_FN) {
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
    if (t->n_param_types > 0) {
      LangType **ps = (LangType **)m_alloc(
          m, sizeof(LangType *) * t->n_param_types);
      if (ps == NULL) {
        return t;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        ps[i] = map_type_depth(m, t->param_types[i], depth + 1u);
      }
      nt->param_types = ps;
    }
    nt->return_type = map_type_depth(m, t->return_type, depth + 1u);
    return nt;
  }
  return t;
}

static LangType *map_type(Mono *m, LangType *t) {
  return map_type_depth(m, t, 0);
}

/* ---- trait objects (closed-world enum dispatch) ----------------------- */

static const char *dyn_make_key(Mono *m, const char *trait,
                                LangType **trait_args, size_t n_trait_args,
                                const LangAssocType *assoc_bindings,
                                size_t n_assoc_bindings) {
  if (trait == NULL) {
    return NULL;
  }
  if (n_trait_args == 0 && n_assoc_bindings == 0) {
    return m_strdup(m, trait);
  }
  StrBuf raw;
  memset(&raw, 0, sizeof(raw));
  for (size_t i = 0; i < n_trait_args; i++) {
    sb_puts(&raw, "T:");
    type_key_into(&raw, trait_args[i]);
    sb_putc(&raw, ';');
  }
  /* Sort associated-type bindings by name so `dyn T[A=i32, B=bool]` and
   * `dyn T[B=bool, A=i32]` produce the exact same canonical key. */
  size_t *order = NULL;
  if (n_assoc_bindings > 0) {
    order = (size_t *)calloc(n_assoc_bindings, sizeof(size_t));
    if (order == NULL) {
      sb_free(&raw);
      m->failed = 1;
      return NULL;
    }
    for (size_t i = 0; i < n_assoc_bindings; i++) {
      order[i] = i;
    }
    for (size_t i = 0; i < n_assoc_bindings; i++) {
      for (size_t j = i + 1u; j < n_assoc_bindings; j++) {
        const char *na = assoc_bindings[order[i]].name;
        const char *nb = assoc_bindings[order[j]].name;
        if (na != NULL && nb != NULL && strcmp(na, nb) > 0) {
          size_t tmp = order[i];
          order[i] = order[j];
          order[j] = tmp;
        }
      }
    }
    for (size_t i = 0; i < n_assoc_bindings; i++) {
      const LangAssocType *ab = &assoc_bindings[order[i]];
      sb_puts(&raw, "A:");
      sb_puts(&raw, ab->name != NULL ? ab->name : "?");
      sb_putc(&raw, '=');
      type_key_into(&raw, ab->type);
      sb_putc(&raw, ';');
    }
    free(order);
  }
  if (raw.oom || raw.data == NULL) {
    sb_free(&raw);
    m->failed = 1;
    return NULL;
  }
  StrBuf mangled;
  memset(&mangled, 0, sizeof(mangled));
  sb_puts(&mangled, trait);
  sb_puts(&mangled, "__m_");
  for (const unsigned char *p = (const unsigned char *)raw.data; *p != 0; p++) {
    char hex[3];
    (void)snprintf(hex, sizeof(hex), "%02x", (unsigned)*p);
    sb_puts(&mangled, hex);
  }
  sb_free(&raw);
  if (mangled.oom || mangled.data == NULL) {
    sb_free(&mangled);
    m->failed = 1;
    return NULL;
  }
  const char *res = m_strdup(m, mangled.data);
  sb_free(&mangled);
  return res;
}

static size_t dyn_find_or_create(Mono *m, const LangType *dyn_ty) {
  if (m == NULL || dyn_ty == NULL || dyn_ty->path.count == 0 ||
      dyn_ty->path.parts == NULL) {
    return SIZE_MAX;
  }
  const char *trait = dyn_ty->path.parts[dyn_ty->path.count - 1u];
  const char *key = dyn_make_key(m, trait, dyn_ty->generic_args,
                                 dyn_ty->n_generic_args, dyn_ty->assoc_bindings,
                                 dyn_ty->n_assoc_bindings);
  if (key == NULL) {
    return SIZE_MAX;
  }
  for (size_t i = 0; i < m->n_dyns; i++) {
    if (m->dyns[i].key != NULL && strcmp(m->dyns[i].key, key) == 0) {
      return i;
    }
  }
  if (m->n_dyns == m->cap_dyns) {
    size_t nc = m->cap_dyns == 0 ? 4u : m->cap_dyns * 2u;
    DynTrait *grown = (DynTrait *)realloc(m->dyns, nc * sizeof(DynTrait));
    if (grown == NULL) {
      m->failed = 1;
      return SIZE_MAX;
    }
    m->dyns = grown;
    m->cap_dyns = nc;
  }
  size_t idx = m->n_dyns++;
  DynTrait *d = &m->dyns[idx];
  memset(d, 0, sizeof(*d));
  d->key = key;
  d->trait = m_strdup(m, trait);
  if (dyn_ty->n_generic_args > 0) {
    d->trait_args = (LangType **)m_alloc(
        m, sizeof(LangType *) * dyn_ty->n_generic_args);
    if (d->trait_args == NULL) {
      return SIZE_MAX;
    }
    for (size_t i = 0; i < dyn_ty->n_generic_args; i++) {
      d->trait_args[i] = dyn_ty->generic_args[i];
    }
    d->n_trait_args = dyn_ty->n_generic_args;
  }
  if (dyn_ty->n_assoc_bindings > 0) {
    d->assoc_bindings = (LangAssocType *)m_alloc(
        m, sizeof(LangAssocType) * dyn_ty->n_assoc_bindings);
    if (d->assoc_bindings == NULL) {
      return SIZE_MAX;
    }
    for (size_t i = 0; i < dyn_ty->n_assoc_bindings; i++) {
      d->assoc_bindings[i] = dyn_ty->assoc_bindings[i];
    }
    d->n_assoc_bindings = dyn_ty->n_assoc_bindings;
  }
  StrBuf sb;
  memset(&sb, 0, sizeof(sb));
  sb_puts(&sb, "__lang_dyn_");
  sb_puts(&sb, key);
  if (sb.oom || sb.data == NULL) {
    sb_free(&sb);
    m->failed = 1;
    return SIZE_MAX;
  }
  d->enum_name = m_strdup(m, sb.data);
  sb_free(&sb);
  return idx;
}

static DynTrait *dyn_find_by_enum_name(Mono *m, const char *enum_name,
                                       size_t *out_idx) {
  if (out_idx != NULL) {
    *out_idx = SIZE_MAX;
  }
  if (m == NULL || enum_name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_dyns; i++) {
    if (m->dyns[i].enum_name != NULL &&
        strcmp(m->dyns[i].enum_name, enum_name) == 0) {
      if (out_idx != NULL) {
        *out_idx = i;
      }
      return &m->dyns[i];
    }
  }
  return NULL;
}

static const char *dyn_enum_name_for_type(Mono *m, const LangType *dyn_ty) {
  size_t idx = dyn_find_or_create(m, dyn_ty);
  return idx != SIZE_MAX ? m->dyns[idx].enum_name : NULL;
}

static int dyn_impl_exists(Mono *m, const DynTrait *d, LangType *concrete,
                           LangSpan span) {
  if (m == NULL || d == NULL || d->trait == NULL || concrete == NULL) {
    return 0;
  }
  LangItem *best = NULL;
  LangType **best_args = NULL;
  size_t best_ni = 0;
  int best_spec = -1;
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, d->trait) != 0 || it->as.methods.for_type == NULL) {
      continue;
    }
    if (it->as.methods.n_trait_args != d->n_trait_args) {
      continue;
    }
    int spec = mono_impl_specificity(it);
    if (spec < best_spec) {
      continue;
    }
    LangType **tmp = NULL;
    size_t ni = it->n_generics;
    int ok = 0;
    if (ni > 0) {
      tmp = (LangType **)calloc(ni, sizeof(LangType *));
      if (tmp == NULL) {
        m->failed = 1;
        free(best_args);
        return 0;
      }
      ok = unify_template_type(m, it->as.methods.for_type, concrete, it, tmp,
                               ni);
      if (ok) {
        for (size_t k = 0; k < ni; k++) {
          if (tmp[k] == NULL) {
            ok = 0;
            break;
          }
        }
      }
    } else if (mono_type_keys_equal(it->as.methods.for_type, concrete)) {
      ok = 1;
    }
    if (ok && d->n_trait_args > 0) {
      for (size_t a = 0; a < d->n_trait_args && ok; a++) {
        LangType *ta = it->as.methods.trait_args[a];
        if (ni > 0 && ta != NULL) {
          ta = subst_type(m, ta, it, tmp, ni, 0);
        }
        ta = map_type(m, ta);
        if (ta == NULL || !mono_type_keys_equal(ta, d->trait_args[a])) {
          ok = 0;
        }
      }
    }
    if (ok && d->n_assoc_bindings > 0) {
      for (size_t b = 0; b < d->n_assoc_bindings && ok; b++) {
        const char *an = d->assoc_bindings[b].name;
        if (an == NULL) {
          continue;
        }
        for (size_t ia = 0; ia < it->as.methods.n_assoc; ia++) {
          if (it->as.methods.assoc[ia].name != NULL &&
              strcmp(it->as.methods.assoc[ia].name, an) == 0 &&
              it->as.methods.assoc[ia].type != NULL) {
            LangType *have = it->as.methods.assoc[ia].type;
            if (ni > 0) {
              have = subst_type(m, have, it, tmp, ni, 0);
            }
            have = map_type(m, have);
            if (have == NULL ||
                !mono_type_keys_equal(have, d->assoc_bindings[b].type)) {
              ok = 0;
            }
            break;
          }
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
  if (best != NULL) {
    if (best_ni > 0) {
      (void)instantiate(m, best, best_args, best_ni, span);
    }
    free(best_args);
    return 1;
  }
  free(best_args);
  return 0;
}

static const char *dyn_register_variant_idx(Mono *m, size_t dyn_idx,
                                            LangType *concrete, LangSpan span) {
  if (m == NULL || dyn_idx >= m->n_dyns || concrete == NULL) {
    return NULL;
  }
  DynTrait *d = &m->dyns[dyn_idx];
  if (!dyn_impl_exists(m, d, concrete, span)) {
    char tb[128];
    lang_type_format(concrete, tb, sizeof(tb));
    m_error(m, span, "E0200",
            "type '%s' does not implement trait '%s' for trait object coercion",
            tb, d->trait != NULL ? d->trait : "?");
    return NULL;
  }
  /* Refresh pointer in case instantiate grew m->dyns. */
  d = &m->dyns[dyn_idx];
  for (size_t i = 0; i < d->n_vars; i++) {
    if (mono_type_keys_equal(d->vars[i].type, concrete)) {
      return d->vars[i].vname;
    }
  }
  if (d->n_vars == d->cap_vars) {
    size_t nc = d->cap_vars == 0 ? 4u : d->cap_vars * 2u;
    DynVariant *grown =
        (DynVariant *)realloc(d->vars, nc * sizeof(DynVariant));
    if (grown == NULL) {
      m->failed = 1;
      return NULL;
    }
    d->vars = grown;
    d->cap_vars = nc;
  }
  char vb[32];
  (void)snprintf(vb, sizeof(vb), "V%zu", d->n_vars);
  DynVariant *v = &d->vars[d->n_vars++];
  v->type = concrete;
  v->vname = m_strdup(m, vb);
  return v->vname;
}

static const char *dyn_register_upcast(Mono *m, size_t src_idx,
                                       size_t dst_idx) {
  if (m == NULL || src_idx >= m->n_dyns || dst_idx >= m->n_dyns) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_upcasts; i++) {
    if (m->upcasts[i].src_idx == src_idx && m->upcasts[i].dst_idx == dst_idx) {
      return m->upcasts[i].fn_name;
    }
  }
  if (m->n_upcasts == m->cap_upcasts) {
    size_t nc = m->cap_upcasts == 0 ? 4u : m->cap_upcasts * 2u;
    DynUpcast *grown =
        (DynUpcast *)realloc(m->upcasts, nc * sizeof(DynUpcast));
    if (grown == NULL) {
      m->failed = 1;
      return NULL;
    }
    m->upcasts = grown;
    m->cap_upcasts = nc;
  }
  StrBuf fb;
  memset(&fb, 0, sizeof(fb));
  sb_puts(&fb, "__lang_dyn_upcast_");
  sb_puts(&fb, m->dyns[src_idx].key);
  sb_puts(&fb, "_to_");
  sb_puts(&fb, m->dyns[dst_idx].key);
  if (fb.oom || fb.data == NULL) {
    sb_free(&fb);
    m->failed = 1;
    return NULL;
  }
  const char *fname = m_strdup(m, fb.data);
  sb_free(&fb);
  DynUpcast *u = &m->upcasts[m->n_upcasts++];
  u->src_idx = src_idx;
  u->dst_idx = dst_idx;
  u->fn_name = fname;
  return fname;
}

static LangType *dyn_subst_assoc(Mono *m, LangType *t,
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
      LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
      if (nt == NULL) {
        return t;
      }
      *nt = *t;
      if (t->n_generic_args > 0) {
        LangType **ga = (LangType **)m_alloc(
            m, sizeof(LangType *) * t->n_generic_args);
        if (ga == NULL) {
          return t;
        }
        for (size_t i = 0; i < t->n_generic_args; i++) {
          ga[i] = dyn_subst_assoc(m, t->generic_args[i], bindings, n_bindings,
                                  depth + 1u);
        }
        nt->generic_args = ga;
      }
      if (t->n_assoc_bindings > 0) {
        LangAssocType *ab = (LangAssocType *)m_alloc(
            m, sizeof(LangAssocType) * t->n_assoc_bindings);
        if (ab == NULL) {
          return t;
        }
        for (size_t i = 0; i < t->n_assoc_bindings; i++) {
          ab[i] = t->assoc_bindings[i];
          ab[i].type = dyn_subst_assoc(m, t->assoc_bindings[i].type, bindings,
                                       n_bindings, depth + 1u);
        }
        nt->assoc_bindings = ab;
      }
      return nt;
    }
    return t;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    LangType *ne =
        dyn_subst_assoc(m, t->elem, bindings, n_bindings, depth + 1u);
    if (ne == t->elem) {
      return t;
    }
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
    nt->elem = ne;
    return nt;
  }
  if (t->kind == LANG_TYPE_FN) {
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
    if (t->n_param_types > 0) {
      LangType **ps = (LangType **)m_alloc(
          m, sizeof(LangType *) * t->n_param_types);
      if (ps == NULL) {
        return t;
      }
      for (size_t i = 0; i < t->n_param_types; i++) {
        ps[i] = dyn_subst_assoc(m, t->param_types[i], bindings, n_bindings,
                                depth + 1u);
      }
      nt->param_types = ps;
    }
    nt->return_type =
        dyn_subst_assoc(m, t->return_type, bindings, n_bindings, depth + 1u);
    return nt;
  }
  return t;
}

static LangItem *dyn_alloc_item(Mono *m) {
  if (m->n_new == m->cap_new) {
    size_t nc = m->cap_new == 0 ? 16u : m->cap_new * 2u;
    LangItem **grown =
        (LangItem **)realloc(m->new_items, nc * sizeof(LangItem *));
    if (grown == NULL) {
      m->failed = 1;
      return NULL;
    }
    m->new_items = grown;
    m->cap_new = nc;
  }
  LangItem *it = (LangItem *)m_alloc(m, sizeof(LangItem));
  if (it == NULL) {
    return NULL;
  }
  memset(it, 0, sizeof(*it));
  it->is_mono_instance = 1;
  m->new_items[m->n_new++] = it;
  return it;
}

typedef struct DynMethodEntry {
  const LangItem *method;
  const LangItem *owner_trait;
  LangType **owner_args;
  size_t n_owner_args;
} DynMethodEntry;

static void dyn_collect_methods(Mono *m, const LangItem *trait,
                                LangType **targs, size_t ntargs,
                                DynMethodEntry *out, size_t *n_out,
                                size_t cap_out, unsigned depth) {
  if (trait == NULL || depth > 32u || m->failed) {
    return;
  }
  for (size_t mi = 0; mi < trait->as.methods.n_methods; mi++) {
    const LangItem *tm = trait->as.methods.methods[mi];
    if (tm == NULL || tm->kind != LANG_ITEM_FN || tm->name == NULL ||
        tm->n_generics > 0) {
      continue;
    }
    int dup = 0;
    for (size_t k = 0; k < *n_out; k++) {
      if (out[k].method->name != NULL &&
          strcmp(out[k].method->name, tm->name) == 0) {
        dup = 1;
        break;
      }
    }
    if (!dup && *n_out < cap_out) {
      out[*n_out].method = tm;
      out[*n_out].owner_trait = trait;
      out[*n_out].owner_args = targs;
      out[*n_out].n_owner_args = ntargs;
      (*n_out)++;
    }
  }
  for (size_t sb = 0; sb < trait->n_supertraits; sb++) {
    const LangBound *supb = &trait->supertraits[sb];
    const LangNamePath *sp = &supb->path;
    const char *sn = sp->count > 0 && sp->parts != NULL
                         ? sp->parts[sp->count - 1u]
                         : NULL;
    const LangItem *sup = find_orig_item(m, LANG_ITEM_TRAIT, sn);
    if (sup == NULL) {
      continue;
    }
    LangType **sargs = NULL;
    size_t nsargs = supb->n_type_args;
    if (nsargs > 0) {
      sargs = (LangType **)m_alloc(m, sizeof(LangType *) * nsargs);
      if (sargs == NULL) {
        return;
      }
      for (size_t a = 0; a < nsargs; a++) {
        LangType *st = supb->type_args[a];
        if (ntargs > 0) {
          st = subst_type(m, st, trait, targs, ntargs, 0);
        }
        sargs[a] = map_type(m, st);
      }
    }
    dyn_collect_methods(m, sup, sargs, nsargs, out, n_out, cap_out, depth + 1u);
  }
}

static void dyn_finish(Mono *m) {
  if (m == NULL || m->failed) {
    return;
  }
  size_t pre_new = m->n_new;
  /* Pass 1: propagate concrete variant types along all upcast edges until
   * fixpoint so every supertrait enum covers all concrete types arriving via
   * subtrait upcasts. */
  int changed = 1;
  while (changed && !m->failed) {
    changed = 0;
    for (size_t ui = 0; ui < m->n_upcasts && !m->failed; ui++) {
      size_t si = m->upcasts[ui].src_idx;
      size_t di = m->upcasts[ui].dst_idx;
      size_t src_nv = m->dyns[si].n_vars;
      for (size_t vi = 0; vi < src_nv && !m->failed; vi++) {
        LangType *vt = m->dyns[si].vars[vi].type;
        size_t before = m->dyns[di].n_vars;
        (void)dyn_register_variant_idx(m, di, vt, (LangSpan){0});
        if (m->dyns[di].n_vars != before) {
          changed = 1;
        }
      }
    }
  }
  /* Rewrite any generic/blanket impls instantiated during upcast propagation. */
  for (size_t i = pre_new; i < m->n_new && !m->failed; i++) {
    rewrite_item(m, m->new_items[i]);
  }
  /* Pass 2: emit closed-world enums and per-method dispatch functions. */
  for (size_t di = 0; di < m->n_dyns && !m->failed; di++) {
    DynTrait *d = &m->dyns[di];
    if (d->n_vars == 0) {
      continue;
    }
    if (d->n_vars > 64u) {
      m_error(m, (LangSpan){0}, "E0201",
              "too many concrete types (%zu) in trait object for '%s'",
              d->n_vars, d->trait != NULL ? d->trait : "?");
      return;
    }
    LangItem *en = dyn_alloc_item(m);
    if (en == NULL) {
      return;
    }
    en->kind = LANG_ITEM_ENUM;
    en->name = d->enum_name;
    LangVariant *vars = (LangVariant *)m_alloc(
        m, sizeof(LangVariant) * d->n_vars);
    if (vars == NULL) {
      return;
    }
    memset(vars, 0, sizeof(LangVariant) * d->n_vars);
    for (size_t i = 0; i < d->n_vars; i++) {
      vars[i].name = d->vars[i].vname;
      LangType **pl = (LangType **)m_alloc(m, sizeof(LangType *));
      if (pl == NULL) {
        return;
      }
      pl[0] = d->vars[i].type;
      vars[i].payload = pl;
      vars[i].n_payload = 1;
    }
    en->as.enum_decl.variants = vars;
    en->as.enum_decl.n_variants = d->n_vars;

    const LangItem *trait = find_orig_item(m, LANG_ITEM_TRAIT, d->trait);
    if (trait == NULL) {
      m_error(m, (LangSpan){0}, "E0100", "undefined trait '%s'",
              d->trait != NULL ? d->trait : "?");
      return;
    }
    DynMethodEntry methods[64];
    size_t n_methods = 0;
    dyn_collect_methods(m, trait, d->trait_args, d->n_trait_args, methods,
                        &n_methods, 64u, 0);
    for (size_t mi = 0; mi < n_methods && !m->failed; mi++) {
      const LangItem *tm = methods[mi].method;
      const LangItem *otr = methods[mi].owner_trait;
      LangType **oargs = methods[mi].owner_args;
      size_t noargs = methods[mi].n_owner_args;
      size_t start = tm->as.fn.n_params > 0 && tm->as.fn.params != NULL &&
                             tm->as.fn.params[0].name != NULL &&
                             strcmp(tm->as.fn.params[0].name, "self") == 0
                         ? 1u
                         : 0u;
      LangItem *hf = dyn_alloc_item(m);
      if (hf == NULL) {
        return;
      }
      hf->kind = LANG_ITEM_FN;
      StrBuf hb;
      memset(&hb, 0, sizeof(hb));
      sb_puts(&hb, "__lang_dyn_");
      sb_puts(&hb, d->key);
      sb_putc(&hb, '_');
      sb_puts(&hb, tm->name);
      if (hb.oom || hb.data == NULL) {
        sb_free(&hb);
        m->failed = 1;
        return;
      }
      hf->name = m_strdup(m, hb.data);
      sb_free(&hb);
      hf->span = tm->span;
      hf->name_span = tm->name_span;
      size_t np = tm->as.fn.n_params - start + 1u;
      LangParam *ps = (LangParam *)m_alloc(m, sizeof(LangParam) * np);
      if (ps == NULL) {
        return;
      }
      memset(ps, 0, sizeof(LangParam) * np);
      ps[0].name = "self";
      ps[0].span = tm->name_span;
      LangType *self_ty = make_named_type(m, d->enum_name, tm->span);
      ps[0].type = self_ty;
      for (size_t p = start; p < tm->as.fn.n_params; p++) {
        ps[1u + (p - start)] = tm->as.fn.params[p];
        LangType *pt = tm->as.fn.params[p].type;
        if (d->n_assoc_bindings > 0) {
          pt = dyn_subst_assoc(m, pt, d->assoc_bindings, d->n_assoc_bindings,
                               0);
        }
        if (noargs > 0) {
          pt = subst_type(m, pt, otr, oargs, noargs, 0);
        }
        ps[1u + (p - start)].type = map_type(m, pt);
      }
      hf->as.fn.params = ps;
      hf->as.fn.n_params = np;
      LangType *ret = tm->as.fn.return_type;
      if (ret != NULL) {
        if (d->n_assoc_bindings > 0) {
          ret = dyn_subst_assoc(m, ret, d->assoc_bindings, d->n_assoc_bindings,
                                0);
        }
        if (noargs > 0) {
          ret = subst_type(m, ret, otr, oargs, noargs, 0);
        }
        ret = map_type(m, ret);
      }
      hf->as.fn.return_type = ret;
      LangBlock *body = (LangBlock *)m_alloc(m, sizeof(LangBlock));
      LangStmt *mst = (LangStmt *)m_alloc(m, sizeof(LangStmt));
      if (body == NULL || mst == NULL) {
        return;
      }
      memset(body, 0, sizeof(*body));
      memset(mst, 0, sizeof(*mst));
      body->span = tm->span;
      mst->kind = LANG_STMT_MATCH;
      mst->span = tm->span;
      mst->as.match_stmt.scrutinee =
          (LangExpr *)m_alloc(m, sizeof(LangExpr));
      if (mst->as.match_stmt.scrutinee == NULL) {
        return;
      }
      memset(mst->as.match_stmt.scrutinee, 0, sizeof(LangExpr));
      mst->as.match_stmt.scrutinee->kind = LANG_EXPR_IDENT;
      mst->as.match_stmt.scrutinee->span = tm->span;
      mst->as.match_stmt.scrutinee->as.ident.name = "self";
      LangMatchArm *arms = (LangMatchArm *)m_alloc(
          m, sizeof(LangMatchArm) * d->n_vars);
      if (arms == NULL) {
        return;
      }
      memset(arms, 0, sizeof(LangMatchArm) * d->n_vars);
      for (size_t vi = 0; vi < d->n_vars; vi++) {
        LangMatchArm *arm = &arms[vi];
        arm->span = tm->span;
        arm->pattern.kind = LANG_PAT_PATH;
        arm->pattern.span = tm->span;
        const char **pp =
            (const char **)m_alloc(m, 2u * sizeof(const char *));
        if (pp == NULL) {
          return;
        }
        pp[0] = d->enum_name;
        pp[1] = d->vars[vi].vname;
        arm->pattern.path.parts = pp;
        arm->pattern.path.count = 2;
        arm->pattern.path.span = tm->span;
        arm->pattern.subpatterns = (LangPattern *)m_alloc(
            m, sizeof(LangPattern));
        if (arm->pattern.subpatterns == NULL) {
          return;
        }
        memset(arm->pattern.subpatterns, 0, sizeof(LangPattern));
        arm->pattern.subpatterns[0].kind = LANG_PAT_IDENT;
        arm->pattern.subpatterns[0].span = tm->span;
        arm->pattern.subpatterns[0].name = "__dyn_v";
        arm->pattern.n_subpatterns = 1;
        LangBlock *ab = (LangBlock *)m_alloc(m, sizeof(LangBlock));
        LangStmt *rst = (LangStmt *)m_alloc(m, sizeof(LangStmt));
        LangExpr *recv = (LangExpr *)m_alloc(m, sizeof(LangExpr));
        if (ab == NULL || rst == NULL || recv == NULL) {
          return;
        }
        memset(ab, 0, sizeof(*ab));
        memset(rst, 0, sizeof(*rst));
        memset(recv, 0, sizeof(*recv));
        ab->span = tm->span;
        rst->kind = LANG_STMT_RETURN;
        rst->span = tm->span;
        recv->kind = LANG_EXPR_IDENT;
        recv->span = tm->span;
        recv->as.ident.name = "__dyn_v";
        LangExpr *mc = (LangExpr *)m_alloc(m, sizeof(LangExpr));
        if (mc == NULL) {
          return;
        }
        memset(mc, 0, sizeof(*mc));
        /* When dispatching on a generic trait (`noargs > 0`), the concrete type
         * may implement multiple instantiations of the same trait (e.g.
         * `Convert[i32]` and `Convert[bool]`). Dispatch directly to a
         * per-(impl, method) standalone function so there is never method-name
         * ambiguity in VM, second-pass sema, or IR/native lowering. */
        const char *direct_fn = NULL;
        if (noargs > 0 && otr != NULL && otr->name != NULL) {
          LangItem *best_it = NULL;
          size_t best_idx = 0;
          LangItem *best_mm = NULL;
          size_t best_j = 0;
          LangType **best_iargs = NULL;
          size_t best_ni = 0;
          int best_spec = -1;
          LangType *vt = d->vars[vi].type;
          for (size_t ii = 0; ii < m->n_orig; ii++) {
            LangItem *it = m->mod->items[ii];
            if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
                strcmp(it->name, otr->name) != 0 ||
                it->as.methods.for_type == NULL ||
                it->as.methods.n_trait_args != noargs) {
              continue;
            }
            int spec = mono_impl_specificity(it);
            if (spec < best_spec) {
              continue;
            }
            LangType **tmp = NULL;
            size_t ni = it->n_generics;
            int ok = 0;
            if (ni > 0) {
              tmp = (LangType **)calloc(ni, sizeof(LangType *));
              if (tmp == NULL) {
                m->failed = 1;
                free(best_iargs);
                return;
              }
              ok = unify_template_type(m, it->as.methods.for_type, vt, it, tmp,
                                       ni);
              if (ok) {
                for (size_t k = 0; k < ni; k++) {
                  if (tmp[k] == NULL) {
                    ok = 0;
                    break;
                  }
                }
              }
            } else if (mono_type_keys_equal(it->as.methods.for_type, vt)) {
              ok = 1;
            }
            if (ok) {
              for (size_t a = 0; a < noargs && ok; a++) {
                LangType *ta = it->as.methods.trait_args[a];
                if (ni > 0 && ta != NULL) {
                  ta = subst_type(m, ta, it, tmp, ni, 0);
                }
                ta = map_type(m, ta);
                if (ta == NULL || !mono_type_keys_equal(ta, oargs[a])) {
                  ok = 0;
                }
              }
            }
            if (!ok) {
              free(tmp);
              continue;
            }
            LangItem *mm = NULL;
            size_t mj = 0;
            for (size_t j = 0; j < it->as.methods.n_methods; j++) {
              LangItem *cand = it->as.methods.methods[j];
              if (cand != NULL && cand->kind == LANG_ITEM_FN &&
                  cand->name != NULL && strcmp(cand->name, tm->name) == 0) {
                mm = cand;
                mj = j;
                break;
              }
            }
            if (mm == NULL && tm->as.fn.body != NULL) {
              mm = (LangItem *)(uintptr_t)tm;
              mj = mi;
            }
            if (mm != NULL && spec > best_spec) {
              free(best_iargs);
              best_it = it;
              best_idx = ii;
              best_mm = mm;
              best_j = mj;
              best_iargs = tmp;
              best_ni = ni;
              best_spec = spec;
            } else {
              free(tmp);
            }
          }
          if (best_it != NULL && best_mm != NULL &&
              best_mm->as.fn.body != NULL) {
            LangItem *inst_fn = mono_instantiate_impl_method(
                m, best_it, best_idx, best_mm, best_j, best_iargs, best_ni,
                NULL, 0);
            if (inst_fn != NULL) {
              direct_fn = inst_fn->name;
              rewrite_item(m, inst_fn);
            }
          }
          free(best_iargs);
        }
        if (direct_fn != NULL) {
          LangExpr *callee_id = (LangExpr *)m_alloc(m, sizeof(LangExpr));
          size_t na = (tm->as.fn.n_params - start) + 1u;
          LangExpr **cargs = (LangExpr **)m_alloc(m, sizeof(LangExpr *) * na);
          if (callee_id == NULL || cargs == NULL) {
            return;
          }
          memset(callee_id, 0, sizeof(*callee_id));
          callee_id->kind = LANG_EXPR_IDENT;
          callee_id->span = tm->span;
          callee_id->as.ident.name = direct_fn;
          cargs[0] = recv;
          for (size_t a = 0; a < tm->as.fn.n_params - start; a++) {
            cargs[1u + a] = (LangExpr *)m_alloc(m, sizeof(LangExpr));
            if (cargs[1u + a] == NULL) {
              return;
            }
            memset(cargs[1u + a], 0, sizeof(LangExpr));
            cargs[1u + a]->kind = LANG_EXPR_IDENT;
            cargs[1u + a]->span = tm->span;
            cargs[1u + a]->as.ident.name = tm->as.fn.params[start + a].name;
          }
          mc->kind = LANG_EXPR_CALL;
          mc->span = tm->span;
          mc->as.call.callee = callee_id;
          mc->as.call.args = cargs;
          mc->as.call.n_args = na;
        } else {
          LangExpr *fld = (LangExpr *)m_alloc(m, sizeof(LangExpr));
          if (fld == NULL) {
            return;
          }
          memset(fld, 0, sizeof(*fld));
          fld->kind = LANG_EXPR_FIELD;
          fld->span = tm->span;
          fld->as.field.base = recv;
          fld->as.field.field = tm->name;
          LangExpr **cargs = NULL;
          if (tm->as.fn.n_params > start) {
            size_t na = tm->as.fn.n_params - start;
            cargs = (LangExpr **)m_alloc(m, sizeof(LangExpr *) * na);
            if (cargs == NULL) {
              return;
            }
            for (size_t a = 0; a < na; a++) {
              cargs[a] = (LangExpr *)m_alloc(m, sizeof(LangExpr));
              if (cargs[a] == NULL) {
                return;
              }
              memset(cargs[a], 0, sizeof(LangExpr));
              cargs[a]->kind = LANG_EXPR_IDENT;
              cargs[a]->span = tm->span;
              cargs[a]->as.ident.name =
                  tm->as.fn.params[start + a].name;
            }
          }
          mc->kind = LANG_EXPR_CALL;
          mc->span = tm->span;
          mc->as.call.callee = fld;
          mc->as.call.args = cargs;
          mc->as.call.n_args = tm->as.fn.n_params - start;
        }
        rst->as.return_stmt.value = mc;
        LangStmt **ab_stmts =
            (LangStmt **)m_alloc(m, sizeof(LangStmt *));
        if (ab_stmts == NULL) {
          return;
        }
        ab_stmts[0] = rst;
        ab->stmts = ab_stmts;
        ab->count = 1;
        arm->block = ab;
      }
      mst->as.match_stmt.arms = arms;
      mst->as.match_stmt.n_arms = d->n_vars;
      LangStmt **b_stmts = (LangStmt **)m_alloc(m, sizeof(LangStmt *));
      if (b_stmts == NULL) {
        return;
      }
      b_stmts[0] = mst;
      body->stmts = b_stmts;
      body->count = 1;
      hf->as.fn.body = body;
    }
  }
  /* Pass 3: emit upcast converter functions (`dyn Sub` -> `dyn Super`). */
  for (size_t ui = 0; ui < m->n_upcasts && !m->failed; ui++) {
    DynTrait *src = &m->dyns[m->upcasts[ui].src_idx];
    DynTrait *dst = &m->dyns[m->upcasts[ui].dst_idx];
    if (src->n_vars == 0 || dst->n_vars == 0) {
      continue;
    }
    LangItem *uf = dyn_alloc_item(m);
    if (uf == NULL) {
      return;
    }
    uf->kind = LANG_ITEM_FN;
    uf->name = m->upcasts[ui].fn_name;
    LangParam *ps = (LangParam *)m_alloc(m, sizeof(LangParam));
    if (ps == NULL) {
      return;
    }
    memset(ps, 0, sizeof(*ps));
    ps[0].name = "self";
    ps[0].type = make_named_type(m, src->enum_name, (LangSpan){0});
    uf->as.fn.params = ps;
    uf->as.fn.n_params = 1;
    uf->as.fn.return_type = make_named_type(m, dst->enum_name, (LangSpan){0});
    LangBlock *body = (LangBlock *)m_alloc(m, sizeof(LangBlock));
    LangStmt *mst = (LangStmt *)m_alloc(m, sizeof(LangStmt));
    LangExpr *scrut = (LangExpr *)m_alloc(m, sizeof(LangExpr));
    LangMatchArm *arms =
        (LangMatchArm *)m_alloc(m, sizeof(LangMatchArm) * src->n_vars);
    if (body == NULL || mst == NULL || scrut == NULL || arms == NULL) {
      return;
    }
    memset(body, 0, sizeof(*body));
    memset(mst, 0, sizeof(*mst));
    memset(scrut, 0, sizeof(*scrut));
    memset(arms, 0, sizeof(LangMatchArm) * src->n_vars);
    scrut->kind = LANG_EXPR_IDENT;
    scrut->as.ident.name = "self";
    mst->kind = LANG_STMT_MATCH;
    mst->as.match_stmt.scrutinee = scrut;
    for (size_t vi = 0; vi < src->n_vars; vi++) {
      const char *dst_vname = NULL;
      for (size_t k = 0; k < dst->n_vars; k++) {
        if (mono_type_keys_equal(dst->vars[k].type, src->vars[vi].type)) {
          dst_vname = dst->vars[k].vname;
          break;
        }
      }
      if (dst_vname == NULL) {
        m->failed = 1;
        return;
      }
      LangMatchArm *arm = &arms[vi];
      arm->pattern.kind = LANG_PAT_PATH;
      const char **pp = (const char **)m_alloc(m, 2u * sizeof(const char *));
      if (pp == NULL) {
        return;
      }
      pp[0] = src->enum_name;
      pp[1] = src->vars[vi].vname;
      arm->pattern.path.parts = pp;
      arm->pattern.path.count = 2;
      arm->pattern.subpatterns = (LangPattern *)m_alloc(m, sizeof(LangPattern));
      if (arm->pattern.subpatterns == NULL) {
        return;
      }
      memset(arm->pattern.subpatterns, 0, sizeof(LangPattern));
      arm->pattern.subpatterns[0].kind = LANG_PAT_IDENT;
      arm->pattern.subpatterns[0].name = "__dyn_v";
      arm->pattern.n_subpatterns = 1;

      LangBlock *ab = (LangBlock *)m_alloc(m, sizeof(LangBlock));
      LangStmt *rst = (LangStmt *)m_alloc(m, sizeof(LangStmt));
      LangExpr *call = (LangExpr *)m_alloc(m, sizeof(LangExpr));
      LangExpr *callee = (LangExpr *)m_alloc(m, sizeof(LangExpr));
      LangExpr *arg = (LangExpr *)m_alloc(m, sizeof(LangExpr));
      LangExpr **cargs = (LangExpr **)m_alloc(m, sizeof(LangExpr *));
      const char **dp = (const char **)m_alloc(m, 2u * sizeof(const char *));
      LangStmt **ab_stmts = (LangStmt **)m_alloc(m, sizeof(LangStmt *));
      if (ab == NULL || rst == NULL || call == NULL || callee == NULL ||
          arg == NULL || cargs == NULL || dp == NULL || ab_stmts == NULL) {
        return;
      }
      memset(ab, 0, sizeof(*ab));
      memset(rst, 0, sizeof(*rst));
      memset(call, 0, sizeof(*call));
      memset(callee, 0, sizeof(*callee));
      memset(arg, 0, sizeof(*arg));
      dp[0] = dst->enum_name;
      dp[1] = dst_vname;
      callee->kind = LANG_EXPR_PATH;
      callee->as.path.path.parts = dp;
      callee->as.path.path.count = 2;
      arg->kind = LANG_EXPR_IDENT;
      arg->as.ident.name = "__dyn_v";
      cargs[0] = arg;
      call->kind = LANG_EXPR_CALL;
      call->as.call.callee = callee;
      call->as.call.args = cargs;
      call->as.call.n_args = 1;
      rst->kind = LANG_STMT_RETURN;
      rst->as.return_stmt.value = call;
      ab_stmts[0] = rst;
      ab->stmts = ab_stmts;
      ab->count = 1;
      arm->block = ab;
    }
    mst->as.match_stmt.arms = arms;
    mst->as.match_stmt.n_arms = src->n_vars;
    LangStmt **b_stmts = (LangStmt **)m_alloc(m, sizeof(LangStmt *));
    if (b_stmts == NULL) {
      return;
    }
    b_stmts[0] = mst;
    body->stmts = b_stmts;
    body->count = 1;
    uf->as.fn.body = body;
  }
}


/* Resolve a named type to a concrete generic instance, creating it when the
 * type still carries template generic arguments. Returns the concrete item
 * and (via out_mi) the instance record. */
static LangItem *resolve_generic_type(Mono *m, const LangType *t,
                                      MonoInst **out_mi) {
  if (out_mi != NULL) {
    *out_mi = NULL;
  }
  if (t == NULL || t->kind != LANG_TYPE_NAMED || t->path.count == 0 ||
      t->path.parts == NULL) {
    return NULL;
  }
  const char *name = t->path.parts[t->path.count - 1u];
  if (name == NULL) {
    return NULL;
  }
  MonoInst *existing = find_inst_by_name(m, name);
  if (existing != NULL) {
    if (out_mi != NULL) {
      *out_mi = existing;
    }
    return existing->inst;
  }
  LangItem *tmpl = NULL;
  if (t->path.count == 1) {
    tmpl = find_orig_item_mut(m, LANG_ITEM_STRUCT, name);
    if (tmpl == NULL) {
      tmpl = find_orig_item_mut(m, LANG_ITEM_ENUM, name);
    }
  }
  if (tmpl == NULL || tmpl->n_generics == 0 ||
      tmpl->n_generics != t->n_generic_args) {
    return NULL;
  }
  LangType **args = (LangType **)malloc(sizeof(LangType *) *
                                        t->n_generic_args);
  if (args == NULL) {
    m->failed = 1;
    return NULL;
  }
  for (size_t i = 0; i < t->n_generic_args; i++) {
    args[i] = map_type(m, t->generic_args[i]);
  }
  LangItem *inst = instantiate(m, tmpl, args, t->n_generic_args,
                               t->span);
  free(args);
  if (inst != NULL && out_mi != NULL) {
    *out_mi = find_inst_by_name(m, inst->name);
  }
  return inst;
}

/* ---- deep cloning with type substitution ------------------------------- */

static const char *mono_resolve_assoc_type_name(Mono *m, const LangItem *owner,
                                                LangType **args, size_t n_args,
                                                const char *gname,
                                                const char *assoc) {
  if (m == NULL || owner == NULL || gname == NULL || assoc == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < owner->n_generics && i < n_args; i++) {
    if (owner->generics[i].name != NULL &&
        strcmp(owner->generics[i].name, gname) == 0 && args[i] != NULL) {
      LangType *res = mono_resolve_assoc_projection(
          m, owner, &owner->generics[i], assoc, args[i], args, n_args, 0);
      if (res == NULL) {
        return NULL;
      }
      res = map_type(m, res);
      if (res != NULL && res->kind == LANG_TYPE_NAMED && res->path.count > 0 &&
          res->path.parts != NULL) {
        return res->path.parts[res->path.count - 1u];
      }
      return NULL;
    }
  }
  return NULL;
}

static LangPattern *clone_pattern(Mono *m, const LangPattern *p,
                                  const LangItem *owner, LangType **args,
                                  size_t n_args) {
  if (p == NULL) {
    return NULL;
  }
  LangPattern *np = (LangPattern *)m_alloc(m, sizeof(LangPattern));
  if (np == NULL) {
    return NULL;
  }
  *np = *p;
  np->path = clone_path(m, &p->path);
  if (np->kind == LANG_PAT_PATH && np->path.parts != NULL && owner != NULL) {
    if (np->path.count == 3 && np->path.parts[0] != NULL &&
        np->path.parts[1] != NULL && np->path.parts[2] != NULL) {
      const char *resolved = mono_resolve_assoc_type_name(
          m, owner, args, n_args, np->path.parts[0], np->path.parts[1]);
      if (resolved != NULL) {
        const char **parts =
            (const char **)m_alloc(m, 2u * sizeof(const char *));
        if (parts == NULL) {
          return NULL;
        }
        parts[0] = resolved;
        parts[1] = np->path.parts[2];
        np->path.parts = parts;
        np->path.count = 2;
      }
    } else if (np->path.count == 2 && np->path.parts[0] != NULL &&
               np->path.parts[1] != NULL) {
      const char *resolved = mono_resolve_assoc_type_name(
          m, owner, args, n_args, np->path.parts[0], np->path.parts[1]);
      if (resolved != NULL) {
        np->kind = LANG_PAT_STRUCT;
        np->name = resolved;
        np->path.parts = NULL;
        np->path.count = 0;
      }
    }
  }
  if (p->n_subpatterns > 0 && p->subpatterns != NULL) {
    LangPattern *subs =
        (LangPattern *)m_alloc(m, sizeof(LangPattern) * p->n_subpatterns);
    if (subs == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < p->n_subpatterns; i++) {
      LangPattern *cs =
          clone_pattern(m, &p->subpatterns[i], owner, args, n_args);
      if (cs == NULL) {
        return NULL;
      }
      subs[i] = *cs;
    }
    np->subpatterns = subs;
  }
  return np;
}

static LangExpr *clone_expr(Mono *m, const LangExpr *e, const LangItem *owner,
                            LangType **args, size_t n_args) {
  if (e == NULL) {
    return NULL;
  }
  LangExpr *ne = (LangExpr *)m_alloc(m, sizeof(LangExpr));
  if (ne == NULL) {
    return NULL;
  }
  *ne = *e;
  ne->type = subst_type(m, e->type, owner, args, n_args, 0);
  ne->dyn_coerce = subst_type(m, e->dyn_coerce, owner, args, n_args, 0);
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
      break;
    case LANG_EXPR_PATH:
      ne->as.path.path = clone_path(m, &e->as.path.path);
      if (owner != NULL && ne->as.path.path.count == 3 &&
          ne->as.path.path.parts != NULL &&
          ne->as.path.path.parts[0] != NULL &&
          ne->as.path.path.parts[1] != NULL &&
          ne->as.path.path.parts[2] != NULL) {
        const char *resolved = mono_resolve_assoc_type_name(
            m, owner, args, n_args, ne->as.path.path.parts[0],
            ne->as.path.path.parts[1]);
        if (resolved != NULL) {
          const char **parts =
              (const char **)m_alloc(m, 2u * sizeof(const char *));
          if (parts == NULL) {
            return NULL;
          }
          parts[0] = resolved;
          parts[1] = ne->as.path.path.parts[2];
          ne->as.path.path.parts = parts;
          ne->as.path.path.count = 2;
        }
      }
      break;
    case LANG_EXPR_UNARY:
      ne->as.unary.operand =
          clone_expr(m, e->as.unary.operand, owner, args, n_args);
      break;
    case LANG_EXPR_BINARY:
      ne->as.binary.lhs =
          clone_expr(m, e->as.binary.lhs, owner, args, n_args);
      ne->as.binary.rhs =
          clone_expr(m, e->as.binary.rhs, owner, args, n_args);
      break;
    case LANG_EXPR_ASSIGN:
      ne->as.assign.target =
          clone_expr(m, e->as.assign.target, owner, args, n_args);
      ne->as.assign.value =
          clone_expr(m, e->as.assign.value, owner, args, n_args);
      break;
    case LANG_EXPR_CALL: {
      ne->as.call.callee =
          clone_expr(m, e->as.call.callee, owner, args, n_args);
      if (e->as.call.method_trait != NULL) {
        ne->as.call.method_trait = m_strdup(m, e->as.call.method_trait);
      }
      if (e->as.call.n_method_trait_args > 0 &&
          e->as.call.method_trait_args != NULL) {
        LangType **mta = (LangType **)m_alloc(
            m, sizeof(LangType *) * e->as.call.n_method_trait_args);
        if (mta == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < e->as.call.n_method_trait_args; i++) {
          mta[i] = subst_type(m, e->as.call.method_trait_args[i], owner, args,
                              n_args, 0);
        }
        ne->as.call.method_trait_args = mta;
        ne->as.call.n_method_trait_args = e->as.call.n_method_trait_args;
      }
      /* Rewrite `U::Out(args...)` struct constructor calls when `U::Out`
       * resolves to a concrete struct name. */
      if (owner != NULL && ne->as.call.callee != NULL &&
          ne->as.call.callee->kind == LANG_EXPR_PATH &&
          ne->as.call.callee->as.path.path.count == 2 &&
          ne->as.call.callee->as.path.path.parts != NULL &&
          ne->as.call.callee->as.path.path.parts[0] != NULL &&
          ne->as.call.callee->as.path.path.parts[1] != NULL) {
        const char *resolved = mono_resolve_assoc_type_name(
            m, owner, args, n_args, ne->as.call.callee->as.path.path.parts[0],
            ne->as.call.callee->as.path.path.parts[1]);
        if (resolved != NULL) {
          LangSpan csp = ne->as.call.callee->span;
          memset(ne->as.call.callee, 0, sizeof(LangExpr));
          ne->as.call.callee->kind = LANG_EXPR_IDENT;
          ne->as.call.callee->span = csp;
          ne->as.call.callee->as.ident.name = resolved;
        }
      }
      if (e->as.call.n_type_args > 0 && e->as.call.type_args != NULL) {
        LangType **ta = (LangType **)m_alloc(
            m, sizeof(LangType *) * e->as.call.n_type_args);
        if (ta == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < e->as.call.n_type_args; i++) {
          ta[i] = subst_type(m, e->as.call.type_args[i], owner, args, n_args,
                             0);
        }
        ne->as.call.type_args = ta;
      }
      if (e->as.call.n_args > 0 && e->as.call.args != NULL) {
        LangExpr **as = (LangExpr **)m_alloc(
            m, sizeof(LangExpr *) * e->as.call.n_args);
        if (as == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < e->as.call.n_args; i++) {
          as[i] = clone_expr(m, e->as.call.args[i], owner, args, n_args);
        }
        ne->as.call.args = as;
      }
      break;
    }
    case LANG_EXPR_INDEX:
      ne->as.index.base =
          clone_expr(m, e->as.index.base, owner, args, n_args);
      ne->as.index.index =
          clone_expr(m, e->as.index.index, owner, args, n_args);
      break;
    case LANG_EXPR_FIELD:
      ne->as.field.base =
          clone_expr(m, e->as.field.base, owner, args, n_args);
      break;
    case LANG_EXPR_ARRAY:
      if (e->as.array.count > 0 && e->as.array.elems != NULL) {
        LangExpr **els = (LangExpr **)m_alloc(
            m, sizeof(LangExpr *) * e->as.array.count);
        if (els == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < e->as.array.count; i++) {
          els[i] = clone_expr(m, e->as.array.elems[i], owner, args, n_args);
        }
        ne->as.array.elems = els;
      }
      break;
    case LANG_EXPR_TUPLE:
      if (e->as.tuple.count > 0 && e->as.tuple.elems != NULL) {
        LangExpr **els = (LangExpr **)m_alloc(
            m, sizeof(LangExpr *) * e->as.tuple.count);
        if (els == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < e->as.tuple.count; i++) {
          els[i] = clone_expr(m, e->as.tuple.elems[i], owner, args, n_args);
        }
        ne->as.tuple.elems = els;
      }
      break;
    case LANG_EXPR_BLOCK:
      ne->as.block.block =
          clone_block(m, e->as.block.block, owner, args, n_args);
      break;
    case LANG_EXPR_CAST:
      ne->as.cast.operand =
          clone_expr(m, e->as.cast.operand, owner, args, n_args);
      ne->as.cast.type =
          subst_type(m, e->as.cast.type, owner, args, n_args, 0);
      break;
    case LANG_EXPR_TRY:
      ne->as.try_expr.operand =
          clone_expr(m, e->as.try_expr.operand, owner, args, n_args);
      break;
    case LANG_EXPR_COALESCE:
      ne->as.coalesce.lhs =
          clone_expr(m, e->as.coalesce.lhs, owner, args, n_args);
      ne->as.coalesce.rhs =
          clone_expr(m, e->as.coalesce.rhs, owner, args, n_args);
      break;
    case LANG_EXPR_SPAWN:
      ne->as.spawn.call =
          clone_expr(m, e->as.spawn.call, owner, args, n_args);
      ne->as.spawn.delay =
          clone_expr(m, e->as.spawn.delay, owner, args, n_args);
      break;
    case LANG_EXPR_TIMER:
      ne->as.timer.call =
          clone_expr(m, e->as.timer.call, owner, args, n_args);
      break;
  }
  return ne;
}

static LangStmt *clone_stmt(Mono *m, const LangStmt *st, const LangItem *owner,
                            LangType **args, size_t n_args) {
  if (st == NULL) {
    return NULL;
  }
  LangStmt *ns = (LangStmt *)m_alloc(m, sizeof(LangStmt));
  if (ns == NULL) {
    return NULL;
  }
  *ns = *st;
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      ns->as.local.type =
          subst_type(m, st->as.local.type, owner, args, n_args, 0);
      ns->as.local.init =
          clone_expr(m, st->as.local.init, owner, args, n_args);
      break;
    case LANG_STMT_EXPR:
      ns->as.expr_stmt.expr =
          clone_expr(m, st->as.expr_stmt.expr, owner, args, n_args);
      break;
    case LANG_STMT_IF:
      ns->as.if_stmt.cond =
          clone_expr(m, st->as.if_stmt.cond, owner, args, n_args);
      ns->as.if_stmt.then_block =
          clone_block(m, st->as.if_stmt.then_block, owner, args, n_args);
      ns->as.if_stmt.else_if =
          clone_stmt(m, st->as.if_stmt.else_if, owner, args, n_args);
      ns->as.if_stmt.else_block =
          clone_block(m, st->as.if_stmt.else_block, owner, args, n_args);
      break;
    case LANG_STMT_WHILE:
      ns->as.while_stmt.cond =
          clone_expr(m, st->as.while_stmt.cond, owner, args, n_args);
      ns->as.while_stmt.body =
          clone_block(m, st->as.while_stmt.body, owner, args, n_args);
      break;
    case LANG_STMT_FOR:
      ns->as.for_stmt.iter =
          clone_expr(m, st->as.for_stmt.iter, owner, args, n_args);
      ns->as.for_stmt.body =
          clone_block(m, st->as.for_stmt.body, owner, args, n_args);
      break;
    case LANG_STMT_LOOP:
      ns->as.loop_stmt.body =
          clone_block(m, st->as.loop_stmt.body, owner, args, n_args);
      break;
    case LANG_STMT_RETURN:
      ns->as.return_stmt.value =
          clone_expr(m, st->as.return_stmt.value, owner, args, n_args);
      break;
    case LANG_STMT_DEFER:
      ns->as.defer_stmt.body =
          clone_block(m, st->as.defer_stmt.body, owner, args, n_args);
      break;
    case LANG_STMT_MATCH:
      ns->as.match_stmt.scrutinee =
          clone_expr(m, st->as.match_stmt.scrutinee, owner, args, n_args);
      if (st->as.match_stmt.n_arms > 0 && st->as.match_stmt.arms != NULL) {
        LangMatchArm *arms = (LangMatchArm *)m_alloc(
            m, sizeof(LangMatchArm) * st->as.match_stmt.n_arms);
        if (arms == NULL) {
          return NULL;
        }
        for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
          const LangMatchArm *src = &st->as.match_stmt.arms[i];
          arms[i] = *src;
          arms[i].pattern = *clone_pattern(m, &src->pattern, owner, args,
                                           n_args);
          arms[i].guard =
              clone_expr(m, src->guard, owner, args, n_args);
          arms[i].block =
              clone_block(m, src->block, owner, args, n_args);
          arms[i].expr = clone_expr(m, src->expr, owner, args, n_args);
        }
        ns->as.match_stmt.arms = arms;
      }
      break;
    case LANG_STMT_UNCHECKED:
      ns->as.unchecked_stmt.requires =
          clone_expr(m, st->as.unchecked_stmt.requires, owner, args, n_args);
      ns->as.unchecked_stmt.body =
          clone_block(m, st->as.unchecked_stmt.body, owner, args, n_args);
      break;
    case LANG_STMT_SCOPE:
      ns->as.scope_stmt.body =
          clone_block(m, st->as.scope_stmt.body, owner, args, n_args);
      break;
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      break;
  }
  return ns;
}

static LangBlock *clone_block(Mono *m, const LangBlock *b,
                              const LangItem *owner, LangType **args,
                              size_t n_args) {
  if (b == NULL) {
    return NULL;
  }
  LangBlock *nb = (LangBlock *)m_alloc(m, sizeof(LangBlock));
  if (nb == NULL) {
    return NULL;
  }
  nb->span = b->span;
  nb->count = b->count;
  nb->stmts = NULL;
  if (b->count > 0 && b->stmts != NULL) {
    LangStmt **stmts =
        (LangStmt **)m_alloc(m, sizeof(LangStmt *) * b->count);
    if (stmts == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < b->count; i++) {
      stmts[i] = clone_stmt(m, b->stmts[i], owner, args, n_args);
    }
    nb->stmts = stmts;
  }
  return nb;
}

static void mono_trait_default_owner(LangItem *synth,
                                     const LangItem *trait,
                                     const LangItem *impl) {
  memset(synth, 0, sizeof(*synth));
  synth->kind = LANG_ITEM_TRAIT;
  synth->generics = trait->generics;
  synth->n_generics = trait->n_generics;
  synth->as.methods.assoc = impl->as.methods.assoc;
  synth->as.methods.n_assoc = impl->as.methods.n_assoc;
}

/* Deep-clone a trait default-method body into the module arena, substituting
 * the trait's generic parameters and associated-type names with the impl's
 * trait arguments and associated-type bindings. */
static LangBlock *clone_trait_default_block(Mono *m, const LangBlock *b,
                                            const LangItem *trait,
                                            const LangItem *impl) {
  if (m == NULL || b == NULL || trait == NULL || impl == NULL) {
    return NULL;
  }
  LangItem synth;
  mono_trait_default_owner(&synth, trait, impl);
  return clone_block(m, b, &synth, impl->as.methods.trait_args,
                     impl->as.methods.n_trait_args);
}

LangBlock *lang_mono_clone_trait_default_block(LangModule *module,
                                               const LangBlock *b,
                                               const LangItem *trait,
                                               const LangItem *impl) {
  if (module == NULL || b == NULL || trait == NULL || impl == NULL) {
    return NULL;
  }
  Mono m;
  memset(&m, 0, sizeof(m));
  m.mod = module;
  return clone_trait_default_block(&m, b, trait, impl);
}

/* ---- instantiation ----------------------------------------------------- */

static LangItem *instantiate(Mono *m, LangItem *tmpl, LangType **args,
                             size_t n_args, LangSpan span) {
  if (m->failed || tmpl == NULL || tmpl->name == NULL ||
      tmpl->n_generics != n_args) {
    return NULL;
  }
  if (!check_generic_bounds(m, tmpl, args, n_args, span)) {
    return NULL;
  }
  StrBuf key;
  memset(&key, 0, sizeof(key));
  sb_puts(&key, tmpl->name);
  for (size_t i = 0; i < n_args; i++) {
    sb_putc(&key, ';');
    type_key_into(&key, args[i]);
  }
  if (key.oom || key.data == NULL) {
    sb_free(&key);
    m->failed = 1;
    return NULL;
  }
  MonoInst *found = find_inst_by_tmpl(m, tmpl, key.data);
  if (found != NULL) {
    sb_free(&key);
    return found->inst;
  }
  if (m->n_insts > 2048u || m->item_depth > 256u) {
    sb_free(&key);
    m_error(m, span, "E0201", "generic instantiation limit exceeded for '%s'",
            tmpl->name);
    return NULL;
  }
  const char *kdup = m_strdup(m, key.data);
  sb_free(&key);
  if (kdup == NULL) {
    return NULL;
  }
  /* Mangle to a deterministic identifier safe for native symbols. */
  StrBuf mangled;
  memset(&mangled, 0, sizeof(mangled));
  sb_puts(&mangled, tmpl->name);
  sb_puts(&mangled, "__mono_");
  for (const unsigned char *p = (const unsigned char *)kdup; *p != 0; p++) {
    char hex[3];
    (void)snprintf(hex, sizeof(hex), "%02x", (unsigned)*p);
    sb_puts(&mangled, hex);
  }
  if (mangled.oom || mangled.data == NULL) {
    sb_free(&mangled);
    m->failed = 1;
    return NULL;
  }
  const char *name = m_strdup(m, mangled.data);
  sb_free(&mangled);
  if (name == NULL) {
    return NULL;
  }
  LangItem *inst = (LangItem *)m_alloc(m, sizeof(LangItem));
  if (inst == NULL) {
    return NULL;
  }
  memset(inst, 0, sizeof(*inst));
  inst->kind = tmpl->kind;
  inst->span = tmpl->span;
  inst->name_span = tmpl->name_span;
  inst->name = name;
  inst->src_path = tmpl->src_path;
  inst->is_mono_instance = 1;
  inst->is_pub = tmpl->is_pub;
  inst->is_linear = tmpl->is_linear;
  inst->is_copy = tmpl->is_copy;
  inst->repr_c = tmpl->repr_c;
  inst->repr_tag_name = tmpl->repr_tag_name;
  inst->repr_span = tmpl->repr_span;
  inst->repr_tag_span = tmpl->repr_tag_span;
  inst->repr_c_tag = tmpl->repr_c_tag;
  inst->derive_copy = tmpl->derive_copy;
  inst->derive_eq = tmpl->derive_eq;
  inst->derive_copy_span = tmpl->derive_copy_span;
  inst->derive_eq_span = tmpl->derive_eq_span;
  inst->n_generics = 0;

  if (m->n_insts == m->cap_insts) {
    size_t nc = m->cap_insts == 0 ? 16u : m->cap_insts * 2u;
    MonoInst *grown =
        (MonoInst *)realloc(m->insts, nc * sizeof(MonoInst));
    if (grown == NULL) {
      m->failed = 1;
      return NULL;
    }
    m->insts = grown;
    m->cap_insts = nc;
  }
  LangType **argcopy = NULL;
  if (n_args > 0) {
    argcopy = (LangType **)m_alloc(m, sizeof(LangType *) * n_args);
    if (argcopy == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < n_args; i++) {
      argcopy[i] = args[i];
    }
  }
  MonoInst *mi = &m->insts[m->n_insts++];
  mi->tmpl = tmpl;
  mi->inst = inst;
  mi->args = argcopy;
  mi->n_args = n_args;
  mi->key = kdup;
  mi->name = name;

  if (m->n_new == m->cap_new) {
    size_t nc = m->cap_new == 0 ? 16u : m->cap_new * 2u;
    LangItem **grown =
        (LangItem **)realloc(m->new_items, nc * sizeof(LangItem *));
    if (grown == NULL) {
      m->failed = 1;
      return NULL;
    }
    m->new_items = grown;
    m->cap_new = nc;
  }
  m->new_items[m->n_new++] = inst;

  m->item_depth++;
  switch (tmpl->kind) {
    case LANG_ITEM_STRUCT: {
      size_t nf = tmpl->as.struct_decl.n_fields;
      LangField *fields = NULL;
      if (nf > 0) {
        fields = (LangField *)m_alloc(m, sizeof(LangField) * nf);
        if (fields == NULL) {
          m->item_depth--;
          return NULL;
        }
        for (size_t i = 0; i < nf; i++) {
          fields[i] = tmpl->as.struct_decl.fields[i];
          fields[i].type = subst_type(m, fields[i].type, tmpl, argcopy,
                                      n_args, 0);
        }
      }
      inst->as.struct_decl.fields = fields;
      inst->as.struct_decl.n_fields = nf;
      break;
    }
    case LANG_ITEM_ENUM: {
      size_t nv = tmpl->as.enum_decl.n_variants;
      LangVariant *vars = NULL;
      if (nv > 0) {
        vars = (LangVariant *)m_alloc(m, sizeof(LangVariant) * nv);
        if (vars == NULL) {
          m->item_depth--;
          return NULL;
        }
        for (size_t i = 0; i < nv; i++) {
          const LangVariant *src = &tmpl->as.enum_decl.variants[i];
          vars[i] = *src;
          if (src->n_payload > 0) {
            LangType **pl = (LangType **)m_alloc(
                m, sizeof(LangType *) * src->n_payload);
            if (pl == NULL) {
              m->item_depth--;
              return NULL;
            }
            for (size_t j = 0; j < src->n_payload; j++) {
              pl[j] = subst_type(m, src->payload[j], tmpl, argcopy, n_args,
                                 0);
            }
            vars[i].payload = pl;
          }
        }
      }
      inst->as.enum_decl.variants = vars;
      inst->as.enum_decl.n_variants = nv;
      break;
    }
    case LANG_ITEM_FN: {
      size_t np = tmpl->as.fn.n_params;
      LangParam *params = NULL;
      if (np > 0) {
        params = (LangParam *)m_alloc(m, sizeof(LangParam) * np);
        if (params == NULL) {
          m->item_depth--;
          return NULL;
        }
        for (size_t i = 0; i < np; i++) {
          params[i] = tmpl->as.fn.params[i];
          params[i].type = subst_type(m, params[i].type, tmpl, argcopy,
                                      n_args, 0);
        }
      }
      inst->as.fn.params = params;
      inst->as.fn.n_params = np;
      inst->as.fn.return_type =
          subst_type(m, tmpl->as.fn.return_type, tmpl, argcopy, n_args, 0);
      inst->as.fn.needs = tmpl->as.fn.needs;
      inst->as.fn.n_needs = tmpl->as.fn.n_needs;
      inst->as.fn.provides = tmpl->as.fn.provides;
      inst->as.fn.n_provides = tmpl->as.fn.n_provides;
      inst->as.fn.n_contracts = tmpl->as.fn.n_contracts;
      if (tmpl->as.fn.n_contracts > 0 && tmpl->as.fn.contracts != NULL) {
        LangContractClause *cs = (LangContractClause *)m_alloc(
            m, sizeof(LangContractClause) * tmpl->as.fn.n_contracts);
        if (cs == NULL) {
          m->item_depth--;
          return NULL;
        }
        for (size_t i = 0; i < tmpl->as.fn.n_contracts; i++) {
          cs[i] = tmpl->as.fn.contracts[i];
          cs[i].expr = clone_expr(m, cs[i].expr, tmpl, argcopy, n_args);
        }
        inst->as.fn.contracts = cs;
      }
      inst->as.fn.body =
          clone_block(m, tmpl->as.fn.body, tmpl, argcopy, n_args);
      break;
    }
    case LANG_ITEM_IMPL: {
      /* Preserve the trait name so dispatch/coherence/From lookups work. */
      inst->name = tmpl->name;
      inst->as.methods.for_type =
          subst_type(m, tmpl->as.methods.for_type, tmpl, argcopy, n_args, 0);
      inst->is_linear = tmpl->is_linear;
      inst->is_copy = tmpl->is_copy;
      inst->as.methods.is_unchecked = tmpl->as.methods.is_unchecked;
      inst->as.methods.unchecked_reason = tmpl->as.methods.unchecked_reason;
      inst->as.methods.unchecked_span = tmpl->as.methods.unchecked_span;
      inst->as.methods.unchecked_requires =
          clone_expr(m, tmpl->as.methods.unchecked_requires, tmpl, argcopy,
                     n_args);
      if (tmpl->as.methods.n_trait_args > 0) {
        LangType **tas = (LangType **)m_alloc(
            m, sizeof(LangType *) * tmpl->as.methods.n_trait_args);
        if (tas == NULL) {
          m->item_depth--;
          return NULL;
        }
        for (size_t i = 0; i < tmpl->as.methods.n_trait_args; i++) {
          tas[i] = subst_type(m, tmpl->as.methods.trait_args[i], tmpl,
                              argcopy, n_args, 0);
        }
        inst->as.methods.trait_args = tas;
        inst->as.methods.n_trait_args = tmpl->as.methods.n_trait_args;
      }
      if (tmpl->as.methods.n_assoc > 0) {
        LangAssocType *as = (LangAssocType *)m_alloc(
            m, sizeof(LangAssocType) * tmpl->as.methods.n_assoc);
        if (as == NULL) {
          m->item_depth--;
          return NULL;
        }
        for (size_t i = 0; i < tmpl->as.methods.n_assoc; i++) {
          as[i] = tmpl->as.methods.assoc[i];
          if (as[i].type != NULL) {
            as[i].type = subst_type(m, as[i].type, tmpl, argcopy, n_args, 0);
          }
        }
        inst->as.methods.assoc = as;
        inst->as.methods.n_assoc = tmpl->as.methods.n_assoc;
      }
      size_t nmeth = tmpl->as.methods.n_methods;
      LangItem **methods = NULL;
      size_t n_kept = 0;
      if (nmeth > 0) {
        methods = (LangItem **)m_alloc(m, sizeof(LangItem *) * nmeth);
        if (methods == NULL) {
          m->item_depth--;
          return NULL;
        }
        for (size_t i = 0; i < nmeth; i++) {
          LangItem *src = tmpl->as.methods.methods[i];
          if (src == NULL || src->kind != LANG_ITEM_FN ||
              src->n_generics > 0) {
            continue; /* generic methods are specialized per call site */
          }
          LangItem *cm = (LangItem *)m_alloc(m, sizeof(LangItem));
          if (cm == NULL) {
            m->item_depth--;
            return NULL;
          }
          *cm = *src;
          if (src->as.fn.n_params > 0) {
            LangParam *ps = (LangParam *)m_alloc(
                m, sizeof(LangParam) * src->as.fn.n_params);
            if (ps == NULL) {
              m->item_depth--;
              return NULL;
            }
            for (size_t p = 0; p < src->as.fn.n_params; p++) {
              ps[p] = src->as.fn.params[p];
              ps[p].type = subst_type(m, ps[p].type, tmpl, argcopy, n_args, 0);
            }
            cm->as.fn.params = ps;
          }
          cm->as.fn.return_type = subst_type(m, src->as.fn.return_type, tmpl,
                                             argcopy, n_args, 0);
          cm->as.fn.body =
              clone_block(m, src->as.fn.body, tmpl, argcopy, n_args);
          methods[n_kept++] = cm;
        }
      }
      inst->as.methods.methods = methods;
      inst->as.methods.n_methods = n_kept;
      break;
    }
    default:
      m_error(m, span, "E0201", "generic item '%s' cannot be instantiated",
              tmpl->name);
      break;
  }
  m->item_depth--;
  return inst;
}

/* ---- generic impl instantiation helpers ------------------------------- */

static int mono_type_keys_equal(const LangType *a, const LangType *b) {
  char *ka = type_key(a);
  char *kb = type_key(b);
  int eq = ka != NULL && kb != NULL && strcmp(ka, kb) == 0;
  free(ka);
  free(kb);
  return eq;
}

/* Instantiate a generic impl/method pair as a standalone concrete function
 * with an explicit leading `self` parameter. The call site is rewritten into
 * a direct call so multiple specializations of a generic method on the same
 * receiver never collide at hidden-impl dispatch. */
static LangItem *mono_instantiate_impl_method(Mono *m, LangItem *impl,
                                              size_t impl_idx,
                                              LangItem *mi, size_t mi_idx,
                                              LangType **iargs, size_t ni,
                                              LangType **margs, size_t nm) {
  if (m->failed || impl == NULL || mi == NULL) {
    return NULL;
  }
  LangSpan span = mi->span;
  if (!check_generic_bounds(m, impl, iargs, ni, span) ||
      !check_generic_bounds(m, mi, margs, nm, span)) {
    return NULL;
  }
  size_t total = ni + nm;
  StrBuf key;
  memset(&key, 0, sizeof(key));
  sb_puts(&key, "implfn;");
  char idxbuf[64];
  (void)snprintf(idxbuf, sizeof(idxbuf), "%zu;%zu;", impl_idx, mi_idx);
  sb_puts(&key, idxbuf);
  for (size_t i = 0; i < ni; i++) {
    type_key_into(&key, iargs[i]);
    sb_putc(&key, ',');
  }
  sb_putc(&key, '|');
  for (size_t i = 0; i < nm; i++) {
    type_key_into(&key, margs[i]);
    sb_putc(&key, ',');
  }
  if (key.oom || key.data == NULL) {
    sb_free(&key);
    m->failed = 1;
    return NULL;
  }
  for (size_t i = 0; i < m->n_insts; i++) {
    if (m->insts[i].key != NULL && strcmp(m->insts[i].key, key.data) == 0) {
      LangItem *hit = m->insts[i].inst;
      sb_free(&key);
      return hit;
    }
  }
  if (m->n_insts > 2048u || m->item_depth > 256u) {
    sb_free(&key);
    m_error(m, span, "E0201", "generic instantiation limit exceeded");
    return NULL;
  }
  const char *kdup = m_strdup(m, key.data);
  StrBuf mangled;
  memset(&mangled, 0, sizeof(mangled));
  sb_puts(&mangled, "__lang_implfn_");
  char pre[80];
  (void)snprintf(pre, sizeof(pre), "%zu_%zu__mono_", impl_idx, mi_idx);
  sb_puts(&mangled, pre);
  for (const unsigned char *p = (const unsigned char *)key.data; *p != 0;
       p++) {
    char hex[3];
    (void)snprintf(hex, sizeof(hex), "%02x", (unsigned)*p);
    sb_puts(&mangled, hex);
  }
  sb_free(&key);
  if (kdup == NULL || mangled.oom || mangled.data == NULL) {
    sb_free(&mangled);
    m->failed = 1;
    return NULL;
  }
  const char *name = m_strdup(m, mangled.data);
  sb_free(&mangled);
  if (name == NULL) {
    return NULL;
  }
  LangItem *synth = (LangItem *)m_alloc(m, sizeof(LangItem));
  LangItem *inst = (LangItem *)m_alloc(m, sizeof(LangItem));
  LangGenericParam *gens = NULL;
  LangType **combined = NULL;
  if (synth == NULL || inst == NULL) {
    return NULL;
  }
  memset(synth, 0, sizeof(*synth));
  /* `synth` is only a substitution owner for clone_block/subst_type; mark it
   * as an impl-shaped owner so associated-type names resolve against `impl`. */
  synth->kind = LANG_ITEM_IMPL;
  synth->as.methods.assoc = impl->as.methods.assoc;
  synth->as.methods.n_assoc = impl->as.methods.n_assoc;
  if (total > 0) {
    gens = (LangGenericParam *)m_alloc(
        m, sizeof(LangGenericParam) * total);
    combined = (LangType **)m_alloc(m, sizeof(LangType *) * total);
    if (gens == NULL || combined == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < ni; i++) {
      gens[i] = impl->generics[i];
      combined[i] = iargs[i];
    }
    for (size_t i = 0; i < nm; i++) {
      gens[ni + i] = mi->generics[i];
      combined[ni + i] = margs[i];
    }
  }
  synth->generics = gens;
  synth->n_generics = total;

  memset(inst, 0, sizeof(*inst));
  inst->kind = LANG_ITEM_FN;
  inst->span = span;
  inst->name_span = mi->name_span;
  inst->name = name;
  inst->src_path = mi->src_path;
  inst->is_mono_instance = 1;
  inst->n_generics = 0;
  int has_self = mi->as.fn.n_params > 0 && mi->as.fn.params != NULL &&
                 mi->as.fn.params[0].name != NULL &&
                 strcmp(mi->as.fn.params[0].name, "self") == 0;
  size_t np = mi->as.fn.n_params + (has_self ? 0u : 1u);
  if (np > 0) {
    LangParam *ps = (LangParam *)m_alloc(m, sizeof(LangParam) * np);
    if (ps == NULL) {
      return NULL;
    }
    size_t out = 0;
    if (!has_self) {
      memset(&ps[0], 0, sizeof(ps[0]));
      ps[0].name = "self";
      ps[0].span = span;
      ps[0].type = subst_type(m, impl->as.methods.for_type, synth, combined,
                              total, 0);
      out = 1;
    }
    for (size_t p = 0; p < mi->as.fn.n_params; p++) {
      ps[out] = mi->as.fn.params[p];
      ps[out].type = subst_type(m, ps[out].type, synth, combined, total, 0);
      out++;
    }
    inst->as.fn.params = ps;
    inst->as.fn.n_params = out;
  }
  inst->as.fn.return_type = subst_type(m, mi->as.fn.return_type, synth,
                                       combined, total, 0);
  inst->as.fn.body = clone_block(m, mi->as.fn.body, synth, combined, total);

  if (m->n_insts == m->cap_insts) {
    size_t nc = m->cap_insts == 0 ? 16u : m->cap_insts * 2u;
    MonoInst *grown =
        (MonoInst *)realloc(m->insts, nc * sizeof(MonoInst));
    if (grown == NULL) {
      m->failed = 1;
      return NULL;
    }
    m->insts = grown;
    m->cap_insts = nc;
  }
  MonoInst *rec = &m->insts[m->n_insts++];
  rec->tmpl = synth;
  rec->inst = inst;
  rec->args = combined;
  rec->n_args = total;
  rec->key = kdup;
  rec->name = name;
  if (m->n_new == m->cap_new) {
    size_t nc = m->cap_new == 0 ? 16u : m->cap_new * 2u;
    LangItem **grown =
        (LangItem **)realloc(m->new_items, nc * sizeof(LangItem *));
    if (grown == NULL) {
      m->failed = 1;
      return NULL;
    }
    m->new_items = grown;
    m->cap_new = nc;
  }
  m->new_items[m->n_new++] = inst;
  return inst;
}

/* Resolve an enum type (possibly a monomorphized instance) to its template
 * and type arguments. */
static const LangItem *mono_enum_info(Mono *m, LangType *t,
                                      LangType ***out_args,
                                      size_t *out_n) {
  if (out_args != NULL) {
    *out_args = NULL;
  }
  if (out_n != NULL) {
    *out_n = 0;
  }
  if (t == NULL || t->kind != LANG_TYPE_NAMED || t->path.count == 0 ||
      t->path.parts == NULL) {
    return NULL;
  }
  const char *nm = t->path.parts[t->path.count - 1u];
  if (nm == NULL) {
    return NULL;
  }
  MonoInst *mi = find_inst_by_name(m, nm);
  if (mi != NULL && mi->tmpl != NULL && mi->tmpl->kind == LANG_ITEM_ENUM) {
    if (out_args != NULL) {
      *out_args = mi->args;
    }
    if (out_n != NULL) {
      *out_n = mi->n_args;
    }
    return mi->tmpl;
  }
  const LangItem *tmpl = find_enum_named(m, nm);
  if (tmpl == NULL || tmpl->kind != LANG_ITEM_ENUM) {
    return NULL;
  }
  if (tmpl->n_generics == 0) {
    return tmpl;
  }
  if (t->n_generic_args == tmpl->n_generics) {
    if (out_args != NULL) {
      *out_args = t->generic_args;
    }
    if (out_n != NULL) {
      *out_n = t->n_generic_args;
    }
    return tmpl;
  }
  return NULL;
}

static int mono_enum_err_type(Mono *m, LangType *t, LangType **out_err) {
  if (out_err != NULL) {
    *out_err = NULL;
  }
  LangType **eargs = NULL;
  size_t neargs = 0;
  const LangItem *etmpl = mono_enum_info(m, t, &eargs, &neargs);
  if (etmpl == NULL) {
    return 0;
  }
  LangTryShape sh;
  if (lang_enum_try_shape(etmpl, &sh) != LANG_TRY_ENUM_RESULT) {
    return 0;
  }
  if ((size_t)sh.err_variant >= etmpl->as.enum_decl.n_variants) {
    return 0;
  }
  const LangVariant *ev =
      &etmpl->as.enum_decl.variants[(size_t)sh.err_variant];
  if (ev->n_payload != 1 || ev->payload[0] == NULL) {
    return 0;
  }
  LangType *pt = ev->payload[0];
  if (eargs != NULL && neargs > 0) {
    pt = subst_type(m, pt, etmpl, eargs, neargs, 0);
  }
  if (out_err != NULL) {
    *out_err = pt;
  }
  return 1;
}

/* Ensure a concrete From impl exists for a generic `impl[T] From for Dst[T]`
 * conversion site before IR/VM/backend lowering. */
static void mono_ensure_generic_from(Mono *m, LangType *src, LangType *dst,
                                     LangSpan span) {
  if (m == NULL || m->failed || src == NULL || dst == NULL) {
    return;
  }
  if (mono_type_keys_equal(src, dst)) {
    return;
  }
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") != 0 || it->n_generics == 0) {
      continue;
    }
    size_t ni = it->n_generics;
    LangType **iargs = (LangType **)calloc(ni, sizeof(LangType *));
    if (iargs == NULL) {
      m->failed = 1;
      return;
    }
    int match = unify_template_type(m, it->as.methods.for_type, dst, it,
                                    iargs, ni);
    if (match) {
      for (size_t k = 0; k < ni; k++) {
        if (iargs[k] == NULL) {
          match = 0;
          break;
        }
      }
    }
    if (match) {
      for (size_t j = 0; j < it->as.methods.n_methods && match; j++) {
        LangItem *mm = it->as.methods.methods[j];
        if (mm == NULL || mm->kind != LANG_ITEM_FN || mm->name == NULL ||
            strcmp(mm->name, "from") != 0 || mm->as.fn.n_params != 1 ||
            mm->as.fn.body == NULL || mm->n_generics > 0) {
          continue;
        }
        LangType *pt = subst_type(m, mm->as.fn.params[0].type, it, iargs, ni,
                                  0);
        if (pt != NULL && mono_type_keys_equal(pt, src)) {
          (void)instantiate(m, it, iargs, ni, span);
          break;
        }
      }
    }
    free(iargs);
  }
}

/* ---- inference helpers ------------------------------------------------- */

static LangType *prim_type(Mono *m, LangTypeKind kind) {
  LangType *t = (LangType *)m_alloc(m, sizeof(LangType));
  if (t == NULL) {
    return NULL;
  }
  memset(t, 0, sizeof(*t));
  t->kind = kind;
  t->array_len = -1;
  return t;
}

static LangType *named_prim_type(Mono *m, const char *name) {
  return make_named_type(m, name, (LangSpan){0});
}

static LangType *env_lookup(Env *env, const char *name) {
  if (env == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = env->n; i > 0; i--) {
    if (env->items[i - 1u].name != NULL &&
        strcmp(env->items[i - 1u].name, name) == 0) {
      return env->items[i - 1u].type;
    }
  }
  return NULL;
}

static void env_push(Env *env, const char *name, LangType *type) {
  if (env == NULL || name == NULL) {
    return;
  }
  if (env->n == env->cap) {
    size_t nc = env->cap == 0 ? 32u : env->cap * 2u;
    EnvEntry *grown =
        (EnvEntry *)realloc(env->items, nc * sizeof(EnvEntry));
    if (grown == NULL) {
      return;
    }
    env->items = grown;
    env->cap = nc;
  }
  env->items[env->n].name = name;
  env->items[env->n].type = type;
  env->n++;
}

static int unify_template_type(Mono *m, const LangType *pat,
                               LangType *actual, const LangItem *owner,
                               LangType **targs, size_t n_targs) {
  if (pat == NULL || actual == NULL) {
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
        char *ka = type_key(targs[i]);
        char *kb = type_key(actual);
        int eq = ka != NULL && kb != NULL && strcmp(ka, kb) == 0;
        free(ka);
        free(kb);
        return eq;
      }
    }
  }
  if (pat->kind == LANG_TYPE_ARRAY && actual->kind == LANG_TYPE_ARRAY) {
    if (pat->array_len >= 0 && actual->array_len >= 0 &&
        pat->array_len != actual->array_len) {
      return 0;
    }
    return unify_template_type(m, pat->elem, actual->elem, owner, targs,
                               n_targs);
  }
  if (pat->kind == LANG_TYPE_NAMED && actual->kind == LANG_TYPE_NAMED) {
    char *kp = type_key(pat);
    char *ka = type_key(actual);
    int same = kp != NULL && ka != NULL && strcmp(kp, ka) == 0;
    free(kp);
    free(ka);
    if (same) {
      return 1;
    }
    if (pat->path.count == actual->path.count &&
        pat->n_generic_args == actual->n_generic_args &&
        pat->path.count > 0 && pat->path.parts != NULL &&
        actual->path.parts != NULL &&
        strcmp(pat->path.parts[pat->path.count - 1u],
               actual->path.parts[actual->path.count - 1u]) == 0) {
      for (size_t i = 0; i < pat->n_generic_args; i++) {
        if (!unify_template_type(m, pat->generic_args[i],
                                 actual->generic_args[i], owner, targs,
                                 n_targs)) {
          return 0;
        }
      }
      return 1;
    }
    /* Actual may already name a monomorphized instance (mapped expected
     * type); match template structure via its cached instance args. */
    if (pat->kind == LANG_TYPE_NAMED && pat->n_generic_args > 0 &&
        pat->path.count > 0 && pat->path.parts != NULL &&
        actual->path.count > 0 && actual->path.parts != NULL) {
      const char *aname = actual->path.parts[actual->path.count - 1u];
      const char *pname = pat->path.parts[pat->path.count - 1u];
      if (aname != NULL && pname != NULL) {
        MonoInst *mi = find_inst_by_name(m, aname);
        if (mi != NULL && mi->tmpl != NULL && mi->tmpl->name != NULL &&
            strcmp(mi->tmpl->name, pname) == 0 &&
            mi->n_args == pat->n_generic_args) {
          for (size_t i = 0; i < pat->n_generic_args; i++) {
            if (!unify_template_type(m, pat->generic_args[i], mi->args[i],
                                     owner, targs, n_targs)) {
              return 0;
            }
          }
          return 1;
        }
      }
    }
    return 0;
  }
  if (pat->kind == LANG_TYPE_FN && actual->kind == LANG_TYPE_FN) {
    if (pat->n_param_types != actual->n_param_types) {
      return 0;
    }
    for (size_t i = 0; i < pat->n_param_types; i++) {
      if (!unify_template_type(m, pat->param_types[i],
                               actual->param_types[i], owner, targs,
                               n_targs)) {
        return 0;
      }
    }
    if (pat->return_type == NULL || actual->return_type == NULL) {
      return pat->return_type == actual->return_type;
    }
    return unify_template_type(m, pat->return_type, actual->return_type,
                               owner, targs, n_targs);
  }
  {
    char *kp = type_key(pat);
    char *ka = type_key(actual);
    int same = kp != NULL && ka != NULL && strcmp(kp, ka) == 0;
    free(kp);
    free(ka);
    return same;
  }
}

/* Constant declaration/global lookup by name (used by VM-path inference). */
static LangItem *find_const_named(Mono *m, const char *name) {
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it != NULL && it->name != NULL && strcmp(it->name, name) == 0 &&
        (it->kind == LANG_ITEM_CONST || it->kind == LANG_ITEM_GLOBAL)) {
      return it;
    }
  }
  return NULL;
}

static LangType *infer_expr_type(Mono *m, Env *env, LangExpr *e);

static LangType *field_type_for(Mono *m, LangType *base,
                                const char *field) {
  if (base == NULL || field == NULL) {
    return NULL;
  }
  if (lang_tuple_type_arity(base) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (!lang_tuple_type_elements(base, &elems, &nelems) ||
        field[0] == '\0') {
      return NULL;
    }
    size_t idx = 0;
    for (const char *p = field; *p != '\0'; p++) {
      if (*p < '0' || *p > '9') {
        return NULL;
      }
      idx = idx * 10u + (size_t)(*p - '0');
      if (idx > 1024u) {
        return NULL;
      }
    }
    if (idx >= nelems) {
      return NULL;
    }
    return map_type(m, elems[idx]);
  }
  if (base->kind != LANG_TYPE_NAMED || base->path.count == 0 ||
      base->path.parts == NULL) {
    return NULL;
  }
  const char *name = base->path.parts[base->path.count - 1u];
  MonoInst *mi = find_inst_by_name(m, name);
  const LangItem *tmpl = NULL;
  LangType **args = NULL;
  size_t n_args = 0;
  if (mi != NULL) {
    tmpl = mi->tmpl;
    args = mi->args;
    n_args = mi->n_args;
  } else if (base->path.count == 1) {
    tmpl = find_struct_named(m, name);
    args = base->generic_args;
    n_args = base->n_generic_args;
  }
  if (tmpl == NULL || tmpl->kind != LANG_ITEM_STRUCT) {
    return NULL;
  }
  for (size_t i = 0; i < tmpl->as.struct_decl.n_fields; i++) {
    if (tmpl->as.struct_decl.fields[i].name != NULL &&
        strcmp(tmpl->as.struct_decl.fields[i].name, field) == 0) {
      LangType *ft = tmpl->as.struct_decl.fields[i].type;
      if (args != NULL && n_args > 0) {
        ft = subst_type(m, ft, tmpl, args, n_args, 0);
      }
      return map_type(m, ft);
    }
  }
  return NULL;
}

static LangType *infer_expr_type(Mono *m, Env *env, LangExpr *e) {
  if (e == NULL) {
    return NULL;
  }
  if (e->type != NULL) {
    return e->type;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
      if (e->as.int_lit.suffix != LANG_INT_SUFFIX_NONE) {
        LangTypeKind k = LANG_TYPE_I32;
        switch (e->as.int_lit.suffix) {
          case LANG_INT_SUFFIX_I8:
            k = LANG_TYPE_I8;
            break;
          case LANG_INT_SUFFIX_I16:
            k = LANG_TYPE_I16;
            break;
          case LANG_INT_SUFFIX_I32:
            k = LANG_TYPE_I32;
            break;
          case LANG_INT_SUFFIX_I64:
            k = LANG_TYPE_I64;
            break;
          case LANG_INT_SUFFIX_U8:
            k = LANG_TYPE_U8;
            break;
          case LANG_INT_SUFFIX_U16:
            k = LANG_TYPE_U16;
            break;
          case LANG_INT_SUFFIX_U32:
            k = LANG_TYPE_U32;
            break;
          case LANG_INT_SUFFIX_U64:
            k = LANG_TYPE_U64;
            break;
          case LANG_INT_SUFFIX_ISIZE:
            k = LANG_TYPE_ISIZE;
            break;
          case LANG_INT_SUFFIX_USIZE:
            k = LANG_TYPE_USIZE;
            break;
          default:
            k = LANG_TYPE_I32;
            break;
        }
        if (m->mod->n_items > 0 && m->mod->items[0] != NULL &&
            m->mod->items[0]->span.length == 0) {
          /* parser-only/VM modules keep primitive names as named types */
        }
        return prim_type(m, k);
      }
      return prim_type(m, LANG_TYPE_I32);
    case LANG_EXPR_FLOAT:
      return prim_type(m, e->as.float_lit.suffix == LANG_FLOAT_SUFFIX_F32
                              ? LANG_TYPE_F32
                              : LANG_TYPE_F64);
    case LANG_EXPR_BOOL:
      return prim_type(m, LANG_TYPE_BOOL);
    case LANG_EXPR_STRING:
      return prim_type(m, LANG_TYPE_STR);
    case LANG_EXPR_IDENT: {
      LangType *t = env_lookup(env, e->as.ident.name);
      if (t != NULL) {
        return t;
      }
      LangItem *ci = find_const_named(m, e->as.ident.name);
      if (ci != NULL) {
        return map_type(m, ci->as.const_decl.type);
      }
      return NULL;
    }
    case LANG_EXPR_PATH: {
      const LangNamePath *p = &e->as.path.path;
      if (p->count >= 2 && p->parts != NULL) {
        const char *ename = p->parts[p->count - 2u];
        LangItem *inst = NULL;
        MonoInst *mi = NULL;
        if (ename != NULL) {
          MonoInst *existing = find_inst_by_name(m, ename);
          if (existing != NULL) {
            mi = existing;
            inst = existing->inst;
          } else {
            const LangItem *en = find_enum_named(m, ename);
            if (en != NULL && en->n_generics == 0) {
              return make_named_type(m, en->name, e->span);
            }
          }
        }
        if (inst != NULL && mi != NULL) {
          return make_named_type(m, inst->name, e->span);
        }
      }
      return NULL;
    }
    case LANG_EXPR_UNARY: {
      if (e->as.unary.op == LANG_UN_NOT) {
        return prim_type(m, LANG_TYPE_BOOL);
      }
      if (e->as.unary.op == LANG_UN_ADDR ||
          e->as.unary.op == LANG_UN_ADDR_MUT) {
        LangType *ot = infer_expr_type(m, env, e->as.unary.operand);
        if (ot == NULL) {
          return NULL;
        }
        LangType *copy = (LangType *)m_alloc(m, sizeof(LangType));
        if (copy == NULL) {
          return NULL;
        }
        *copy = *ot;
        copy->is_view = 1;
        copy->view_mut = e->as.unary.op == LANG_UN_ADDR_MUT ? 1 : 0;
        return copy;
      }
      return infer_expr_type(m, env, e->as.unary.operand);
    }
    case LANG_EXPR_BINARY: {
      LangBinaryOp op = e->as.binary.op;
      if (op == LANG_BIN_EQ || op == LANG_BIN_NE || op == LANG_BIN_LT ||
          op == LANG_BIN_LE || op == LANG_BIN_GT || op == LANG_BIN_GE ||
          op == LANG_BIN_AND || op == LANG_BIN_OR) {
        return prim_type(m, LANG_TYPE_BOOL);
      }
      return infer_expr_type(m, env, e->as.binary.lhs);
    }
    case LANG_EXPR_CAST:
      return e->as.cast.type;
    case LANG_EXPR_INDEX: {
      LangType *bt = infer_expr_type(m, env, e->as.index.base);
      if (bt != NULL && bt->kind == LANG_TYPE_ARRAY) {
        return bt->elem;
      }
      if (bt != NULL && bt->kind == LANG_TYPE_NAMED &&
          bt->path.count == 1 && bt->path.parts != NULL) {
        LangTypeKind bk;
        if (lang_builtin_type_kind(bt->path.parts[0], &bk) &&
            bk == LANG_TYPE_STR) {
          return prim_type(m, LANG_TYPE_U8);
        }
      }
      if (bt != NULL && bt->kind == LANG_TYPE_STR) {
        return prim_type(m, LANG_TYPE_U8);
      }
      return NULL;
    }
    case LANG_EXPR_FIELD: {
      LangType *bt = infer_expr_type(m, env, e->as.field.base);
      return field_type_for(m, bt, e->as.field.field);
    }
    case LANG_EXPR_ARRAY:
      if (e->as.array.count > 0 && e->as.array.elems != NULL) {
        LangType *et = infer_expr_type(m, env, e->as.array.elems[0]);
        if (et != NULL) {
          LangType *arr = (LangType *)m_alloc(m, sizeof(LangType));
          if (arr == NULL) {
            return NULL;
          }
          memset(arr, 0, sizeof(*arr));
          arr->kind = LANG_TYPE_ARRAY;
          arr->elem = et;
          arr->array_len = (int64_t)e->as.array.count;
          return arr;
        }
      }
      return NULL;
    case LANG_EXPR_TUPLE: {
      size_t count = e->as.tuple.count;
      if (count < 2u) {
        return NULL;
      }
      LangType **elems =
          (LangType **)m_alloc(m, sizeof(LangType *) * count);
      if (elems == NULL) {
        return NULL;
      }
      for (size_t i = 0; i < count; i++) {
        LangType *et = infer_expr_type(m, env, e->as.tuple.elems[i]);
        if (et == NULL) {
          return NULL;
        }
        elems[i] = et;
      }
      char tname[64];
      lang_tuple_type_name(count, tname, sizeof(tname));
      LangType *tt = (LangType *)m_alloc(m, sizeof(LangType));
      if (tt == NULL) {
        return NULL;
      }
      memset(tt, 0, sizeof(*tt));
      tt->kind = LANG_TYPE_NAMED;
      tt->span = e->span;
      tt->array_len = -1;
      const char **parts = (const char **)m_alloc(m, sizeof(const char *));
      if (parts == NULL) {
        return NULL;
      }
      parts[0] = m_strdup(m, tname);
      if (parts[0] == NULL) {
        return NULL;
      }
      tt->path.parts = parts;
      tt->path.count = 1;
      tt->path.span = e->span;
      tt->generic_args = elems;
      tt->n_generic_args = count;
      return tt;
    }
    case LANG_EXPR_CALL: {
      const LangExpr *callee = e->as.call.callee;
      if (callee != NULL && callee->kind == LANG_EXPR_IDENT &&
          callee->as.ident.name != NULL) {
        const char *name = callee->as.ident.name;
        if (strcmp(name, "str_len") == 0) {
          return prim_type(m, LANG_TYPE_USIZE);
        }
        if (strcmp(name, "str_concat") == 0 ||
            strcmp(name, LANG_INTERP_TO_STR) == 0) {
          return prim_type(m, LANG_TYPE_STR);
        }
        if (strncmp(name, "print_", 6) == 0 || strcmp(name, "assert") == 0 ||
            strcmp(name, "eprint_str") == 0 ||
            strcmp(name, "eprint_nl") == 0) {
          return prim_type(m, LANG_TYPE_VOID);
        }
        const LangItem *st = find_struct_named(m, name);
        if (st != NULL) {
          return make_named_type(m, st->name, e->span);
        }
        const LangItem *fn = find_fn_named(m, name);
        if (fn != NULL && fn->n_generics == 0) {
          return map_type(m, fn->as.fn.return_type);
        }
      }
      if (callee != NULL && callee->kind == LANG_EXPR_PATH) {
        const LangNamePath *p = &callee->as.path.path;
        if (p->count >= 2 && p->parts != NULL) {
          const char *ename = p->parts[p->count - 2u];
          MonoInst *mi = find_inst_by_name(m, ename);
          if (mi != NULL) {
            return make_named_type(m, mi->name, e->span);
          }
          const LangItem *en = find_enum_named(m, ename);
          if (en != NULL && en->n_generics == 0) {
            return make_named_type(m, en->name, e->span);
          }
        }
      }
      return NULL;
    }
    case LANG_EXPR_BLOCK:
    case LANG_EXPR_TRY:
    case LANG_EXPR_COALESCE:
    case LANG_EXPR_SPAWN:
    case LANG_EXPR_TIMER:
      return e->type;
    case LANG_EXPR_ASSIGN:
      return infer_expr_type(m, env, e->as.assign.target);
  }
  return NULL;
}

/* ---- rewriting concrete AST ------------------------------------------- */

static void rewrite_type_ptr(Mono *m, LangType **tp) {
  if (tp != NULL && *tp != NULL) {
    *tp = map_type(m, *tp);
  }
}

static void rewrite_pattern(Mono *m, Env *env, LangPattern *pat,
                            LangType *scrut_type) {
  if (pat == NULL) {
    return;
  }
  switch (pat->kind) {
    case LANG_PAT_WILD:
      break;
    case LANG_PAT_IDENT:
      env_push(env, pat->name, scrut_type);
      break;
    case LANG_PAT_PATH: {
      if (pat->path.count < 2 || pat->path.parts == NULL) {
        break;
      }
      LangItem *inst_item = NULL;
      const LangItem *tmpl = NULL;
      LangType **args = NULL;
      size_t n_args = 0;
      const char *enum_name = pat->path.parts[pat->path.count - 2u];
      if (scrut_type != NULL && scrut_type->kind == LANG_TYPE_NAMED &&
          scrut_type->path.count > 0 && scrut_type->path.parts != NULL) {
        const char *sn = scrut_type->path.parts[scrut_type->path.count - 1u];
        MonoInst *smi = find_inst_by_name(m, sn);
        if (smi != NULL) {
          tmpl = smi->tmpl;
          args = smi->args;
          n_args = smi->n_args;
          inst_item = smi->inst;
        } else {
          LangItem *en = find_orig_item_mut(m, LANG_ITEM_ENUM, sn);
          if (en != NULL) {
            tmpl = en;
            inst_item = en;
          }
        }
        if (tmpl != NULL && enum_name != NULL && tmpl->name != NULL &&
            strcmp(tmpl->name, enum_name) != 0) {
          /* The scrutinee names a different enum: leave to diagnostics. */
        }
      }
      if (tmpl == NULL) {
        tmpl = find_enum_named(m, enum_name);
      }
      if (tmpl != NULL) {
        const char *vname = pat->path.parts[pat->path.count - 1u];
        const LangVariant *var = NULL;
        for (size_t i = 0; i < tmpl->as.enum_decl.n_variants; i++) {
          if (tmpl->as.enum_decl.variants[i].name != NULL &&
              vname != NULL &&
              strcmp(tmpl->as.enum_decl.variants[i].name, vname) == 0) {
            var = &tmpl->as.enum_decl.variants[i];
            break;
          }
        }
        if (inst_item != NULL && inst_item->name != NULL &&
            enum_name != NULL && strcmp(enum_name, inst_item->name) != 0) {
          pat->path.parts[pat->path.count - 2u] = inst_item->name;
        }
        if (var != NULL) {
          for (size_t i = 0; i < pat->n_subpatterns; i++) {
            if (i >= var->n_payload) {
              break;
            }
            LangType *pt = var->payload[i];
            if (args != NULL && n_args > 0) {
              pt = subst_type(m, pt, tmpl, args, n_args, 0);
            }
            pt = map_type(m, pt);
            rewrite_pattern(m, env, &pat->subpatterns[i], pt);
          }
        } else {
          for (size_t i = 0; i < pat->n_subpatterns; i++) {
            rewrite_pattern(m, env, &pat->subpatterns[i], NULL);
          }
        }
      } else {
        for (size_t i = 0; i < pat->n_subpatterns; i++) {
          rewrite_pattern(m, env, &pat->subpatterns[i], NULL);
        }
      }
      break;
    }
    case LANG_PAT_STRUCT: {
      const char *sname = pat->name;
      const LangItem *tmpl = NULL;
      LangType **args = NULL;
      size_t n_args = 0;
      const LangItem *inst_item = NULL;
      const char *scrut_name = NULL;
      if (scrut_type != NULL && scrut_type->kind == LANG_TYPE_NAMED &&
          scrut_type->path.count > 0 && scrut_type->path.parts != NULL) {
        scrut_name =
            scrut_type->path.parts[scrut_type->path.count - 1u];
        MonoInst *smi = find_inst_by_name(m, scrut_name);
        if (smi != NULL && smi->tmpl != NULL && smi->tmpl->name != NULL &&
            sname != NULL && strcmp(smi->tmpl->name, sname) == 0) {
          tmpl = smi->tmpl;
          args = smi->args;
          n_args = smi->n_args;
          inst_item = smi->inst;
        }
      }
      if (tmpl == NULL) {
        tmpl = find_struct_named(m, sname);
        if (tmpl != NULL && tmpl->n_generics == 0) {
          inst_item = tmpl;
        }
      }
      if (tmpl != NULL) {
        if (inst_item != NULL && inst_item->name != NULL) {
          pat->name = inst_item->name;
        }
        size_t nf = tmpl->as.struct_decl.n_fields;
        for (size_t i = 0; i < pat->n_subpatterns; i++) {
          LangType *ft = i < nf ? tmpl->as.struct_decl.fields[i].type : NULL;
          if (ft != NULL && args != NULL && n_args > 0) {
            ft = subst_type(m, ft, tmpl, args, n_args, 0);
          }
          if (ft != NULL) {
            ft = map_type(m, ft);
          }
          rewrite_pattern(m, env, &pat->subpatterns[i], ft);
        }
      } else {
        for (size_t i = 0; i < pat->n_subpatterns; i++) {
          rewrite_pattern(m, env, &pat->subpatterns[i], NULL);
        }
      }
      break;
    }
    case LANG_PAT_TUPLE: {
      LangType **elems = NULL;
      size_t nelems = 0;
      if (scrut_type != NULL && lang_tuple_type_arity(scrut_type) > 0) {
        (void)lang_tuple_type_elements(scrut_type, &elems, &nelems);
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        LangType *et = elems != NULL && i < nelems
                           ? map_type(m, elems[i])
                           : NULL;
        rewrite_pattern(m, env, &pat->subpatterns[i], et);
      }
      break;
    }
    case LANG_PAT_INT:
    case LANG_PAT_FLOAT:
    case LANG_PAT_BOOL:
    case LANG_PAT_STRING:
      break;
  }
}

static void rewrite_stmt(Mono *m, Env *env, LangStmt *st) {
  if (st == NULL || m->failed) {
    return;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL: {
      rewrite_type_ptr(m, &st->as.local.type);
      rewrite_expr(m, env, st->as.local.init, st->as.local.type);
      env_push(env, st->as.local.name, st->as.local.type);
      break;
    }
    case LANG_STMT_EXPR:
      rewrite_expr(m, env, st->as.expr_stmt.expr, NULL);
      break;
    case LANG_STMT_IF: {
      rewrite_expr(m, env, st->as.if_stmt.cond, NULL);
      rewrite_block(m, env, st->as.if_stmt.then_block);
      if (st->as.if_stmt.else_if != NULL) {
        LangBlock tmp;
        memset(&tmp, 0, sizeof(tmp));
        LangStmt *one = st->as.if_stmt.else_if;
        tmp.stmts = &one;
        tmp.count = 1;
        rewrite_block(m, env, &tmp);
      }
      rewrite_block(m, env, st->as.if_stmt.else_block);
      break;
    }
    case LANG_STMT_WHILE:
      rewrite_expr(m, env, st->as.while_stmt.cond, NULL);
      rewrite_block(m, env, st->as.while_stmt.body);
      break;
    case LANG_STMT_FOR: {
      rewrite_expr(m, env, st->as.for_stmt.iter, NULL);
      LangType *vt = NULL;
      LangType *it = st->as.for_stmt.iter != NULL
                         ? st->as.for_stmt.iter->type
                         : NULL;
      if (it != NULL && it->kind == LANG_TYPE_ARRAY) {
        vt = it->elem;
      } else if (it != NULL && it->kind == LANG_TYPE_STR) {
        vt = prim_type(m, LANG_TYPE_U8);
      } else if (it != NULL && it->kind == LANG_TYPE_NAMED &&
                 it->path.count == 1 && it->path.parts != NULL) {
        LangTypeKind bk;
        if (lang_builtin_type_kind(it->path.parts[0], &bk) &&
            bk == LANG_TYPE_STR) {
          vt = named_prim_type(m, "u8");
        } else if (lang_builtin_type_kind(it->path.parts[0], &bk) &&
                   lang_type_kind_is_integer(bk)) {
          vt = named_prim_type(m, prim_kind_name(bk));
        }
      }
      size_t mark = env->n;
      env_push(env, st->as.for_stmt.var, vt);
      rewrite_block(m, env, st->as.for_stmt.body);
      env->n = mark;
      break;
    }
    case LANG_STMT_LOOP:
      rewrite_block(m, env, st->as.loop_stmt.body);
      break;
    case LANG_STMT_RETURN:
      rewrite_expr(m, env, st->as.return_stmt.value, m->cur_ret);
      break;
    case LANG_STMT_DEFER:
      rewrite_block(m, env, st->as.defer_stmt.body);
      break;
    case LANG_STMT_MATCH: {
      rewrite_expr(m, env, st->as.match_stmt.scrutinee, NULL);
      LangType *scrut_type = st->as.match_stmt.scrutinee != NULL
                                 ? st->as.match_stmt.scrutinee->type
                                 : NULL;
      if (scrut_type == NULL) {
        scrut_type = infer_expr_type(m, env, st->as.match_stmt.scrutinee);
      }
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        LangMatchArm *arm = &st->as.match_stmt.arms[i];
        size_t mark = env->n;
        rewrite_pattern(m, env, &arm->pattern, scrut_type);
        rewrite_expr(m, env, arm->guard, NULL);
        rewrite_block(m, env, arm->block);
        rewrite_expr(m, env, arm->expr, m->cur_ret);
        env->n = mark;
      }
      break;
    }
    case LANG_STMT_UNCHECKED:
      rewrite_expr(m, env, st->as.unchecked_stmt.requires, NULL);
      rewrite_block(m, env, st->as.unchecked_stmt.body);
      break;
    case LANG_STMT_SCOPE:
      rewrite_block(m, env, st->as.scope_stmt.body);
      break;
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      break;
  }
}

static void rewrite_block(Mono *m, Env *env, LangBlock *b) {
  if (b == NULL || m->failed) {
    return;
  }
  size_t mark = env->n;
  for (size_t i = 0; i < b->count; i++) {
    rewrite_stmt(m, env, b->stmts[i]);
  }
  env->n = mark;
}

static int infer_call_args(Mono *m, Env *env, const LangItem *fn,
                           LangExpr *call, LangType *expected,
                           LangType **out_args, size_t n_args) {
  if (fn == NULL || call == NULL || call->kind != LANG_EXPR_CALL) {
    return 0;
  }
  for (size_t i = 0; i < n_args; i++) {
    out_args[i] = NULL;
  }
  if (fn->kind == LANG_ITEM_FN) {
    const LangType *ret = fn->as.fn.return_type;
    LangType *actual = call->type;
    if (actual == NULL && expected != NULL) {
      actual = expected;
    }
    if (ret != NULL && actual != NULL) {
      (void)unify_template_type(m, ret, actual, fn, out_args, n_args);
    }
    for (size_t i = 0; i < call->as.call.n_args && i < fn->as.fn.n_params;
         i++) {
      LangType *at = call->as.call.args[i]->type;
      if (at == NULL) {
        at = infer_expr_type(m, env, call->as.call.args[i]);
        if (at != NULL) {
          call->as.call.args[i]->type = at;
        }
      }
      if (at == NULL) {
        continue;
      }
      (void)unify_template_type(m, fn->as.fn.params[i].type, at, fn,
                                out_args, n_args);
    }
  }
  for (size_t i = 0; i < n_args; i++) {
    if (out_args[i] == NULL) {
      return 0;
    }
    out_args[i] = map_type(m, out_args[i]);
  }
  return 1;
}

static LangExpr *rewrite_call(Mono *m, Env *env, LangExpr *e,
                              LangType *expected) {
  LangExpr *callee = e->as.call.callee;
  LangItem *callee_tmpl = NULL;
  if (callee != NULL && callee->kind == LANG_EXPR_IDENT &&
      callee->as.ident.name != NULL) {
    callee_tmpl =
        find_orig_item_mut(m, LANG_ITEM_FN, callee->as.ident.name);
  }
  /* Rewrite arguments first so nested generic calls expose their concrete
   * result types for inference (argument types were checked by sema on the
   * normal path; this also covers the VM's no-sema path). */
  for (size_t i = 0; i < e->as.call.n_args; i++) {
    LangType *arg_exp = NULL;
    if (callee_tmpl != NULL && i < callee_tmpl->as.fn.n_params &&
        callee_tmpl->as.fn.params != NULL) {
      LangType *pt = callee_tmpl->as.fn.params[i].type;
      if (pt != NULL &&
          !type_has_generic_names(m, pt, callee_tmpl, 0)) {
        arg_exp = map_type(m, pt);
      }
    } else if (callee != NULL && callee->kind == LANG_EXPR_IDENT &&
               callee->as.ident.name != NULL) {
      LangItem *st =
          find_orig_item_mut(m, LANG_ITEM_STRUCT, callee->as.ident.name);
      if (st != NULL && st->n_generics == 0 &&
          i < st->as.struct_decl.n_fields &&
          st->as.struct_decl.fields[i].type != NULL) {
        arg_exp = map_type(m, st->as.struct_decl.fields[i].type);
      }
    } else if (callee != NULL && callee->kind == LANG_EXPR_PATH &&
               callee->as.path.path.count >= 2 &&
               callee->as.path.path.parts != NULL) {
      const LangNamePath *p = &callee->as.path.path;
      const char *ename = p->parts[p->count - 2u];
      const char *vname = p->parts[p->count - 1u];
      LangItem *en = find_orig_item_mut(m, LANG_ITEM_ENUM, ename);
      if (en != NULL && en->n_generics == 0) {
        for (size_t v = 0; v < en->as.enum_decl.n_variants; v++) {
          const LangVariant *var = &en->as.enum_decl.variants[v];
          if (var->name != NULL && vname != NULL &&
              strcmp(var->name, vname) == 0 && i < var->n_payload &&
              var->payload[i] != NULL) {
            arg_exp = map_type(m, var->payload[i]);
            break;
          }
        }
      }
    }
    rewrite_expr(m, env, e->as.call.args[i], arg_exp);
  }
  if (!m->failed && callee != NULL && callee->kind == LANG_EXPR_FIELD) {
    LangExpr *base = callee->as.field.base;
    const char *mname = callee->as.field.field;
    LangType *recv = base != NULL ? base->type : NULL;
    if (recv == NULL && base != NULL) {
      recv = infer_expr_type(m, env, base);
    }
    if (recv != NULL) {
      recv = map_type(m, recv);
      if (base != NULL) {
        base->type = recv;
      }
    }
    if (recv != NULL && mname != NULL && recv->kind == LANG_TYPE_NAMED &&
        recv->path.count > 0 && recv->path.parts != NULL &&
        recv->path.parts[recv->path.count - 1u] != NULL &&
        strncmp(recv->path.parts[recv->path.count - 1u], "__lang_dyn_", 11) == 0) {
      const char *trait =
          recv->path.parts[recv->path.count - 1u] + 11;
      if (base != NULL) {
        rewrite_expr(m, env, base, NULL);
      }
      StrBuf hb;
      memset(&hb, 0, sizeof(hb));
      sb_puts(&hb, "__lang_dyn_");
      sb_puts(&hb, trait);
      sb_putc(&hb, '_');
      sb_puts(&hb, mname);
      if (hb.oom || hb.data == NULL) {
        sb_free(&hb);
        m->failed = 1;
        return e;
      }
      const char *hname = m_strdup(m, hb.data);
      sb_free(&hb);
      LangExpr **newargs = (LangExpr **)m_alloc(
          m, sizeof(LangExpr *) * (e->as.call.n_args + 1u));
      LangExpr *newcallee = (LangExpr *)m_alloc(m, sizeof(LangExpr));
      if (newargs == NULL || newcallee == NULL) {
        m->failed = 1;
        return e;
      }
      newargs[0] = base;
      for (size_t a = 0; a < e->as.call.n_args; a++) {
        newargs[1 + a] = e->as.call.args[a];
      }
      memset(newcallee, 0, sizeof(*newcallee));
      newcallee->kind = LANG_EXPR_IDENT;
      newcallee->span = callee->span;
      newcallee->as.ident.name = hname;
      e->as.call.callee = newcallee;
      e->as.call.args = newargs;
      e->as.call.n_args++;
      e->as.call.type_args = NULL;
      e->as.call.n_type_args = 0;
      if (e->type != NULL) {
        e->type = map_type(m, e->type);
      }
      return e;
    }
    if (recv != NULL && mname != NULL) {
      /* Pick the highest-specificity matching impl (concrete > parameterized
       * nominal > blanket) so blanket specialization works regardless of
       * declaration order and never instantiates a shadowed blanket impl. */
      LangItem *best_it = NULL;
      size_t best_i = 0;
      LangItem *best_mm = NULL;
      size_t best_j = 0;
      LangType **best_iargs = NULL;
      size_t best_ni = 0;
      int best_spec = -1;
      for (size_t i = 0; i < m->n_orig && !m->failed; i++) {
        LangItem *it = m->mod->items[i];
        if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
            strcmp(it->name, "From") == 0) {
          continue;
        }
        if (e->as.call.method_trait != NULL &&
            strcmp(it->name, e->as.call.method_trait) != 0) {
          continue;
        }
        int spec = mono_impl_specificity(it);
        if (spec < best_spec) {
          continue;
        }
        size_t ni = it->n_generics;
        LangType **iargs = NULL;
        int match = 1;
        if (ni > 0) {
          iargs = (LangType **)calloc(ni, sizeof(LangType *));
          if (iargs == NULL) {
            m->failed = 1;
            break;
          }
          match = unify_template_type(m, it->as.methods.for_type, recv, it,
                                      iargs, ni);
          if (match) {
            for (size_t k = 0; k < ni; k++) {
              if (iargs[k] == NULL) {
                match = 0;
                break;
              }
            }
          }
        } else if (!mono_type_keys_equal(it->as.methods.for_type, recv)) {
          match = 0;
        }
        if (match && e->as.call.method_trait != NULL) {
          if (e->as.call.n_method_trait_args !=
              it->as.methods.n_trait_args) {
            match = 0;
          }
          for (size_t a = 0;
               match && a < e->as.call.n_method_trait_args; a++) {
            LangType *have = it->as.methods.trait_args[a];
            if (ni > 0 && have != NULL) {
              have = subst_type(m, have, it, iargs, ni, 0);
            }
            LangType *want = e->as.call.method_trait_args[a];
            if (want == NULL || have == NULL ||
                !mono_type_keys_equal(want, have)) {
              match = 0;
            }
          }
        }
        if (!match) {
          free(iargs);
          continue;
        }
        LangItem *mm = NULL;
        size_t chosen_j = 0;
        for (size_t j = 0; j < it->as.methods.n_methods; j++) {
          LangItem *cand = it->as.methods.methods[j];
          if (cand != NULL && cand->kind == LANG_ITEM_FN &&
              cand->name != NULL && strcmp(cand->name, mname) == 0) {
            mm = cand;
            chosen_j = j;
            break;
          }
        }
        if (mm == NULL) {
          /* VM runs mono without sema, so trait default methods are not
           * attached to impl templates yet. Match them here so the concrete
           * impl is instantiated and VM's trait-default fallback can run. */
          LangItem *tr = find_orig_item_mut(m, LANG_ITEM_TRAIT, it->name);
          if (tr != NULL) {
            for (size_t j = 0; j < tr->as.methods.n_methods; j++) {
              LangItem *cand = tr->as.methods.methods[j];
              if (cand != NULL && cand->kind == LANG_ITEM_FN &&
                  cand->name != NULL && cand->as.fn.body != NULL &&
                  strcmp(cand->name, mname) == 0) {
                mm = cand;
                chosen_j = j;
                break;
              }
            }
          }
        }
        if (mm != NULL && spec > best_spec) {
          free(best_iargs);
          best_it = it;
          best_i = i;
          best_mm = mm;
          best_j = chosen_j;
          best_iargs = iargs;
          best_ni = ni;
          best_spec = spec;
        } else {
          free(iargs);
        }
      }
      int rewritten = 0;
      if (best_it != NULL && best_mm != NULL && !m->failed) {
        size_t pstart = 0;
        if (best_mm->as.fn.n_params > 0 && best_mm->as.fn.params != NULL &&
            best_mm->as.fn.params[0].name != NULL &&
            strcmp(best_mm->as.fn.params[0].name, "self") == 0) {
          pstart = 1;
        }
        size_t nm = best_mm->n_generics;
        int direct_call = nm > 0 || e->as.call.method_trait != NULL;
        if (direct_call) {
          LangType **margs =
              nm > 0 ? (LangType **)calloc(nm, sizeof(LangType *)) : NULL;
          if (nm > 0 && margs == NULL) {
            m->failed = 1;
          } else {
            int full = 1;
            if (nm > 0) {
              int explicit_margs =
                  e->as.call.n_type_args == nm && e->as.call.type_args != NULL;
              if (explicit_margs) {
                for (size_t k = 0; k < nm; k++) {
                  margs[k] = map_type(m, e->as.call.type_args[k]);
                }
              } else {
                for (size_t a = 0; a < e->as.call.n_args; a++) {
                  if (pstart + a >= best_mm->as.fn.n_params) {
                    break;
                  }
                  LangType *pt = best_mm->as.fn.params[pstart + a].type;
                  if (best_ni > 0) {
                    pt = subst_type(m, pt, best_it, best_iargs, best_ni, 0);
                  }
                  LangType *at = e->as.call.args[a]->type;
                  if (at == NULL) {
                    at = infer_expr_type(m, env, e->as.call.args[a]);
                  }
                  if (at != NULL && pt != NULL) {
                    (void)unify_template_type(m, pt, at, best_mm, margs, nm);
                  }
                }
                LangType *rt = best_mm->as.fn.return_type;
                if (best_ni > 0) {
                  rt = subst_type(m, rt, best_it, best_iargs, best_ni, 0);
                }
                if (rt != NULL && expected != NULL) {
                  (void)unify_template_type(m, rt, expected, best_mm, margs,
                                           nm);
                }
              }
              for (size_t k = 0; k < nm; k++) {
                if (margs[k] == NULL) {
                  full = 0;
                  break;
                }
              }
            }
            if (full) {
              LangItem *inst = mono_instantiate_impl_method(
                  m, best_it, best_i, best_mm, best_j, best_iargs, best_ni,
                  margs, nm);
              if (inst != NULL) {
                LangExpr **newargs = (LangExpr **)m_alloc(
                    m, sizeof(LangExpr *) * (e->as.call.n_args + 1u));
                LangExpr *newcallee =
                    (LangExpr *)m_alloc(m, sizeof(LangExpr));
                if (newargs == NULL || newcallee == NULL) {
                  m->failed = 1;
                } else {
                  newargs[0] = base;
                  for (size_t a = 0; a < e->as.call.n_args; a++) {
                    newargs[1 + a] = e->as.call.args[a];
                  }
                  LangSpan cspan = callee->span;
                  memset(newcallee, 0, sizeof(*newcallee));
                  newcallee->kind = LANG_EXPR_IDENT;
                  newcallee->span = cspan;
                  newcallee->as.ident.name = inst->name;
                  e->as.call.callee = newcallee;
                  e->as.call.args = newargs;
                  e->as.call.n_args++;
                  e->as.call.type_args = NULL;
                  e->as.call.n_type_args = 0;
                  e->type = map_type(m, inst->as.fn.return_type);
                  rewritten = 1;
                }
              }
            }
            free(margs);
          }
        } else if (best_ni > 0) {
          (void)instantiate(m, best_it, best_iargs, best_ni, e->span);
        }
      }
      free(best_iargs);
      if (rewritten) {
        if (e->type != NULL) {
          e->type = map_type(m, e->type);
        }
        return e;
      }
    }
  }
  if (callee != NULL && callee->kind == LANG_EXPR_IDENT &&
      callee->as.ident.name != NULL) {
    const char *name = callee->as.ident.name;
    LangItem *tmpl = find_orig_item_mut(m, LANG_ITEM_FN, name);
    if (tmpl != NULL && tmpl->n_generics > 0) {
      size_t n = tmpl->n_generics;
      LangType **args =
          (LangType **)calloc(n == 0 ? 1u : n, sizeof(LangType *));
      int ok = 0;
      if (args != NULL) {
        if (e->as.call.n_type_args == n && e->as.call.type_args != NULL) {
          for (size_t i = 0; i < n; i++) {
            args[i] = map_type(m, e->as.call.type_args[i]);
          }
          ok = 1;
        } else {
          ok = infer_call_args(m, env, tmpl, e, expected, args, n);
        }
      }
      if (ok) {
        LangItem *inst = instantiate(m, tmpl, args, n, e->span);
        if (inst != NULL) {
          callee->as.ident.name = inst->name;
          e->as.call.type_args = NULL;
          e->as.call.n_type_args = 0;
          e->type = map_type(m, inst->as.fn.return_type);
          for (size_t i = 0; i < e->as.call.n_args; i++) {
            if (i < inst->as.fn.n_params) {
              rewrite_expr(m, env, e->as.call.args[i],
                           map_type(m, inst->as.fn.params[i].type));
            }
          }
        }
      }
      free(args);
      if (e->type != NULL) {
        e->type = map_type(m, e->type);
      }
      return e;
    }
    LangItem *st = find_orig_item_mut(m, LANG_ITEM_STRUCT, name);
    if (st != NULL && st->n_generics > 0) {
      size_t n = st->n_generics;
      LangType **args =
          (LangType **)calloc(n == 0 ? 1u : n, sizeof(LangType *));
      int ok = 0;
      if (args != NULL) {
        if (e->as.call.n_type_args == n && e->as.call.type_args != NULL) {
          for (size_t i = 0; i < n; i++) {
            args[i] = map_type(m, e->as.call.type_args[i]);
          }
          ok = 1;
        } else {
          MonoInst *mi = NULL;
          LangItem *inst = resolve_generic_type(m, e->type, &mi);
          if (inst == NULL) {
            inst = resolve_generic_type(m, expected, &mi);
          }
          if (inst != NULL && mi != NULL && mi->n_args == n) {
            for (size_t i = 0; i < n; i++) {
              args[i] = mi->args[i];
            }
            ok = 1;
          }
        }
      }
      if (ok) {
        LangItem *inst = instantiate(m, st, args, n, e->span);
        if (inst != NULL) {
          callee->as.ident.name = inst->name;
          e->as.call.type_args = NULL;
          e->as.call.n_type_args = 0;
          e->type = make_named_type(m, inst->name, e->span);
          for (size_t i = 0; i < e->as.call.n_args; i++) {
            if (i < inst->as.struct_decl.n_fields) {
              rewrite_expr(m, env, e->as.call.args[i],
                           map_type(m, inst->as.struct_decl.fields[i].type));
            }
          }
        }
      }
      free(args);
      if (e->type != NULL) {
        e->type = map_type(m, e->type);
      }
      return e;
    }
    if (e->type == NULL) {
      e->type = infer_expr_type(m, env, e);
    }
    if (e->type != NULL) {
      e->type = map_type(m, e->type);
    }
    return e;
  }
  if (callee != NULL && callee->kind == LANG_EXPR_PATH &&
      callee->as.path.path.count >= 2 && callee->as.path.path.parts != NULL) {
    LangNamePath *p = &callee->as.path.path;
    const char *ename = p->parts[p->count - 2u];
    LangItem *tmpl = find_orig_item_mut(m, LANG_ITEM_ENUM, ename);
    if (tmpl != NULL && tmpl->n_generics > 0) {
      size_t n = tmpl->n_generics;
      LangType **args =
          (LangType **)calloc(n == 0 ? 1u : n, sizeof(LangType *));
      int ok = 0;
      if (args != NULL) {
        if (e->as.call.n_type_args == n && e->as.call.type_args != NULL) {
          for (size_t i = 0; i < n; i++) {
            args[i] = map_type(m, e->as.call.type_args[i]);
          }
          ok = 1;
        } else {
          MonoInst *mi = NULL;
          LangItem *inst = resolve_generic_type(m, e->type, &mi);
          if (inst == NULL) {
            inst = resolve_generic_type(m, expected, &mi);
          }
          if (inst != NULL && mi != NULL && mi->n_args == n) {
            for (size_t i = 0; i < n; i++) {
              args[i] = mi->args[i];
            }
            ok = 1;
          } else {
            /* Infer from variant payloads. */
            const char *vname = p->parts[p->count - 1u];
            const LangVariant *var = NULL;
            for (size_t v = 0; v < tmpl->as.enum_decl.n_variants; v++) {
              if (tmpl->as.enum_decl.variants[v].name != NULL &&
                  vname != NULL &&
                  strcmp(tmpl->as.enum_decl.variants[v].name, vname) == 0) {
                var = &tmpl->as.enum_decl.variants[v];
                break;
              }
            }
            if (var != NULL && var->n_payload == e->as.call.n_args) {
              int all = 1;
              for (size_t i = 0; i < var->n_payload; i++) {
                LangType *at = e->as.call.args[i]->type;
                if (at == NULL) {
                  at = infer_expr_type(m, env, e->as.call.args[i]);
                  if (at != NULL) {
                    e->as.call.args[i]->type = at;
                  }
                }
                if (at == NULL ||
                    !unify_template_type(m, var->payload[i], at, tmpl, args,
                                         n)) {
                  all = 0;
                  break;
                }
              }
              if (all) {
                int complete = 1;
                for (size_t i = 0; i < n; i++) {
                  if (args[i] == NULL) {
                    complete = 0;
                    break;
                  }
                  args[i] = map_type(m, args[i]);
                }
                ok = complete;
              }
            }
          }
        }
      }
      if (ok) {
        LangItem *inst = instantiate(m, tmpl, args, n, e->span);
        if (inst != NULL) {
          p->parts[p->count - 2u] = inst->name;
          e->as.call.type_args = NULL;
          e->as.call.n_type_args = 0;
          e->type = make_named_type(m, inst->name, e->span);
          const char *vname = p->parts[p->count - 1u];
          const LangVariant *var = NULL;
          for (size_t v = 0; v < inst->as.enum_decl.n_variants; v++) {
            if (inst->as.enum_decl.variants[v].name != NULL &&
                vname != NULL &&
                strcmp(inst->as.enum_decl.variants[v].name, vname) == 0) {
              var = &inst->as.enum_decl.variants[v];
              break;
            }
          }
          if (var != NULL) {
            for (size_t i = 0; i < e->as.call.n_args && i < var->n_payload;
                 i++) {
              rewrite_expr(m, env, e->as.call.args[i],
                           map_type(m, var->payload[i]));
            }
          }
        }
      }
      free(args);
      if (e->type != NULL) {
        e->type = map_type(m, e->type);
      }
      return e;
    }
    if (e->type == NULL) {
      e->type = infer_expr_type(m, env, e);
    }
    if (e->type != NULL) {
      e->type = map_type(m, e->type);
    }
    return e;
  }
  if (callee != NULL && callee->kind != LANG_EXPR_IDENT &&
      callee->kind != LANG_EXPR_PATH) {
    rewrite_expr(m, env, callee, NULL);
  }
  if (e->type == NULL) {
    e->type = infer_expr_type(m, env, e);
  }
  if (e->type != NULL) {
    e->type = map_type(m, e->type);
  }
  return e;
}

static void rewrite_expr_inner(Mono *m, Env *env, LangExpr *e,
                               LangType *expected) {
  if (e == NULL || m->failed) {
    return;
  }
  if (expected != NULL) {
    expected = map_type(m, expected);
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
      break;
    case LANG_EXPR_IDENT: {
      LangType *t = env_lookup(env, e->as.ident.name);
      if (t != NULL && e->type == NULL) {
        e->type = t;
      }
      LangItem *tmpl =
          find_orig_item_mut(m, LANG_ITEM_FN, e->as.ident.name);
      if (tmpl != NULL && tmpl->n_generics > 0) {
        LangType *target = e->type != NULL ? map_type(m, e->type) : NULL;
        if (target == NULL && expected != NULL) {
          target = map_type(m, expected);
        }
        if (target == NULL && t != NULL) {
          target = map_type(m, t);
        }
        if (target != NULL && target->kind == LANG_TYPE_FN) {
          size_t n = tmpl->n_generics;
          LangType **args =
              (LangType **)calloc(n == 0 ? 1u : n, sizeof(LangType *));
          int ok = args != NULL;
          if (ok && target->n_param_types != tmpl->as.fn.n_params) {
            ok = 0;
          }
          for (size_t k = 0; ok && k < tmpl->as.fn.n_params; k++) {
            if (!unify_template_type(m, tmpl->as.fn.params[k].type,
                                     target->param_types[k], tmpl, args,
                                     n)) {
              ok = 0;
            }
          }
          const LangType *pret = tmpl->as.fn.return_type;
          if (pret != NULL && pret->kind == LANG_TYPE_VOID) {
            pret = NULL;
          }
          if (ok) {
            if (pret == NULL || target->return_type == NULL) {
              if (pret != target->return_type) {
                ok = 0;
              }
            } else if (!unify_template_type(m, pret, target->return_type,
                                            tmpl, args, n)) {
              ok = 0;
            }
          }
          for (size_t k = 0; ok && k < n; k++) {
            if (args[k] == NULL) {
              ok = 0;
            }
          }
          if (ok) {
            LangItem *inst = instantiate(m, tmpl, args, n, e->span);
            if (inst != NULL) {
              e->as.ident.name = inst->name;
              e->type = target;
            }
          }
          free(args);
        }
      }
      break;
    }
    case LANG_EXPR_PATH: {
      LangNamePath *p = &e->as.path.path;
      if (p->count >= 2 && p->parts != NULL) {
        const char *ename = p->parts[p->count - 2u];
        LangItem *tmpl = find_orig_item_mut(m, LANG_ITEM_ENUM, ename);
        if (tmpl != NULL && tmpl->n_generics > 0) {
          size_t n = tmpl->n_generics;
          MonoInst *mi = NULL;
          LangItem *inst = resolve_generic_type(m, e->type, &mi);
          if (inst == NULL) {
            inst = resolve_generic_type(m, expected, &mi);
          }
          if (inst != NULL && mi != NULL && mi->n_args == n) {
            p->parts[p->count - 2u] = inst->name;
            e->type = make_named_type(m, inst->name, e->span);
          } else if (e->type == NULL) {
            e->type = infer_expr_type(m, env, e);
          }
        } else if (e->type == NULL) {
          e->type = infer_expr_type(m, env, e);
        }
      }
      break;
    }
    case LANG_EXPR_UNARY:
      rewrite_expr(m, env, e->as.unary.operand, NULL);
      break;
    case LANG_EXPR_BINARY: {
      LangExpr *lhs = e->as.binary.lhs;
      LangExpr *rhs = e->as.binary.rhs;
      rewrite_expr(m, env, lhs, NULL);
      rewrite_expr(m, env, rhs, NULL);
      LangType *lt = lhs != NULL ? lhs->type : NULL;
      LangType *rt = rhs != NULL ? rhs->type : NULL;
      if (m->rewrite_str_ops && lt != NULL && rt != NULL &&
          lt->kind == LANG_TYPE_STR && rt->kind == LANG_TYPE_STR) {
        const char *repl = NULL;
        LangTypeKind rk = LANG_TYPE_BOOL;
        switch (e->as.binary.op) {
          case LANG_BIN_ADD:
            repl = "str_concat";
            rk = LANG_TYPE_STR;
            break;
          case LANG_BIN_LT:
            repl = "__lang_str_lt";
            break;
          case LANG_BIN_LE:
            repl = "__lang_str_le";
            break;
          case LANG_BIN_GT:
            repl = "__lang_str_gt";
            break;
          case LANG_BIN_GE:
            repl = "__lang_str_ge";
            break;
          default:
            break;
        }
        if (repl != NULL) {
          LangExpr *callee = (LangExpr *)m_alloc(m, sizeof(LangExpr));
          LangExpr **args =
              (LangExpr **)m_alloc(m, 2u * sizeof(LangExpr *));
          if (callee != NULL && args != NULL) {
            LangSpan span = e->span;
            memset(callee, 0, sizeof(*callee));
            callee->kind = LANG_EXPR_IDENT;
            callee->span = span;
            callee->as.ident.name = m_strdup(m, repl);
            args[0] = lhs;
            args[1] = rhs;
            memset(e, 0, sizeof(*e));
            e->kind = LANG_EXPR_CALL;
            e->span = span;
            e->as.call.callee = callee;
            e->as.call.args = args;
            e->as.call.n_args = 2;
            e->type = prim_type(m, rk);
            return;
          }
        }
      }
      break;
    }
    case LANG_EXPR_ASSIGN:
      rewrite_expr(m, env, e->as.assign.target, NULL);
      rewrite_expr(m, env, e->as.assign.value,
                   e->as.assign.target != NULL ? e->as.assign.target->type
                                               : NULL);
      break;
    case LANG_EXPR_CALL:
      (void)rewrite_call(m, env, e, expected);
      if (e->type != NULL) {
        e->type = map_type(m, e->type);
      }
      return;
    case LANG_EXPR_INDEX:
      rewrite_expr(m, env, e->as.index.base, NULL);
      rewrite_expr(m, env, e->as.index.index, NULL);
      break;
    case LANG_EXPR_FIELD:
      rewrite_expr(m, env, e->as.field.base, NULL);
      if (e->type == NULL && e->as.field.base != NULL) {
        e->type = field_type_for(m, e->as.field.base->type, e->as.field.field);
      }
      break;
    case LANG_EXPR_ARRAY: {
      LangType *want = e->type != NULL ? e->type : expected;
      LangType *elem_exp = NULL;
      if (want != NULL && want->kind == LANG_TYPE_ARRAY &&
          want->elem != NULL) {
        elem_exp = map_type(m, want->elem);
      }
      for (size_t i = 0; i < e->as.array.count; i++) {
        rewrite_expr(m, env, e->as.array.elems[i], elem_exp);
      }
      break;
    }
    case LANG_EXPR_TUPLE: {
      LangType **elems = NULL;
      size_t nelems = 0;
      LangType *want = e->type != NULL ? e->type : expected;
      if (want != NULL && lang_tuple_type_arity(want) > 0) {
        (void)lang_tuple_type_elements(want, &elems, &nelems);
      }
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        LangType *et = elems != NULL && i < nelems
                           ? map_type(m, elems[i])
                           : NULL;
        rewrite_expr(m, env, e->as.tuple.elems[i], et);
      }
      break;
    }
    case LANG_EXPR_BLOCK:
      rewrite_block(m, env, e->as.block.block);
      break;
    case LANG_EXPR_CAST: {
      LangType *orig_target = e->as.cast.type;
      rewrite_expr(m, env, e->as.cast.operand, NULL);
      rewrite_type_ptr(m, &e->as.cast.type);
      if (!m->failed &&
          ((orig_target != NULL && orig_target->is_dyn) ||
           type_is_dyn_enum(e->as.cast.type))) {
        LangType *dst = e->as.cast.type;
        LangExpr *op = e->as.cast.operand;
        if (op != NULL) {
          *e = *op;
          e->dyn_coerce = NULL;
          dyn_apply_coerce(m, env, e, dst);
          return;
        }
      }
      break;
    }
    case LANG_EXPR_TRY: {
      rewrite_expr(m, env, e->as.try_expr.operand, NULL);
      LangExpr *op = e->as.try_expr.operand;
      if (!m->failed && op != NULL && op->type != NULL &&
          m->cur_ret != NULL) {
        LangType *src_err = NULL;
        LangType *dst_err = NULL;
        if (mono_enum_err_type(m, op->type, &src_err) &&
            mono_enum_err_type(m, m->cur_ret, &dst_err) &&
            src_err != NULL && dst_err != NULL &&
            !mono_type_keys_equal(src_err, dst_err)) {
          mono_ensure_generic_from(m, src_err, dst_err, e->span);
        }
      }
      break;
    }
    case LANG_EXPR_COALESCE:
      rewrite_expr(m, env, e->as.coalesce.lhs, NULL);
      rewrite_expr(m, env, e->as.coalesce.rhs, NULL);
      break;
    case LANG_EXPR_SPAWN:
      rewrite_expr(m, env, e->as.spawn.delay, NULL);
      rewrite_expr(m, env, e->as.spawn.call, NULL);
      break;
    case LANG_EXPR_TIMER:
      rewrite_expr(m, env, e->as.timer.call, NULL);
      break;
  }
  if (e->type == NULL) {
    e->type = infer_expr_type(m, env, e);
  }
  if (e->type != NULL) {
    e->type = map_type(m, e->type);
  }
}

static int type_is_dyn_enum(const LangType *t) {
  return t != NULL && t->kind == LANG_TYPE_NAMED && !t->is_dyn &&
         t->path.count > 0 && t->path.parts != NULL &&
         t->path.parts[t->path.count - 1u] != NULL &&
         strncmp(t->path.parts[t->path.count - 1u], "__lang_dyn_", 11) == 0;
}

static void dyn_apply_coerce(Mono *m, Env *env, LangExpr *e,
                             LangType *target) {
  if (m == NULL || m->failed || e == NULL || target == NULL ||
      (!target->is_dyn && !type_is_dyn_enum(target))) {
    return;
  }
  LangType *actual = e->type;
  if (actual == NULL) {
    actual = infer_expr_type(m, env, e);
  }
  if (actual == NULL) {
    m_error(m, e->span, "E0200", "cannot infer concrete type for trait object");
    return;
  }
  actual = map_type(m, actual);
  LangType *dst_mapped = map_type(m, target);
  if (dst_mapped == NULL || !type_is_dyn_enum(dst_mapped)) {
    m_error(m, e->span, "E0200", "invalid trait object type");
    return;
  }
  const char *dst_enum =
      dst_mapped->path.parts[dst_mapped->path.count - 1u];
  size_t dst_idx = SIZE_MAX;
  if (dyn_find_by_enum_name(m, dst_enum, &dst_idx) == NULL ||
      dst_idx == SIZE_MAX) {
    m_error(m, e->span, "E0200", "unknown trait object enum '%s'", dst_enum);
    return;
  }
  /* Trait-object supertrait upcast (`dyn Sub` -> `dyn Super`). */
  if (type_is_dyn_enum(actual)) {
    const char *src_enum = actual->path.parts[actual->path.count - 1u];
    if (strcmp(src_enum, dst_enum) == 0) {
      return;
    }
    size_t src_idx = SIZE_MAX;
    if (dyn_find_by_enum_name(m, src_enum, &src_idx) == NULL ||
        src_idx == SIZE_MAX) {
      m_error(m, e->span, "E0200", "unknown source trait object enum '%s'",
              src_enum);
      return;
    }
    const char *ufn = dyn_register_upcast(m, src_idx, dst_idx);
    if (m->failed || ufn == NULL) {
      return;
    }
    LangExpr *inner = (LangExpr *)m_alloc(m, sizeof(LangExpr));
    LangExpr *callee = (LangExpr *)m_alloc(m, sizeof(LangExpr));
    LangExpr **args = (LangExpr **)m_alloc(m, sizeof(LangExpr *));
    if (inner == NULL || callee == NULL || args == NULL) {
      m->failed = 1;
      return;
    }
    *inner = *e;
    inner->dyn_coerce = NULL;
    memset(callee, 0, sizeof(*callee));
    callee->kind = LANG_EXPR_IDENT;
    callee->span = e->span;
    callee->as.ident.name = ufn;
    args[0] = inner;
    LangSpan sp = e->span;
    memset(e, 0, sizeof(*e));
    e->kind = LANG_EXPR_CALL;
    e->span = sp;
    e->as.call.callee = callee;
    e->as.call.args = args;
    e->as.call.n_args = 1;
    e->type = make_named_type(m, dst_enum, sp);
    return;
  }
  const char *vname = dyn_register_variant_idx(m, dst_idx, actual, e->span);
  if (m->failed || vname == NULL) {
    return;
  }
  LangExpr *inner = (LangExpr *)m_alloc(m, sizeof(LangExpr));
  if (inner == NULL) {
    return;
  }
  *inner = *e;
  inner->dyn_coerce = NULL;
  LangExpr *callee = (LangExpr *)m_alloc(m, sizeof(LangExpr));
  LangExpr **args = (LangExpr **)m_alloc(m, sizeof(LangExpr *));
  if (callee == NULL || args == NULL) {
    m->failed = 1;
    return;
  }
  memset(callee, 0, sizeof(*callee));
  const char **parts =
      (const char **)m_alloc(m, 2u * sizeof(const char *));
  if (parts == NULL) {
    m->failed = 1;
    return;
  }
  parts[0] = dst_enum;
  parts[1] = vname;
  callee->kind = LANG_EXPR_PATH;
  callee->span = e->span;
  callee->as.path.path.parts = parts;
  callee->as.path.path.count = 2;
  callee->as.path.path.span = e->span;
  args[0] = inner;
  LangSpan sp = e->span;
  memset(e, 0, sizeof(*e));
  e->kind = LANG_EXPR_CALL;
  e->span = sp;
  e->as.call.callee = callee;
  e->as.call.args = args;
  e->as.call.n_args = 1;
  e->type = make_named_type(m, dst_enum, sp);
}

static void rewrite_expr(Mono *m, Env *env, LangExpr *e,
                         LangType *expected) {
  if (e == NULL || m->failed) {
    return;
  }
  LangType *coerce_to = e->dyn_coerce;
  rewrite_expr_inner(m, env, e, expected);
  if (!m->failed && coerce_to == NULL && expected != NULL) {
    LangType *exp = map_type(m, expected);
    if (type_is_dyn_enum(exp)) {
      coerce_to = exp;
    }
  }
  if (!m->failed && coerce_to != NULL) {
    e->dyn_coerce = NULL;
    dyn_apply_coerce(m, env, e, coerce_to);
  }
}

static void rewrite_contracts(Mono *m, Env *env, LangItem *it) {
  if (it->kind == LANG_ITEM_FN) {
    for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
      rewrite_expr(m, env, it->as.fn.contracts[i].expr, NULL);
    }
  }
}

static int type_has_generic_names(Mono *m, LangType *t, LangItem *owner,
                                 unsigned depth) {
  (void)m;
  if (t == NULL || depth > 32u) {
    return 0;
  }
  if (t->kind == LANG_TYPE_NAMED &&
      (t->path.count == 1 || t->path.count == 2) &&
      t->path.parts != NULL && t->path.parts[0] != NULL) {
    for (size_t i = 0; i < owner->n_generics; i++) {
      if (owner->generics[i].name != NULL &&
          strcmp(owner->generics[i].name, t->path.parts[0]) == 0) {
        return 1;
      }
    }
    if (t->path.count == 1) {
      for (size_t i = 0; i < owner->as.methods.n_assoc; i++) {
        if (owner->as.methods.assoc[i].name != NULL &&
            strcmp(owner->as.methods.assoc[i].name, t->path.parts[0]) == 0) {
          return 1;
        }
      }
    }
  }
  if (type_has_generic_names(m, t->elem, owner, depth + 1u)) {
    return 1;
  }
  for (size_t i = 0; i < t->n_generic_args; i++) {
    if (type_has_generic_names(m, t->generic_args[i], owner, depth + 1u)) {
      return 1;
    }
  }
  for (size_t i = 0; i < t->n_assoc_bindings; i++) {
    if (type_has_generic_names(m, t->assoc_bindings[i].type, owner,
                               depth + 1u)) {
      return 1;
    }
  }
  for (size_t i = 0; i < t->n_param_types; i++) {
    if (type_has_generic_names(m, t->param_types[i], owner, depth + 1u)) {
      return 1;
    }
  }
  return type_has_generic_names(m, t->return_type, owner, depth + 1u);
}

static void rewrite_item(Mono *m, LangItem *it) {
  if (it == NULL || m->failed || it->n_generics > 0) {
    return;
  }
  switch (it->kind) {
    case LANG_ITEM_FN: {
      Env env;
      memset(&env, 0, sizeof(env));
      for (size_t i = 0; i < it->as.fn.n_params; i++) {
        rewrite_type_ptr(m, &it->as.fn.params[i].type);
        env_push(&env, it->as.fn.params[i].name,
                 it->as.fn.params[i].type);
      }
      rewrite_type_ptr(m, &it->as.fn.return_type);
      LangType *saved = m->cur_ret;
      m->cur_ret = it->as.fn.return_type;
      rewrite_contracts(m, &env, it);
      rewrite_block(m, &env, it->as.fn.body);
      m->cur_ret = saved;
      free(env.items);
      break;
    }
    case LANG_ITEM_TEST: {
      Env env;
      memset(&env, 0, sizeof(env));
      for (size_t i = 0; i < it->as.test_decl.n_params; i++) {
        rewrite_type_ptr(m, &it->as.test_decl.params[i].type);
        env_push(&env, it->as.test_decl.params[i].name,
                 it->as.test_decl.params[i].type);
      }
      rewrite_type_ptr(m, &it->as.test_decl.return_type);
      LangType *saved = m->cur_ret;
      m->cur_ret = it->as.test_decl.return_type;
      rewrite_block(m, &env, it->as.test_decl.body);
      m->cur_ret = saved;
      free(env.items);
      break;
    }
    case LANG_ITEM_STRUCT:
      for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
        rewrite_type_ptr(m, &it->as.struct_decl.fields[i].type);
      }
      break;
    case LANG_ITEM_ENUM:
      for (size_t i = 0; i < it->as.enum_decl.n_variants; i++) {
        LangVariant *v = &it->as.enum_decl.variants[i];
        for (size_t j = 0; j < v->n_payload; j++) {
          rewrite_type_ptr(m, &v->payload[j]);
        }
      }
      break;
    case LANG_ITEM_TYPE:
      rewrite_type_ptr(m, &it->as.type_decl.type);
      break;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL: {
      rewrite_type_ptr(m, &it->as.const_decl.type);
      Env env;
      memset(&env, 0, sizeof(env));
      rewrite_expr(m, &env, it->as.const_decl.init,
                   it->as.const_decl.type);
      free(env.items);
      break;
    }
    case LANG_ITEM_DROP: {
      rewrite_type_ptr(m, &it->as.drop_decl.type);
      Env env;
      memset(&env, 0, sizeof(env));
      env_push(&env, "self", it->as.drop_decl.type);
      LangType *saved = m->cur_ret;
      m->cur_ret = NULL;
      rewrite_block(m, &env, it->as.drop_decl.body);
      m->cur_ret = saved;
      free(env.items);
      break;
    }
    case LANG_ITEM_IMPL: {
      rewrite_type_ptr(m, &it->as.methods.for_type);
      if (it->as.methods.unchecked_requires != NULL) {
        Env renv;
        memset(&renv, 0, sizeof(renv));
        rewrite_expr(m, &renv, it->as.methods.unchecked_requires, NULL);
        free(renv.items);
      }
      for (size_t a = 0; a < it->as.methods.n_trait_args; a++) {
        rewrite_type_ptr(m, &it->as.methods.trait_args[a]);
      }
      for (size_t a = 0; a < it->as.methods.n_assoc; a++) {
        rewrite_type_ptr(m, &it->as.methods.assoc[a].type);
      }
      for (size_t i = 0; i < it->as.methods.n_methods; i++) {
        LangItem *mi = it->as.methods.methods[i];
        if (mi == NULL || mi->kind != LANG_ITEM_FN) {
          continue;
        }
        if (mi->n_generics > 0) {
          /* Generic methods are specialized per call site; only map an
           * explicit concrete `self` receiver so second-pass sema agrees with
           * the monomorphized impl target. */
          if (mi->as.fn.n_params > 0 && mi->as.fn.params != NULL &&
              mi->as.fn.params[0].name != NULL &&
              strcmp(mi->as.fn.params[0].name, "self") == 0) {
            rewrite_type_ptr(m, &mi->as.fn.params[0].type);
          }
          continue;
        }
        Env env;
        memset(&env, 0, sizeof(env));
        int has_self = 0;
        for (size_t p = 0; p < mi->as.fn.n_params; p++) {
          rewrite_type_ptr(m, &mi->as.fn.params[p].type);
          if (p == 0 && mi->as.fn.params[p].name != NULL &&
              strcmp(mi->as.fn.params[p].name, "self") == 0) {
            has_self = 1;
          }
          env_push(&env, mi->as.fn.params[p].name,
                   mi->as.fn.params[p].type);
        }
        if (!has_self) {
          env_push(&env, "self", it->as.methods.for_type);
        }
        rewrite_type_ptr(m, &mi->as.fn.return_type);
        LangType *saved = m->cur_ret;
        m->cur_ret = mi->as.fn.return_type;
        rewrite_block(m, &env, mi->as.fn.body);
        m->cur_ret = saved;
        free(env.items);
      }
      break;
    }
    case LANG_ITEM_EXTERN:
      for (size_t i = 0; i < it->as.extern_decl.n_params; i++) {
        rewrite_type_ptr(m, &it->as.extern_decl.params[i].type);
      }
      rewrite_type_ptr(m, &it->as.extern_decl.return_type);
      break;
    case LANG_ITEM_TRAIT:
      for (size_t i = 0; i < it->as.methods.n_methods; i++) {
        LangItem *mi = it->as.methods.methods[i];
        if (mi == NULL || mi->kind != LANG_ITEM_FN) {
          continue;
        }
        /* Map concrete generic-type references in trait signatures so the
         * second check pass agrees with monomorphized impl signatures;
         * declarations that still mention trait/method parameters stay raw. */
        for (size_t p = 0; p < mi->as.fn.n_params; p++) {
          LangType *pt = mi->as.fn.params[p].type;
          if (pt != NULL &&
              !type_has_generic_names(m, pt, it, 0) &&
              !type_has_generic_names(m, pt, mi, 0)) {
            rewrite_type_ptr(m, &mi->as.fn.params[p].type);
          }
        }
        LangType *rt = mi->as.fn.return_type;
        if (rt != NULL && !type_has_generic_names(m, rt, it, 0) &&
            !type_has_generic_names(m, rt, mi, 0)) {
          rewrite_type_ptr(m, &mi->as.fn.return_type);
        }
      }
      break;
    case LANG_ITEM_SERVICE:
    case LANG_ITEM_PROVIDER:
      break;
  }
}

static LangItem *mono_find_method_named(LangItem *owner, const char *name) {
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

/* VM execution runs monomorphization without sema, so attach trait default
 * method bodies to impl templates here too. Sema already attaches them on the
 * checked path; existing methods are skipped. */
static void mono_attach_default_methods(Mono *m) {
  for (size_t i = 0; i < m->n_orig && !m->failed; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") == 0) {
      continue;
    }
    const LangItem *trait = find_orig_item(m, LANG_ITEM_TRAIT, it->name);
    if (trait == NULL) {
      continue;
    }
    for (size_t t = 0; t < trait->as.methods.n_methods && !m->failed; t++) {
      LangItem *tm = trait->as.methods.methods[t];
      if (tm == NULL || tm->kind != LANG_ITEM_FN || tm->name == NULL ||
          tm->as.fn.body == NULL) {
        continue;
      }
      if (mono_find_method_named(it, tm->name) != NULL) {
        continue;
      }
      LangItem *derived = (LangItem *)m_alloc(m, sizeof(LangItem));
      if (derived == NULL) {
        return;
      }
      *derived = *tm;
      LangItem synth;
      mono_trait_default_owner(&synth, trait, it);
      if (tm->as.fn.n_params > 0 && tm->as.fn.params != NULL) {
        LangParam *ps = (LangParam *)m_alloc(
            m, sizeof(LangParam) * tm->as.fn.n_params);
        if (ps == NULL) {
          return;
        }
        for (size_t p = 0; p < tm->as.fn.n_params; p++) {
          ps[p] = tm->as.fn.params[p];
          ps[p].type = subst_type(m, ps[p].type, &synth,
                                  it->as.methods.trait_args,
                                  it->as.methods.n_trait_args, 0);
        }
        derived->as.fn.params = ps;
      }
      derived->as.fn.return_type =
          subst_type(m, tm->as.fn.return_type, &synth,
                     it->as.methods.trait_args,
                     it->as.methods.n_trait_args, 0);
      derived->as.fn.body = clone_trait_default_block(m, tm->as.fn.body,
                                                      trait, it);
      if (derived->as.fn.body == NULL) {
        return;
      }
      size_t n = it->as.methods.n_methods;
      LangItem **methods = (LangItem **)m_alloc(
          m, sizeof(LangItem *) * (n + 1u));
      if (methods == NULL) {
        return;
      }
      for (size_t k = 0; k < n; k++) {
        methods[k] = it->as.methods.methods[k];
      }
      methods[n] = derived;
      it->as.methods.methods = methods;
      it->as.methods.n_methods = n + 1u;
    }
  }
}

/* Resolve the trait that declares `mname` starting at `trait`, substituting
 * supertrait type arguments relative to `targs`. */
static const LangItem *mono_trait_method_owner(Mono *m, const LangItem *trait,
                                               LangType **targs, size_t ntargs,
                                               const char *mname,
                                               LangType ***out_args,
                                               size_t *out_n_args,
                                               unsigned depth) {
  if (m == NULL || trait == NULL || mname == NULL || depth > 32u) {
    return NULL;
  }
  for (size_t i = 0; i < trait->as.methods.n_methods; i++) {
    const LangItem *tm = trait->as.methods.methods[i];
    if (tm != NULL && tm->kind == LANG_ITEM_FN && tm->name != NULL &&
        strcmp(tm->name, mname) == 0) {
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
    const LangNamePath *sp = &trait->supertraits[sb].path;
    const char *sn = sp->count > 0 && sp->parts != NULL
                         ? sp->parts[sp->count - 1u]
                         : NULL;
    const LangItem *sup = mono_find_trait_decl(m, sn);
    if (sup == NULL) {
      continue;
    }
    LangType **sargs = NULL;
    size_t nsargs = trait->supertraits[sb].n_type_args;
    if (nsargs > 0) {
      sargs = (LangType **)m_alloc(m, sizeof(LangType *) * nsargs);
      if (sargs == NULL) {
        return NULL;
      }
      for (size_t a = 0; a < nsargs; a++) {
        sargs[a] = subst_type(m, trait->supertraits[sb].type_args[a], trait,
                              targs, ntargs, depth + 1u);
      }
    }
    const LangItem *found = mono_trait_method_owner(
        m, sup, sargs, nsargs, mname, out_args, out_n_args, depth + 1u);
    if (found != NULL) {
      return found;
    }
  }
  return NULL;
}

static int mono_annot_bound_method(Mono *m, const LangItem *ctx,
                                   const LangItem *outer, const char *gname,
                                   const char *mname, const char **out_trait,
                                   LangType ***out_args, size_t *out_n_args) {
  const LangItem *owners[2] = {ctx, outer};
  const LangItem *found_trait = NULL;
  LangType **found_args = NULL;
  size_t n_found_args = 0;
  int matches = 0;
  for (size_t oi = 0; oi < 2u; oi++) {
    const LangItem *owner = owners[oi];
    if (owner == NULL || owner->n_generics == 0) {
      continue;
    }
    for (size_t g = 0; g < owner->n_generics; g++) {
      if (owner->generics[g].name == NULL ||
          strcmp(owner->generics[g].name, gname) != 0) {
        continue;
      }
      for (size_t b = 0; b < owner->generics[g].n_bounds; b++) {
        const LangBound *bound = &owner->generics[g].bounds[b];
        const LangNamePath *bp = &bound->path;
        const char *tn = bp->count > 0 && bp->parts != NULL
                             ? bp->parts[bp->count - 1u]
                             : NULL;
        const LangItem *trait = mono_find_trait_decl(m, tn);
        if (trait == NULL) {
          continue;
        }
        LangType **targs = bound->type_args;
        size_t ntargs = bound->n_type_args;
        LangType **decl_args = NULL;
        size_t n_decl_args = 0;
        const LangItem *decl = mono_trait_method_owner(
            m, trait, targs, ntargs, mname, &decl_args, &n_decl_args, 0);
        if (decl == NULL || decl->name == NULL) {
          continue;
        }
        matches++;
        if (found_trait == NULL) {
          found_trait = decl;
          found_args = decl_args;
          n_found_args = n_decl_args;
        } else if (found_trait != decl) {
          matches = 2;
        }
      }
      break;
    }
  }
  if (matches != 1 || found_trait == NULL) {
    return 0;
  }
  *out_trait = found_trait->name;
  *out_args = found_args;
  *out_n_args = n_found_args;
  return 1;
}

static void mono_annot_expr(Mono *m, Env *env, LangExpr *e,
                            const LangItem *ctx, const LangItem *outer);

static void mono_annot_block(Mono *m, Env *env, const LangBlock *b,
                             const LangItem *ctx, const LangItem *outer) {
  if (b == NULL || m->failed) {
    return;
  }
  size_t mark = env->n;
  for (size_t i = 0; i < b->count; i++) {
    const LangStmt *st = b->stmts[i];
    if (st == NULL) {
      continue;
    }
    switch (st->kind) {
      case LANG_STMT_LOCAL: {
        mono_annot_expr(m, env, st->as.local.init, ctx, outer);
        size_t lmark = env->n;
        env_push(env, st->as.local.name, st->as.local.type);
        (void)lmark;
        break;
      }
      case LANG_STMT_EXPR:
        mono_annot_expr(m, env, st->as.expr_stmt.expr, ctx, outer);
        break;
      case LANG_STMT_IF:
        mono_annot_expr(m, env, st->as.if_stmt.cond, ctx, outer);
        mono_annot_block(m, env, st->as.if_stmt.then_block, ctx, outer);
        if (st->as.if_stmt.else_if != NULL) {
          LangBlock tmp;
          memset(&tmp, 0, sizeof(tmp));
          LangStmt *one = st->as.if_stmt.else_if;
          tmp.stmts = &one;
          tmp.count = 1;
          mono_annot_block(m, env, &tmp, ctx, outer);
        }
        mono_annot_block(m, env, st->as.if_stmt.else_block, ctx, outer);
        break;
      case LANG_STMT_WHILE:
        mono_annot_expr(m, env, st->as.while_stmt.cond, ctx, outer);
        mono_annot_block(m, env, st->as.while_stmt.body, ctx, outer);
        break;
      case LANG_STMT_FOR: {
        mono_annot_expr(m, env, st->as.for_stmt.iter, ctx, outer);
        size_t fmark = env->n;
        env_push(env, st->as.for_stmt.var, NULL);
        mono_annot_block(m, env, st->as.for_stmt.body, ctx, outer);
        env->n = fmark;
        break;
      }
      case LANG_STMT_LOOP:
        mono_annot_block(m, env, st->as.loop_stmt.body, ctx, outer);
        break;
      case LANG_STMT_RETURN:
        mono_annot_expr(m, env, st->as.return_stmt.value, ctx, outer);
        break;
      case LANG_STMT_DEFER:
        mono_annot_block(m, env, st->as.defer_stmt.body, ctx, outer);
        break;
      case LANG_STMT_MATCH:
        mono_annot_expr(m, env, st->as.match_stmt.scrutinee, ctx, outer);
        for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
          const LangMatchArm *arm = &st->as.match_stmt.arms[a];
          size_t amark = env->n;
          mono_annot_expr(m, env, arm->guard, ctx, outer);
          mono_annot_block(m, env, arm->block, ctx, outer);
          mono_annot_expr(m, env, arm->expr, ctx, outer);
          env->n = amark;
        }
        break;
      case LANG_STMT_UNCHECKED:
        mono_annot_expr(m, env, st->as.unchecked_stmt.requires, ctx, outer);
        mono_annot_block(m, env, st->as.unchecked_stmt.body, ctx, outer);
        break;
      case LANG_STMT_SCOPE:
        mono_annot_block(m, env, st->as.scope_stmt.body, ctx, outer);
        break;
      default:
        break;
    }
  }
  env->n = mark;
}

static void mono_annot_expr(Mono *m, Env *env, LangExpr *e,
                            const LangItem *ctx, const LangItem *outer) {
  if (e == NULL || m->failed) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_UNARY:
      mono_annot_expr(m, env, e->as.unary.operand, ctx, outer);
      break;
    case LANG_EXPR_BINARY:
      mono_annot_expr(m, env, e->as.binary.lhs, ctx, outer);
      mono_annot_expr(m, env, e->as.binary.rhs, ctx, outer);
      break;
    case LANG_EXPR_ASSIGN:
      mono_annot_expr(m, env, e->as.assign.target, ctx, outer);
      mono_annot_expr(m, env, e->as.assign.value, ctx, outer);
      break;
    case LANG_EXPR_CALL: {
      LangExpr *callee = e->as.call.callee;
      for (size_t a = 0; a < e->as.call.n_args; a++) {
        mono_annot_expr(m, env, e->as.call.args[a], ctx, outer);
      }
      if (callee != NULL && callee->kind == LANG_EXPR_FIELD) {
        LangExpr *base = callee->as.field.base;
        mono_annot_expr(m, env, base, ctx, outer);
        if (base != NULL && callee->as.field.field != NULL) {
          LangType *recv = infer_expr_type(m, env, base);
          if (recv != NULL && recv->kind == LANG_TYPE_NAMED &&
              recv->path.count == 1 && recv->path.parts != NULL &&
              recv->path.parts[0] != NULL && recv->n_generic_args == 0) {
            const char *tr = NULL;
            LangType **targs = NULL;
            size_t ntargs = 0;
            if (mono_annot_bound_method(m, ctx, outer, recv->path.parts[0],
                                        callee->as.field.field, &tr, &targs,
                                        &ntargs)) {
              e->as.call.method_trait = tr;
              if (ntargs > 0) {
                LangType **copy =
                    (LangType **)m_alloc(m, sizeof(LangType *) * ntargs);
                if (copy == NULL) {
                  return;
                }
                for (size_t a = 0; a < ntargs; a++) {
                  copy[a] = targs[a];
                }
                e->as.call.method_trait_args = copy;
                e->as.call.n_method_trait_args = ntargs;
              }
            }
          }
        }
      } else {
        mono_annot_expr(m, env, callee, ctx, outer);
      }
      break;
    }
    case LANG_EXPR_INDEX:
      mono_annot_expr(m, env, e->as.index.base, ctx, outer);
      mono_annot_expr(m, env, e->as.index.index, ctx, outer);
      break;
    case LANG_EXPR_FIELD:
      mono_annot_expr(m, env, e->as.field.base, ctx, outer);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        mono_annot_expr(m, env, e->as.array.elems[i], ctx, outer);
      }
      break;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        mono_annot_expr(m, env, e->as.tuple.elems[i], ctx, outer);
      }
      break;
    case LANG_EXPR_BLOCK:
      mono_annot_block(m, env, e->as.block.block, ctx, outer);
      break;
    case LANG_EXPR_CAST:
      mono_annot_expr(m, env, e->as.cast.operand, ctx, outer);
      break;
    case LANG_EXPR_TRY:
      mono_annot_expr(m, env, e->as.try_expr.operand, ctx, outer);
      break;
    case LANG_EXPR_COALESCE:
      mono_annot_expr(m, env, e->as.coalesce.lhs, ctx, outer);
      mono_annot_expr(m, env, e->as.coalesce.rhs, ctx, outer);
      break;
    case LANG_EXPR_SPAWN:
      mono_annot_expr(m, env, e->as.spawn.delay, ctx, outer);
      mono_annot_expr(m, env, e->as.spawn.call, ctx, outer);
      break;
    case LANG_EXPR_TIMER:
      mono_annot_expr(m, env, e->as.timer.call, ctx, outer);
      break;
    default:
      break;
  }
}

static void mono_annotate_generic_calls(Mono *m) {
  if (m == NULL) {
    return;
  }
  for (size_t i = 0; i < m->n_orig && !m->failed; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL) {
      continue;
    }
    if (it->kind == LANG_ITEM_FN) {
      Env env;
      memset(&env, 0, sizeof(env));
      for (size_t p = 0; p < it->as.fn.n_params; p++) {
        env_push(&env, it->as.fn.params[p].name,
                 it->as.fn.params[p].type);
      }
      mono_annot_block(m, &env, it->as.fn.body, it, NULL);
      free(env.items);
    } else if (it->kind == LANG_ITEM_IMPL || it->kind == LANG_ITEM_TRAIT) {
      if (it->kind == LANG_ITEM_IMPL &&
          it->as.methods.unchecked_requires != NULL) {
        Env req_env;
        memset(&req_env, 0, sizeof(req_env));
        mono_annot_expr(m, &req_env, it->as.methods.unchecked_requires, it,
                        NULL);
        free(req_env.items);
      }
      for (size_t m_i = 0; m_i < it->as.methods.n_methods && !m->failed;
           m_i++) {
        LangItem *mi = it->as.methods.methods[m_i];
        if (mi == NULL || mi->kind != LANG_ITEM_FN ||
            mi->as.fn.body == NULL) {
          continue;
        }
        Env env;
        memset(&env, 0, sizeof(env));
        int has_self = mi->as.fn.n_params > 0 && mi->as.fn.params != NULL &&
                       mi->as.fn.params[0].name != NULL &&
                       strcmp(mi->as.fn.params[0].name, "self") == 0;
        if (!has_self && it->kind == LANG_ITEM_IMPL) {
          env_push(&env, "self", it->as.methods.for_type);
        }
        for (size_t p = 0; p < mi->as.fn.n_params; p++) {
          env_push(&env, mi->as.fn.params[p].name,
                   mi->as.fn.params[p].type);
        }
        mono_annot_block(m, &env, mi->as.fn.body, mi, it);
        free(env.items);
      }
    }
  }
}

int lang_monomorphize_module(LangModule *module, int rewrite_str_ops,
                             size_t *out_created, LangDiag *diag) {
  if (out_created != NULL) {
    *out_created = 0;
  }
  if (module == NULL) {
    return 0;
  }
  if (lang_module_prepare_tuples(module) != 0) {
    if (diag != NULL) {
      LangSpan sp;
      memset(&sp, 0, sizeof(sp));
      sp.line = 1;
      sp.column = 1;
      sp.end_line = 1;
      sp.end_column = 2;
      (void)lang_diag_set(diag, "E0000", module->path != NULL ? module->path
                                                             : "<input>",
                          sp, "%s", "out of memory preparing tuple types");
    }
    return 1;
  }
  Mono m;
  memset(&m, 0, sizeof(m));
  m.mod = module;
  m.diag = diag;
  m.rewrite_str_ops = rewrite_str_ops;
  m.n_orig = module->n_items;
  size_t n_start = module->n_items;
  mono_attach_default_methods(&m);
  (void)mono_validate_marker_impls(&m);
  mono_annotate_generic_calls(&m);
  for (size_t i = 0; i < m.n_orig && !m.failed; i++) {
    rewrite_item(&m, module->items[i]);
  }
  for (size_t i = 0; i < m.n_new && !m.failed; i++) {
    rewrite_item(&m, m.new_items[i]);
  }
  if (!m.failed) {
    dyn_finish(&m);
  }
  if (!m.failed && m.n_new > 0) {
    size_t total = module->n_items + m.n_new;
    LangItem **items =
        (LangItem **)lang_arena_alloc(&module->arena,
                                      sizeof(LangItem *) * total);
    if (items == NULL) {
      m.failed = 1;
    } else {
      for (size_t i = 0; i < module->n_items; i++) {
        items[i] = module->items[i];
      }
      for (size_t i = 0; i < m.n_new; i++) {
        items[module->n_items + i] = m.new_items[i];
      }
      module->items = items;
      module->n_items = total;
    }
  }
  size_t created = m.n_new;
  for (size_t i = 0; i < m.n_dyns; i++) {
    free(m.dyns[i].vars);
  }
  free(m.dyns);
  free(m.upcasts);
  free(m.insts);
  free(m.new_items);
  if (out_created != NULL) {
    *out_created = created;
  }
  (void)n_start;
  return m.failed ? 1 : 0;
}
