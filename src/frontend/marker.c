#include "marker.h"

#include <stdio.h>
#include <string.h>

#define LANG_MARKER_MAX_DEPTH 64u
#define LANG_MARKER_MAX_ACTIVE 48u
#define LANG_MARKER_KEY_CAP 384u

typedef struct MarkerState {
  const LangMarkerCallbacks *cb;
  char active[LANG_MARKER_MAX_ACTIVE][LANG_MARKER_KEY_CAP];
  size_t n_active;
} MarkerState;

const char *lang_marker_name(LangMarker marker) {
  return marker == LANG_MARKER_SEND ? "Send" : "Share";
}

int lang_marker_name_kind(const char *name, LangMarker *out) {
  if (name == NULL) {
    return 0;
  }
  if (strcmp(name, "Send") == 0) {
    if (out != NULL) {
      *out = LANG_MARKER_SEND;
    }
    return 1;
  }
  if (strcmp(name, "Share") == 0) {
    if (out != NULL) {
      *out = LANG_MARKER_SHARE;
    }
    return 1;
  }
  return 0;
}

static const char *marker_path_last(const LangNamePath *path) {
  if (path == NULL || path->count == 0 || path->parts == NULL) {
    return NULL;
  }
  return path->parts[path->count - 1u];
}

int lang_marker_trait_implies(const LangModule *mod, const char *trait_name,
                              LangMarker marker, unsigned depth) {
  if (trait_name == NULL || depth > 32u) {
    return 0;
  }
  if (strcmp(trait_name, lang_marker_name(marker)) == 0) {
    return 1;
  }
  if (mod == NULL) {
    return 0;
  }
  const LangItem *trait = NULL;
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_TRAIT && it->name != NULL &&
        strcmp(it->name, trait_name) == 0) {
      trait = it;
      break;
    }
  }
  if (trait == NULL) {
    return 0;
  }
  for (size_t i = 0; i < trait->n_supertraits; i++) {
    const char *sn = marker_path_last(&trait->supertraits[i].path);
    if (lang_marker_trait_implies(mod, sn, marker, depth + 1u)) {
      return 1;
    }
  }
  return 0;
}

static int marker_type_rec(MarkerState *st, LangType *t, LangMarker marker,
                           unsigned depth) {
  if (t == NULL || depth > LANG_MARKER_MAX_DEPTH) {
    return 0;
  }
  if (t->is_view) {
    return 0;
  }
  if (st->cb->explicit_impl != NULL &&
      st->cb->explicit_impl(st->cb->ctx, t, marker, depth)) {
    return 1;
  }
  if (t->kind != LANG_TYPE_NAMED) {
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
        return 1;
      case LANG_TYPE_FN:
      case LANG_TYPE_ERROR:
        return 0;
      case LANG_TYPE_ARRAY:
        return marker_type_rec(st, t->elem, marker, depth + 1u);
      case LANG_TYPE_NAMED:
        break;
    }
    return 0;
  }
  if (st->cb->generic_param != NULL) {
    int out = 0;
    if (st->cb->generic_param(st->cb->ctx, t, marker, &out)) {
      return out;
    }
  }
  if (lang_type_is_timer(t)) {
    return marker == LANG_MARKER_SEND;
  }
  const char *name = marker_path_last(&t->path);
  LangBuiltinGeneric bg = LANG_BG_NONE;
  if (lang_type_is_builtin_generic(t, &bg)) {
    if (t->n_generic_args != 1 || t->generic_args == NULL ||
        t->generic_args[0] == NULL) {
      return 0;
    }
    LangType *arg = t->generic_args[0];
    if (bg == LANG_BG_CHAN || bg == LANG_BG_MUTEX) {
      return marker_type_rec(st, arg, LANG_MARKER_SEND, depth + 1u);
    }
    if (bg == LANG_BG_ATOMIC || bg == LANG_BG_RWLOCK) {
      return marker_type_rec(st, arg, LANG_MARKER_SEND, depth + 1u) &&
             marker_type_rec(st, arg, LANG_MARKER_SHARE, depth + 1u);
    }
    if (bg == LANG_BG_TASK) {
      return marker == LANG_MARKER_SEND &&
             marker_type_rec(st, arg, LANG_MARKER_SEND, depth + 1u);
    }
    return 0;
  }
  if (t->is_ptr) {
    return 0;
  }
  if (t->is_box) {
    if (t->n_generic_args != 1 || t->generic_args == NULL ||
        t->generic_args[0] == NULL) {
      return 0;
    }
    return marker_type_rec(st, t->generic_args[0], marker, depth + 1u);
  }
  if (t->is_dyn) {
    return 0;
  }
  int is_builtin_ptr_name = name != NULL && strcmp(name, "ptr") == 0 &&
                            t->n_generic_args == 1;
  if (is_builtin_ptr_name && t->path.count == 1) {
    return 0;
  }
  const LangItem *item = NULL;
  LangType **args = NULL;
  size_t n_args = 0;
  int found = 0;
  if (st->cb->lookup_nominal != NULL) {
    found = st->cb->lookup_nominal(st->cb->ctx, t, &item, &args, &n_args);
  }
  if (!found) {
    if (name != NULL && t->path.count == 1 &&
        strcmp(name, "Box") == 0 && t->n_generic_args == 1 &&
        t->generic_args != NULL && t->generic_args[0] != NULL) {
      return marker_type_rec(st, t->generic_args[0], marker, depth + 1u);
    }
    return 0;
  }
  if (item == NULL) {
    return 0;
  }
  if (item->kind != LANG_ITEM_STRUCT && item->kind != LANG_ITEM_ENUM &&
      item->kind != LANG_ITEM_TYPE) {
    return 0;
  }
  if (item->n_generics > 0) {
    if (args == NULL || n_args != item->n_generics) {
      return 0;
    }
  }
  char key[LANG_MARKER_KEY_CAP];
  int kn = snprintf(key, sizeof(key), "%c:", marker == LANG_MARKER_SEND ? 'S'
                                                                         : 'H');
  if (kn < 0) {
    return 0;
  }
  size_t klen = (size_t)kn < sizeof(key) ? (size_t)kn : sizeof(key) - 1u;
  char tbuf[LANG_MARKER_KEY_CAP];
  lang_type_format(t, tbuf, sizeof(tbuf));
  size_t tlen = strnlen(tbuf, sizeof(tbuf) - 1u);
  size_t avail = sizeof(key) - klen - 1u;
  if (tlen > avail) {
    tlen = avail;
  }
  memcpy(key + klen, tbuf, tlen);
  key[klen + tlen] = '\0';
  for (size_t i = 0; i < st->n_active; i++) {
    if (strcmp(st->active[i], key) == 0) {
      return 1;
    }
  }
  if (st->n_active >= LANG_MARKER_MAX_ACTIVE) {
    return 0;
  }
  memcpy(st->active[st->n_active], key, sizeof(key));
  st->n_active++;
  int ok = 1;
  if (item->kind == LANG_ITEM_STRUCT) {
    for (size_t f = 0; f < item->as.struct_decl.n_fields && ok; f++) {
      LangType *ft = item->as.struct_decl.fields[f].type;
      if (item->n_generics > 0 && st->cb->subst != NULL) {
        ft = st->cb->subst(st->cb->ctx, ft, item, args, n_args);
      }
      if (!marker_type_rec(st, ft, marker, depth + 1u)) {
        ok = 0;
      }
    }
  } else if (item->kind == LANG_ITEM_ENUM) {
    for (size_t v = 0; v < item->as.enum_decl.n_variants && ok; v++) {
      const LangVariant *var = &item->as.enum_decl.variants[v];
      for (size_t p = 0; p < var->n_payload && ok; p++) {
        LangType *pt = var->payload[p];
        if (item->n_generics > 0 && st->cb->subst != NULL) {
          pt = st->cb->subst(st->cb->ctx, pt, item, args, n_args);
        }
        if (!marker_type_rec(st, pt, marker, depth + 1u)) {
          ok = 0;
        }
      }
    }
  } else {
    LangType *at = item->as.type_decl.type;
    if (at == NULL) {
      ok = 0;
    } else {
      if (item->n_generics > 0 && st->cb->subst != NULL) {
        at = st->cb->subst(st->cb->ctx, at, item, args, n_args);
      }
      ok = marker_type_rec(st, at, marker, depth + 1u);
    }
  }
  st->n_active--;
  return ok;
}

int lang_marker_satisfied(const LangMarkerCallbacks *cb, LangType *t,
                          LangMarker marker) {
  if (cb == NULL) {
    return 0;
  }
  MarkerState st;
  memset(&st, 0, sizeof(st));
  st.cb = cb;
  return marker_type_rec(&st, t, marker, 0);
}
