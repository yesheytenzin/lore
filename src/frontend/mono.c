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
  const char *trait;
  const char *enum_name;
  DynVariant *vars;
  size_t n_vars;
  size_t cap_vars;
} DynTrait;

typedef struct Mono {
  LangModule *mod;
  LangDiag *diag;
  DynTrait *dyns;
  size_t n_dyns;
  size_t cap_dyns;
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
static void rewrite_expr(Mono *m, Env *env, LangExpr *e,
                         LangType *expected);
static void rewrite_block(Mono *m, Env *env, LangBlock *b);
static void rewrite_item(Mono *m, LangItem *it);
static int type_has_generic_names(Mono *m, LangType *t, LangItem *owner,
                                  unsigned depth);
static const char *dyn_enum_name_for_trait(Mono *m, const char *trait);
static const char *dyn_register_variant(Mono *m, const char *trait,
                                        LangType *concrete, LangSpan span);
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

static LangType *mono_resolve_assoc_projection(Mono *m,
                                               const LangGenericParam *gp,
                                               const char *assoc,
                                               LangType *actual,
                                               unsigned depth) {
  if (m == NULL || gp == NULL || assoc == NULL || actual == NULL ||
      depth > 32u) {
    return NULL;
  }
  const LangItem *trait = NULL;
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
    for (size_t a = 0; a < cand->as.methods.n_assoc; a++) {
      if (cand->as.methods.assoc[a].name != NULL &&
          strcmp(cand->as.methods.assoc[a].name, assoc) == 0) {
        trait = cand;
        break;
      }
    }
    if (trait != NULL) {
      break;
    }
  }
  if (trait == NULL || trait->name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_orig; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, trait->name) != 0) {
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
    for (size_t a = 0; a < it->as.methods.n_assoc; a++) {
      LangAssocType *at = &it->as.methods.assoc[a];
      if (at->name != NULL && at->type != NULL &&
          strcmp(at->name, assoc) == 0) {
        LangType *bt = at->type;
        if (ni > 0) {
          bt = subst_type(m, bt, it, tmp, ni, depth + 1u);
        }
        free(tmp);
        return bt;
      }
    }
    free(tmp);
  }
  return NULL;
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
              m, &owner->generics[i], t->path.parts[1], actual, depth + 1u);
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
      if (strcmp(t->path.parts[0], owner->generics[i].name) == 0) {
        if (i < n_args && args[i] != NULL) {
          return args[i];
        }
        return t;
      }
    }
  }
  if (t->kind == LANG_TYPE_NAMED) {
    if (t->n_generic_args == 0) {
      return t;
    }
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
    nt->path = clone_path(m, &t->path);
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
      const char *tn = t->path.count > 0 && t->path.parts != NULL
                           ? t->path.parts[t->path.count - 1u]
                           : NULL;
      if (tn == NULL) {
        return t;
      }
      const char *en = dyn_enum_name_for_trait(m, tn);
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
      return t;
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
    free(args);
    if (inst == NULL) {
      return t;
    }
    LangType *nt = (LangType *)m_alloc(m, sizeof(LangType));
    if (nt == NULL) {
      return t;
    }
    *nt = *t;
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

static DynTrait *dyn_find_trait(Mono *m, const char *trait, int create) {
  if (m == NULL || trait == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < m->n_dyns; i++) {
    if (m->dyns[i].trait != NULL && strcmp(m->dyns[i].trait, trait) == 0) {
      return &m->dyns[i];
    }
  }
  if (!create) {
    return NULL;
  }
  if (m->n_dyns == m->cap_dyns) {
    size_t nc = m->cap_dyns == 0 ? 4u : m->cap_dyns * 2u;
    DynTrait *grown =
        (DynTrait *)realloc(m->dyns, nc * sizeof(DynTrait));
    if (grown == NULL) {
      m->failed = 1;
      return NULL;
    }
    m->dyns = grown;
    m->cap_dyns = nc;
  }
  DynTrait *d = &m->dyns[m->n_dyns++];
  memset(d, 0, sizeof(*d));
  d->trait = m_strdup(m, trait);
  StrBuf sb;
  memset(&sb, 0, sizeof(sb));
  sb_puts(&sb, "__lang_dyn_");
  sb_puts(&sb, trait);
  if (sb.oom || sb.data == NULL) {
    sb_free(&sb);
    m->failed = 1;
    return NULL;
  }
  d->enum_name = m_strdup(m, sb.data);
  sb_free(&sb);
  return d;
}

static const char *dyn_enum_name_for_trait(Mono *m, const char *trait) {
  DynTrait *d = dyn_find_trait(m, trait, 1);
  return d != NULL ? d->enum_name : NULL;
}

static int dyn_impl_exists(Mono *m, const char *trait, LangType *concrete,
                           LangSpan span) {
  int found = 0;
  for (size_t i = 0; i < m->n_orig && !found; i++) {
    LangItem *it = m->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, trait) != 0 || it->as.methods.for_type == NULL) {
      continue;
    }
    if (it->n_generics > 0) {
      LangType **tmp = (LangType **)calloc(it->n_generics, sizeof(LangType *));
      if (tmp == NULL) {
        m->failed = 1;
        return 0;
      }
      int ok = unify_template_type(m, it->as.methods.for_type, concrete, it,
                                   tmp, it->n_generics);
      if (ok) {
        for (size_t k = 0; k < it->n_generics; k++) {
          if (tmp[k] == NULL) {
            ok = 0;
            break;
          }
        }
      }
      if (ok) {
        found = 1;
        (void)instantiate(m, it, tmp, it->n_generics, span);
      }
      free(tmp);
    } else if (mono_type_keys_equal(it->as.methods.for_type, concrete)) {
      found = 1;
    }
  }
  return found;
}

static const char *dyn_register_variant(Mono *m, const char *trait,
                                        LangType *concrete, LangSpan span) {
  if (m == NULL || trait == NULL || concrete == NULL) {
    return NULL;
  }
  DynTrait *d = dyn_find_trait(m, trait, 1);
  if (d == NULL) {
    return NULL;
  }
  if (!dyn_impl_exists(m, trait, concrete, span)) {
    char tb[128];
    lang_type_format(concrete, tb, sizeof(tb));
    m_error(m, span, "E0200",
            "type '%s' does not implement trait '%s' for trait object coercion",
            tb, trait);
    return NULL;
  }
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

static void dyn_finish(Mono *m) {
  if (m == NULL || m->failed) {
    return;
  }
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
    for (size_t mi = 0; mi < trait->as.methods.n_methods && !m->failed;
         mi++) {
      const LangItem *tm = trait->as.methods.methods[mi];
      if (tm == NULL || tm->kind != LANG_ITEM_FN || tm->name == NULL ||
          tm->n_generics > 0) {
        continue;
      }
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
      sb_puts(&hb, d->trait);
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
        ps[1u + (p - start)].type =
            map_type(m, tm->as.fn.params[p].type);
      }
      hf->as.fn.params = ps;
      hf->as.fn.n_params = np;
      LangType *ret = tm->as.fn.return_type != NULL
                          ? map_type(m, tm->as.fn.return_type)
                          : NULL;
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
        LangExpr *fld = (LangExpr *)m_alloc(m, sizeof(LangExpr));
        if (mc == NULL || fld == NULL) {
          return;
        }
        memset(mc, 0, sizeof(*mc));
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
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
      break;
    case LANG_EXPR_PATH:
      ne->as.path.path = clone_path(m, &e->as.path.path);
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

LangBlock *lang_mono_clone_block(LangModule *module, const LangBlock *b) {
  if (module == NULL || b == NULL) {
    return NULL;
  }
  Mono m;
  memset(&m, 0, sizeof(m));
  m.mod = module;
  return clone_block(&m, b, NULL, NULL, 0);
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
  synth->kind = LANG_ITEM_FN;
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
  if (base == NULL || base->kind != LANG_TYPE_NAMED || base->path.count == 0 ||
      base->path.parts == NULL || field == NULL) {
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
      int rewritten = 0;
      for (size_t i = 0; i < m->n_orig && !rewritten && !m->failed; i++) {
        LangItem *it = m->mod->items[i];
        if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
            strcmp(it->name, "From") == 0) {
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
        if (mm != NULL && !rewritten) {
          size_t pstart = 0;
          if (mm->as.fn.n_params > 0 && mm->as.fn.params != NULL &&
              mm->as.fn.params[0].name != NULL &&
              strcmp(mm->as.fn.params[0].name, "self") == 0) {
            pstart = 1;
          }
          size_t nm = mm->n_generics;
          if (nm > 0) {
            LangType **margs = (LangType **)calloc(nm, sizeof(LangType *));
            if (margs == NULL) {
              m->failed = 1;
              break;
            }
            int full = 1;
            int explicit_margs =
                e->as.call.n_type_args == nm &&
                e->as.call.type_args != NULL;
            if (explicit_margs) {
              for (size_t k = 0; k < nm; k++) {
                margs[k] = map_type(m, e->as.call.type_args[k]);
              }
            } else {
              for (size_t a = 0; a < e->as.call.n_args; a++) {
                if (pstart + a >= mm->as.fn.n_params) {
                  break;
                }
                LangType *pt = mm->as.fn.params[pstart + a].type;
                if (ni > 0) {
                  pt = subst_type(m, pt, it, iargs, ni, 0);
                }
                LangType *at = e->as.call.args[a]->type;
                if (at == NULL) {
                  at = infer_expr_type(m, env, e->as.call.args[a]);
                }
                if (at != NULL && pt != NULL) {
                  (void)unify_template_type(m, pt, at, mm, margs, nm);
                }
              }
              LangType *rt = mm->as.fn.return_type;
              if (ni > 0) {
                rt = subst_type(m, rt, it, iargs, ni, 0);
              }
              if (rt != NULL && expected != NULL) {
                (void)unify_template_type(m, rt, expected, mm, margs, nm);
              }
            }
            for (size_t k = 0; k < nm; k++) {
              if (margs[k] == NULL) {
                full = 0;
                break;
              }
            }
            if (full) {
              LangItem *inst = mono_instantiate_impl_method(
                  m, it, i, mm, chosen_j, iargs, ni, margs, nm);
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
            break;
          }
          if (ni > 0) {
            (void)instantiate(m, it, iargs, ni, e->span);
            rewritten = 0; /* dispatch still resolved by IR/VM */
            break;
          }
          break;
        }
        free(iargs);
      }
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
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        rewrite_expr(m, env, e->as.array.elems[i], NULL);
      }
      break;
    case LANG_EXPR_BLOCK:
      rewrite_block(m, env, e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      rewrite_expr(m, env, e->as.cast.operand, NULL);
      rewrite_type_ptr(m, &e->as.cast.type);
      break;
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
      rewrite_expr(m, env, e->as.spawn.call, NULL);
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
  if (actual->is_dyn) {
    return;
  }
  if (type_is_dyn_enum(target) && actual->kind == LANG_TYPE_NAMED &&
      actual->path.count > 0 && actual->path.parts != NULL &&
      actual->path.parts[actual->path.count - 1u] != NULL &&
      strcmp(actual->path.parts[actual->path.count - 1u],
             target->path.parts[target->path.count - 1u]) == 0) {
    return;
  }
  const char *trait = target->path.count > 0 && target->path.parts != NULL
                          ? target->path.parts[target->path.count - 1u]
                          : NULL;
  if (trait != NULL && strncmp(trait, "__lang_dyn_", 11) == 0) {
    trait += 11;
  }
  if (trait == NULL) {
    m_error(m, e->span, "E0200", "invalid trait object type");
    return;
  }
  const char *enum_name = dyn_enum_name_for_trait(m, trait);
  const char *vname = dyn_register_variant(m, trait, actual, e->span);
  if (m->failed || enum_name == NULL || vname == NULL) {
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
  parts[0] = enum_name;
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
  e->type = make_named_type(m, enum_name, sp);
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
  if (t->kind == LANG_TYPE_NAMED && t->path.count == 1 &&
      t->path.parts != NULL && t->path.parts[0] != NULL) {
    for (size_t i = 0; i < owner->n_generics; i++) {
      if (owner->generics[i].name != NULL &&
          strcmp(owner->generics[i].name, t->path.parts[0]) == 0) {
        return 1;
      }
    }
    for (size_t i = 0; i < owner->as.methods.n_assoc; i++) {
      if (owner->as.methods.assoc[i].name != NULL &&
          strcmp(owner->as.methods.assoc[i].name, t->path.parts[0]) == 0) {
        return 1;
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
        for (size_t p = 0; p < mi->as.fn.n_params; p++) {
          rewrite_type_ptr(m, &mi->as.fn.params[p].type);
          env_push(&env, mi->as.fn.params[p].name,
                   mi->as.fn.params[p].type);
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
  Mono m;
  memset(&m, 0, sizeof(m));
  m.mod = module;
  m.diag = diag;
  m.rewrite_str_ops = rewrite_str_ops;
  m.n_orig = module->n_items;
  size_t n_start = module->n_items;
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
  free(m.insts);
  free(m.new_items);
  if (out_created != NULL) {
    *out_created = created;
  }
  (void)n_start;
  return m.failed ? 1 : 0;
}
