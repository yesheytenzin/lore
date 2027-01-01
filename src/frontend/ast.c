#include "ast.h"

#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct LangArenaBlock {
  LangArenaBlock *next;
  size_t used;
  size_t cap;
  unsigned char *data;
};

static size_t align_up(size_t n) {
  size_t a = _Alignof(max_align_t);
  return (n + a - 1u) & ~(a - 1u);
}

void lang_arena_init(LangArena *arena) {
  if (arena != NULL) {
    arena->head = NULL;
  }
}

void *lang_arena_alloc(LangArena *arena, size_t size) {
  if (arena == NULL) {
    return NULL;
  }
  if (size == 0) {
    size = 1;
  }
  size_t aligned = align_up(size);
  if (aligned < size) {
    return NULL;
  }
  LangArenaBlock *blk = arena->head;
  if (blk == NULL || blk->cap - blk->used < aligned) {
    size_t cap = 4096;
    if (aligned > cap) {
      cap = aligned;
    }
    LangArenaBlock *nb = (LangArenaBlock *)malloc(sizeof(LangArenaBlock));
    if (nb == NULL) {
      return NULL;
    }
    unsigned char *data = (unsigned char *)malloc(cap);
    if (data == NULL) {
      free(nb);
      return NULL;
    }
    nb->next = arena->head;
    nb->used = 0;
    nb->cap = cap;
    nb->data = data;
    arena->head = nb;
    blk = nb;
  }
  void *ptr = blk->data + blk->used;
  blk->used += aligned;
  memset(ptr, 0, aligned);
  return ptr;
}

char *lang_arena_strndup(LangArena *arena, const char *s, size_t n) {
  char *out = (char *)lang_arena_alloc(arena, n + 1u);
  if (out == NULL) {
    return NULL;
  }
  if (n > 0 && s != NULL) {
    memcpy(out, s, n);
  }
  out[n] = '\0';
  return out;
}

void lang_arena_free(LangArena *arena) {
  if (arena == NULL) {
    return;
  }
  LangArenaBlock *blk = arena->head;
  while (blk != NULL) {
    LangArenaBlock *next = blk->next;
    free(blk->data);
    free(blk);
    blk = next;
  }
  arena->head = NULL;
}

void lang_arena_adopt(LangArena *dst, LangArena *src) {
  if (dst == NULL || src == NULL || src->head == NULL) {
    return;
  }
  /* Append at the tail so dst keeps allocating from its current block. */
  LangArenaBlock **tail = &dst->head;
  while (*tail != NULL) {
    tail = &(*tail)->next;
  }
  *tail = src->head;
  src->head = NULL;
}

static const LangBuiltinFnSig k_builtin_fns[] = {
    {"print_str", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_i32", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_i64", 1, LANG_TYPE_I64, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_u32", 1, LANG_TYPE_U32, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_u64", 1, LANG_TYPE_U64, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_bool", 1, LANG_TYPE_BOOL, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"print_nl", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"eprint_str", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"eprint_nl", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"assert", 1, LANG_TYPE_BOOL, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"str_len", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_USIZE},
    {"str_concat", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_STR},
    {"os_args_count", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_arg", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_env", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_env_exists", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_BOOL},
    {"os_exit", 1, LANG_TYPE_I32, LANG_TYPE_VOID, LANG_TYPE_VOID},
    {"os_cwd", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_chdir", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_file_exists", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_BOOL},
    {"os_file_read", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_STR},
    {"os_file_write", 2, LANG_TYPE_STR, LANG_TYPE_STR, LANG_TYPE_I32},
    {"os_file_remove", 1, LANG_TYPE_STR, LANG_TYPE_VOID, LANG_TYPE_I32},
    {"os_wall_time_secs", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_I64},
    {"os_wall_time_ns", 0, LANG_TYPE_VOID, LANG_TYPE_VOID, LANG_TYPE_I64},
};

int lang_builtin_fn_count(void) {
  return (int)(sizeof(k_builtin_fns) / sizeof(k_builtin_fns[0]));
}

const LangBuiltinFnSig *lang_builtin_fn(unsigned index) {
  if (index >= (unsigned)lang_builtin_fn_count()) {
    return NULL;
  }
  return &k_builtin_fns[index];
}

int lang_builtin_type_kind(const char *name, LangTypeKind *out) {
  if (name == NULL) {
    return 0;
  }
  LangTypeKind k;
  if (strcmp(name, "void") == 0) {
    k = LANG_TYPE_VOID;
  } else if (strcmp(name, "bool") == 0) {
    k = LANG_TYPE_BOOL;
  } else if (strcmp(name, "i8") == 0) {
    k = LANG_TYPE_I8;
  } else if (strcmp(name, "i16") == 0) {
    k = LANG_TYPE_I16;
  } else if (strcmp(name, "i32") == 0) {
    k = LANG_TYPE_I32;
  } else if (strcmp(name, "i64") == 0) {
    k = LANG_TYPE_I64;
  } else if (strcmp(name, "u8") == 0) {
    k = LANG_TYPE_U8;
  } else if (strcmp(name, "u16") == 0) {
    k = LANG_TYPE_U16;
  } else if (strcmp(name, "u32") == 0) {
    k = LANG_TYPE_U32;
  } else if (strcmp(name, "u64") == 0) {
    k = LANG_TYPE_U64;
  } else if (strcmp(name, "isize") == 0) {
    k = LANG_TYPE_ISIZE;
  } else if (strcmp(name, "usize") == 0) {
    k = LANG_TYPE_USIZE;
  } else if (strcmp(name, "f32") == 0) {
    k = LANG_TYPE_F32;
  } else if (strcmp(name, "f64") == 0) {
    k = LANG_TYPE_F64;
  } else if (strcmp(name, "str") == 0) {
    k = LANG_TYPE_STR;
  } else {
    return 0;
  }
  if (out != NULL) {
    *out = k;
  }
  return 1;
}

LangBuiltinGeneric lang_builtin_generic_kind(const char *name) {
  if (name == NULL) {
    return LANG_BG_NONE;
  }
  if (strcmp(name, "chan") == 0) {
    return LANG_BG_CHAN;
  }
  if (strcmp(name, "mutex") == 0) {
    return LANG_BG_MUTEX;
  }
  if (strcmp(name, "atomic") == 0) {
    return LANG_BG_ATOMIC;
  }
  if (strcmp(name, "rwlock") == 0) {
    return LANG_BG_RWLOCK;
  }
  if (strcmp(name, "Task") == 0 || strcmp(name, "task") == 0) {
    return LANG_BG_TASK;
  }
  return LANG_BG_NONE;
}

int lang_type_is_box(const LangType *t, const LangType **elem) {
  if (t == NULL || !t->is_box || t->n_generic_args != 1 ||
      t->generic_args == NULL) {
    return 0;
  }
  if (elem != NULL) {
    *elem = t->generic_args[0];
  }
  return 1;
}

int lang_type_is_ptr(const LangType *t, const LangType **elem) {
  if (t == NULL || !t->is_ptr || t->n_generic_args != 1 ||
      t->generic_args == NULL) {
    return 0;
  }
  if (elem != NULL) {
    *elem = t->generic_args[0];
  }
  return 1;
}

int lang_type_is_builtin_generic(const LangType *t, LangBuiltinGeneric *out) {
  if (t == NULL || t->kind != LANG_TYPE_NAMED || t->path.count != 1 ||
      t->path.parts == NULL || t->path.parts[0] == NULL) {
    return 0;
  }
  LangBuiltinGeneric k = lang_builtin_generic_kind(t->path.parts[0]);
  if (k == LANG_BG_NONE) {
    return 0;
  }
  if (out != NULL) {
    *out = k;
  }
  return 1;
}

void lang_type_format(const LangType *type, char *buf, size_t cap) {
  if (cap == 0) {
    return;
  }
  if (type == NULL) {
    snprintf(buf, cap, "<unknown>");
    return;
  }
  const char *prim = NULL;
  switch (type->kind) {
    case LANG_TYPE_VOID:
      prim = "void";
      break;
    case LANG_TYPE_BOOL:
      prim = "bool";
      break;
    case LANG_TYPE_I8:
      prim = "i8";
      break;
    case LANG_TYPE_I16:
      prim = "i16";
      break;
    case LANG_TYPE_I32:
      prim = "i32";
      break;
    case LANG_TYPE_I64:
      prim = "i64";
      break;
    case LANG_TYPE_U8:
      prim = "u8";
      break;
    case LANG_TYPE_U16:
      prim = "u16";
      break;
    case LANG_TYPE_U32:
      prim = "u32";
      break;
    case LANG_TYPE_U64:
      prim = "u64";
      break;
    case LANG_TYPE_ISIZE:
      prim = "isize";
      break;
    case LANG_TYPE_USIZE:
      prim = "usize";
      break;
    case LANG_TYPE_F32:
      prim = "f32";
      break;
    case LANG_TYPE_F64:
      prim = "f64";
      break;
    case LANG_TYPE_STR:
      prim = "str";
      break;
    case LANG_TYPE_ERROR:
      prim = "<error>";
      break;
    default:
      break;
  }
  const char *lin = type->is_linear ? "linear " : "";
  const char *cp = type->is_copy ? "copy " : "";
  const char *vw = type->is_view ? (type->view_mut ? "view mut " : "view ") : "";
  if (type->is_dyn) {
    size_t du = 0;
    int pn = snprintf(buf, cap, "%s%s%sdyn ", lin, cp, vw);
    if (pn > 0) {
      du = (size_t)pn < cap ? (size_t)pn : cap - 1u;
    }
    for (size_t i = 0; i < type->path.count && du < cap - 1u; i++) {
      const char *part =
          type->path.parts[i] != NULL ? type->path.parts[i] : "?";
      int n = snprintf(buf + du, cap - du, "%s%s", i == 0 ? "" : "::", part);
      if (n > 0) {
        size_t add = (size_t)n;
        du = du + add < cap ? du + add : cap - 1u;
      }
    }
    if ((type->n_generic_args > 0 || type->n_assoc_bindings > 0) &&
        du < cap - 1u) {
      int n = snprintf(buf + du, cap - du, "[");
      if (n > 0) {
        du = du + (size_t)n < cap ? du + (size_t)n : cap - 1u;
      }
      int first = 1;
      for (size_t i = 0; i < type->n_generic_args && du < cap - 1u; i++) {
        char arg[128];
        lang_type_format(type->generic_args[i], arg, sizeof(arg));
        n = snprintf(buf + du, cap - du, "%s%s", first ? "" : ", ", arg);
        first = 0;
        if (n > 0) {
          size_t add = (size_t)n;
          du = du + add < cap ? du + add : cap - 1u;
        }
      }
      for (size_t i = 0; i < type->n_assoc_bindings && du < cap - 1u; i++) {
        char arg[128];
        lang_type_format(type->assoc_bindings[i].type, arg, sizeof(arg));
        const char *an = type->assoc_bindings[i].name != NULL
                             ? type->assoc_bindings[i].name
                             : "?";
        n = snprintf(buf + du, cap - du, "%s%s = %s", first ? "" : ", ", an,
                     arg);
        first = 0;
        if (n > 0) {
          size_t add = (size_t)n;
          du = du + add < cap ? du + add : cap - 1u;
        }
      }
      if (du < cap - 1u) {
        int cn = snprintf(buf + du, cap - du, "]");
        if (cn > 0) {
          du = du + (size_t)cn < cap ? du + (size_t)cn : cap - 1u;
        }
      }
    }
    if (type->dyn_proj_assoc != NULL && du < cap - 1u) {
      snprintf(buf + du, cap - du, "::%s", type->dyn_proj_assoc);
    }
    return;
  }
  if (prim != NULL) {
    snprintf(buf, cap, "%s%s%s%s", lin, cp,
             vw, prim);
    return;
  }
  if (type->kind == LANG_TYPE_NAMED) {
    size_t used = 0;
    int pn = snprintf(buf, cap, "%s%s%s", lin, cp,
                      vw);
    if (pn > 0) {
      used = (size_t)pn < cap ? (size_t)pn : cap - 1u;
    }
    for (size_t i = 0; i < type->path.count; i++) {
      const char *part = type->path.parts[i] != NULL ? type->path.parts[i] : "?";
      int n = snprintf(buf + used, cap - used, "%s%s", i == 0 ? "" : "::",
                       part);
      if (n > 0) {
        size_t add = (size_t)n;
        used = used + add < cap ? used + add : cap - 1u;
      }
      if (used >= cap - 1u) {
        break;
      }
    }
    if (type->n_generic_args > 0 && used < cap - 1u) {
      int n = snprintf(buf + used, cap - used, "[");
      if (n > 0) {
        used = used + (size_t)n < cap ? used + (size_t)n : cap - 1u;
      }
      for (size_t i = 0; i < type->n_generic_args && used < cap - 1u; i++) {
        char arg[128];
        lang_type_format(type->generic_args[i], arg, sizeof(arg));
        n = snprintf(buf + used, cap - used, "%s%s", i == 0 ? "" : ", ", arg);
        if (n > 0) {
          size_t add = (size_t)n;
          used = used + add < cap ? used + add : cap - 1u;
        }
      }
      if (used < cap - 1u) {
        (void)snprintf(buf + used, cap - used, "]");
      }
    }
    return;
  }
  if (type->kind == LANG_TYPE_ARRAY) {
    char elem[128];
    lang_type_format(type->elem, elem, sizeof(elem));
    if (type->array_len < 0) {
      snprintf(buf, cap, "%s%s%s[%s]", lin, cp,
               vw, elem);
    } else {
      snprintf(buf, cap, "%s%s%s%s[%lld]", lin, cp,
               vw, elem,
               (long long)type->array_len);
    }
    return;
  }
  if (type->kind == LANG_TYPE_FN) {
    size_t used = 0;
    int n = snprintf(buf, cap, "%s%s%s(", lin, cp,
                     type->is_view ? "view fn" : "fn");
    if (n > 0) {
      used = (size_t)n < cap ? (size_t)n : cap - 1u;
    }
    for (size_t i = 0; i < type->n_param_types && used < cap - 1u; i++) {
      char pt[128];
      lang_type_format(type->param_types[i], pt, sizeof(pt));
      n = snprintf(buf + used, cap - used, "%s%s", i == 0 ? "" : ", ", pt);
      if (n > 0) {
        size_t add = (size_t)n;
        used = used + add < cap ? used + add : cap - 1u;
      }
    }
    if (used < cap - 1u) {
      char rt[128];
      lang_type_format(type->return_type, rt, sizeof(rt));
      (void)snprintf(buf + used, cap - used, ") -> %s", rt);
    }
    buf[cap - 1u] = '\0';
    return;
  }
  snprintf(buf, cap, "<type>");
}

int lang_type_is_integer(const LangType *type) {
  if (type == NULL) {
    return 0;
  }
  switch (type->kind) {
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
      return 1;
    default:
      return 0;
  }
}

int lang_type_is_float(const LangType *type) {
  if (type == NULL) {
    return 0;
  }
  return type->kind == LANG_TYPE_F32 || type->kind == LANG_TYPE_F64;
}

int lang_type_is_numeric(const LangType *type) {
  return lang_type_is_integer(type) || lang_type_is_float(type);
}

int lang_type_kind_is_integer(LangTypeKind kind) {
  switch (kind) {
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_U32:
    case LANG_TYPE_U64:
    case LANG_TYPE_USIZE:
      return 1;
    default:
      return 0;
  }
}

int lang_type_kind_is_signed_integer(LangTypeKind kind) {
  switch (kind) {
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_I32:
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
      return 1;
    default:
      return 0;
  }
}

unsigned lang_type_kind_int_bits(LangTypeKind kind) {
  switch (kind) {
    case LANG_TYPE_I8:
    case LANG_TYPE_U8:
      return 8u;
    case LANG_TYPE_I16:
    case LANG_TYPE_U16:
      return 16u;
    case LANG_TYPE_I32:
    case LANG_TYPE_U32:
      return 32u;
    case LANG_TYPE_I64:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
      return 64u;
    default:
      return 0u;
  }
}

void lang_type_kind_int_bounds(LangTypeKind kind, int64_t *min_signed,
                               uint64_t *max_unsigned, int *is_signed) {
  int s = lang_type_kind_is_signed_integer(kind);
  unsigned bits = lang_type_kind_int_bits(kind);
  if (is_signed != NULL) {
    *is_signed = s;
  }
  if (bits == 0u) {
    if (min_signed != NULL) {
      *min_signed = 0;
    }
    if (max_unsigned != NULL) {
      *max_unsigned = 0;
    }
    return;
  }
  if (s) {
    int64_t lo;
    int64_t hi;
    if (bits == 64u) {
      lo = INT64_MIN;
      hi = INT64_MAX;
    } else {
      lo = -((int64_t)1 << (bits - 1u));
      hi = ((int64_t)1 << (bits - 1u)) - 1;
    }
    if (min_signed != NULL) {
      *min_signed = lo;
    }
    if (max_unsigned != NULL) {
      *max_unsigned = (uint64_t)hi;
    }
  } else {
    uint64_t hi = bits == 64u ? UINT64_MAX : (((uint64_t)1 << bits) - 1u);
    if (min_signed != NULL) {
      *min_signed = 0;
    }
    if (max_unsigned != NULL) {
      *max_unsigned = hi;
    }
  }
}

int lang_integer_cast_lossless(LangTypeKind src, LangTypeKind dst) {
  if (!lang_type_kind_is_integer(src) ||
      !lang_type_kind_is_integer(dst)) {
    return 0;
  }
  if (src == dst) {
    return 1;
  }
  unsigned sb = lang_type_kind_int_bits(src);
  unsigned db = lang_type_kind_int_bits(dst);
  int ss = lang_type_kind_is_signed_integer(src);
  int ds = lang_type_kind_is_signed_integer(dst);
  if (ss && ds) {
    return sb <= db;
  }
  if (!ss && !ds) {
    return sb <= db;
  }
  if (!ss && ds) {
    /* unsigned -> signed requires one extra value bit for the sign */
    return sb < db;
  }
  /* signed -> unsigned is never lossless: negative values may occur */
  return 0;
}

LangTryEnumKind lang_enum_try_shape(const LangItem *item, LangTryShape *out) {
  if (out != NULL) {
    out->kind = LANG_TRY_ENUM_NONE;
    out->ok_variant = -1;
    out->err_variant = -1;
  }
  if (item == NULL || item->kind != LANG_ITEM_ENUM) {
    return LANG_TRY_ENUM_NONE;
  }
  const LangItem *en = item;
  if (en->as.enum_decl.n_variants != 2) {
    return LANG_TRY_ENUM_NONE;
  }
  int some = -1;
  int none = -1;
  int ok = -1;
  int err = -1;
  for (size_t i = 0; i < en->as.enum_decl.n_variants; i++) {
    const LangVariant *v = &en->as.enum_decl.variants[i];
    if (v->name == NULL) {
      return LANG_TRY_ENUM_NONE;
    }
    if (strcmp(v->name, "Some") == 0 && v->n_payload == 1) {
      some = (int)i;
    } else if (strcmp(v->name, "None") == 0 && v->n_payload == 0) {
      none = (int)i;
    } else if (strcmp(v->name, "Ok") == 0 && v->n_payload == 1) {
      ok = (int)i;
    } else if (strcmp(v->name, "Err") == 0 && v->n_payload == 1) {
      err = (int)i;
    } else {
      return LANG_TRY_ENUM_NONE;
    }
  }
  if (some >= 0 && none >= 0) {
    if (out != NULL) {
      out->kind = LANG_TRY_ENUM_OPTION;
      out->ok_variant = some;
      out->err_variant = none;
    }
    return LANG_TRY_ENUM_OPTION;
  }
  if (ok >= 0 && err >= 0) {
    if (out != NULL) {
      out->kind = LANG_TRY_ENUM_RESULT;
      out->ok_variant = ok;
      out->err_variant = err;
    }
    return LANG_TRY_ENUM_RESULT;
  }
  return LANG_TRY_ENUM_NONE;
}

const LangItem *lang_module_find_enum(const LangModule *mod,
                                      const LangNamePath *path) {
  if (mod == NULL || path == NULL || path->count == 0 ||
      path->parts == NULL) {
    return NULL;
  }
  const char *name = path->parts[path->count - 1u];
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_ENUM && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}
