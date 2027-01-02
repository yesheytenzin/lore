#include "c_header.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct CHdrArray {
  const LangType *type;
  char *name;
} CHdrArray;

typedef struct CHdr {
  const LangModule *mod;
  const LangItem **types;
  size_t n_types;
  size_t cap_types;
  CHdrArray *arrays;
  size_t n_arrays;
  size_t cap_arrays;
  LangIrIssueList *issues;
  int failed;
} CHdr;

static void chdr_err(CHdr *c, const char *fmt, ...) {
  if (c->failed) {
    return;
  }
  char msg[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  if (n < 0) {
    msg[0] = '\0';
  }
  (void)lang_ir_issue_add(c->issues, "E0200", "?", SIZE_MAX, "%s", msg);
  c->failed = 1;
}

static int is_repr_c_item(const LangItem *it) {
  return it != NULL && it->repr_c &&
         (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM);
}

static int is_c_abi_aggregate(const LangItem *it) {
  return it != NULL &&
         (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM);
}

static const LangItem *find_named_item(const LangModule *mod,
                                       const char *name) {
  if (mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || it->name == NULL) {
      continue;
    }
    if (it->kind != LANG_ITEM_STRUCT && it->kind != LANG_ITEM_ENUM &&
        it->kind != LANG_ITEM_TYPE) {
      continue;
    }
    if (strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static const char *type_named_last(const LangType *t) {
  if (t == NULL || t->kind != LANG_TYPE_NAMED || t->path.count == 0 ||
      t->path.parts == NULL) {
    return NULL;
  }
  return t->path.parts[t->path.count - 1u];
}

static const LangItem *resolve_named_item(const LangModule *mod,
                                          const LangType *t) {
  const char *name = type_named_last(t);
  const LangItem *it = find_named_item(mod, name);
  for (unsigned depth = 0; it != NULL && it->kind == LANG_ITEM_TYPE &&
                           depth < 16u;
       depth++) {
    it = resolve_named_item(mod, it->as.type_decl.type);
  }
  return it;
}

static int chdr_collect_type(CHdr *c, const LangType *t, unsigned depth);

static int chdr_has_type(const CHdr *c, const LangItem *it) {
  for (size_t i = 0; i < c->n_types; i++) {
    if (c->types[i] == it) {
      return 1;
    }
  }
  return 0;
}

static int chdr_add_type(CHdr *c, const LangItem *it) {
  if (it == NULL) {
    return 0;
  }
  if (!is_c_abi_aggregate(it)) {
    chdr_err(c, "type '%s' cannot be emitted in a C header",
             it->name != NULL ? it->name : "?");
    return -1;
  }
  if (chdr_has_type(c, it)) {
    return 0;
  }
  if (c->n_types == c->cap_types) {
    size_t nc = c->cap_types == 0u ? 8u : c->cap_types * 2u;
    const LangItem **grown =
        (const LangItem **)realloc(c->types, nc * sizeof(*grown));
    if (grown == NULL) {
      chdr_err(c, "out of memory collecting C header types");
      return -1;
    }
    c->types = grown;
    c->cap_types = nc;
  }
  c->types[c->n_types++] = it;
  if (it->kind == LANG_ITEM_STRUCT) {
    for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
      if (chdr_collect_type(c, it->as.struct_decl.fields[i].type, 0u) != 0) {
        return -1;
      }
    }
  } else if (it->kind == LANG_ITEM_ENUM) {
    for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
      const LangVariant *var = &it->as.enum_decl.variants[v];
      for (size_t p = 0; p < var->n_payload; p++) {
        if (chdr_collect_type(c, var->payload[p], 0u) != 0) {
          return -1;
        }
      }
    }
  }
  return 0;
}

static int chdr_collect_type(CHdr *c, const LangType *t, unsigned depth) {
  if (t == NULL) {
    return 0;
  }
  if (depth > 64u) {
    chdr_err(c, "type nesting is too deep for a C header");
    return -1;
  }
  if (t->is_view || t->is_linear || t->is_dyn || t->is_box) {
    chdr_err(c, "type is not representable in a C header");
    return -1;
  }
  if (t->is_ptr) {
    const LangType *elem = NULL;
    if (!lang_type_is_ptr(t, &elem) || elem == NULL) {
      chdr_err(c, "malformed pointer type in C header");
      return -1;
    }
    return chdr_collect_type(c, elem, depth + 1u);
  }
  if (lang_type_is_box(t, NULL) || lang_type_is_timer(t)) {
    chdr_err(c, "type is not representable in a C header");
    return -1;
  }
  LangBuiltinGeneric bg = LANG_BG_NONE;
  if (lang_type_is_builtin_generic(t, &bg)) {
    chdr_err(c, "type is not representable in a C header");
    return -1;
  }
  switch (t->kind) {
    case LANG_TYPE_VOID:
    case LANG_TYPE_BOOL:
    case LANG_TYPE_I32:
    case LANG_TYPE_U32:
    case LANG_TYPE_I64:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
    case LANG_TYPE_F64:
    case LANG_TYPE_STR:
      return 0;
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
    case LANG_TYPE_F32:
      chdr_err(c, "type has no matching C ABI representation in the current "
                  "backend");
      return -1;
    case LANG_TYPE_ARRAY:
      if (t->array_len <= 0) {
        chdr_err(c, "fixed positive array length is required in a C header");
        return -1;
      }
      return chdr_collect_type(c, t->elem, depth + 1u);
    case LANG_TYPE_NAMED: {
      const LangItem *it = resolve_named_item(c->mod, t);
      if (it == NULL) {
        chdr_err(c, "named type '%s' cannot be resolved for a C header",
                 type_named_last(t) != NULL ? type_named_last(t) : "?");
        return -1;
      }
      if (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM) {
        if (it->n_generics > 0u || t->n_generic_args > 0u) {
          chdr_err(c, "generic type '%s' cannot be emitted in a C header",
                   it->name != NULL ? it->name : "?");
          return -1;
        }
        return chdr_add_type(c, it);
      }
      chdr_err(c, "named type '%s' is not an aggregate",
               it->name != NULL ? it->name : "?");
      return -1;
    }
    default:
      chdr_err(c, "type is not representable in a C header");
      return -1;
  }
}

static char *chdr_strdup(const char *s) {
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out != NULL) {
    memcpy(out, s, n + 1u);
  }
  return out;
}

static const char *prim_c_name(LangTypeKind k) {
  switch (k) {
    case LANG_TYPE_VOID:
      return "void";
    case LANG_TYPE_BOOL:
      return "bool";
    case LANG_TYPE_I32:
      return "int32_t";
    case LANG_TYPE_U32:
      return "uint32_t";
    case LANG_TYPE_I64:
      return "int64_t";
    case LANG_TYPE_U64:
      return "uint64_t";
    case LANG_TYPE_ISIZE:
      return "intptr_t";
    case LANG_TYPE_USIZE:
      return "uintptr_t";
    case LANG_TYPE_F64:
      return "double";
    case LANG_TYPE_STR:
      return "LangStr";
    default:
      return NULL;
  }
}

typedef struct NameBuf {
  char data[256];
  size_t len;
  int overflow;
} NameBuf;

static void nb_append(NameBuf *b, const char *s) {
  if (b->overflow) {
    return;
  }
  size_t n = strlen(s);
  if (b->len + n >= sizeof(b->data)) {
    b->overflow = 1;
    return;
  }
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void nb_append_u64(NameBuf *b, uint64_t v) {
  char tmp[32];
  (void)snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)v);
  nb_append(b, tmp);
}

static void nb_ident(NameBuf *b, const char *s) {
  if (s == NULL) {
    nb_append(b, "x");
    return;
  }
  for (const char *p = s; *p != '\0'; p++) {
    unsigned char ch = (unsigned char)*p;
    char out[2];
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
        (ch >= '0' && ch <= '9') || ch == '_') {
      out[0] = (char)ch;
    } else {
      out[0] = '_';
    }
    out[1] = '\0';
    nb_append(b, out);
  }
}

static void type_mangled_name(NameBuf *b, const LangType *t) {
  if (t == NULL) {
    nb_append(b, "void");
    return;
  }
  if (t->is_ptr) {
    nb_append(b, "Ptr_");
    const LangType *elem = NULL;
    if (lang_type_is_ptr(t, &elem)) {
      type_mangled_name(b, elem);
    } else {
      nb_append(b, "void");
    }
    return;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    nb_append(b, "LangArray_");
    type_mangled_name(b, t->elem);
    nb_append(b, "_");
    nb_append_u64(b, t->array_len > 0 ? (uint64_t)t->array_len : 0u);
    return;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    nb_ident(b, type_named_last(t));
    return;
  }
  switch (t->kind) {
    case LANG_TYPE_VOID:
      nb_append(b, "void");
      break;
    case LANG_TYPE_BOOL:
      nb_append(b, "bool");
      break;
    case LANG_TYPE_I32:
      nb_append(b, "i32");
      break;
    case LANG_TYPE_U32:
      nb_append(b, "u32");
      break;
    case LANG_TYPE_I64:
      nb_append(b, "i64");
      break;
    case LANG_TYPE_U64:
      nb_append(b, "u64");
      break;
    case LANG_TYPE_ISIZE:
      nb_append(b, "isize");
      break;
    case LANG_TYPE_USIZE:
      nb_append(b, "usize");
      break;
    case LANG_TYPE_F64:
      nb_append(b, "f64");
      break;
    case LANG_TYPE_STR:
      nb_append(b, "str");
      break;
    default:
      nb_append(b, "x");
      break;
  }
}

static int chdr_find_array(const CHdr *c, const LangType *t) {
  for (size_t i = 0; i < c->n_arrays; i++) {
    if (c->arrays[i].type == t) {
      return (int)i;
    }
  }
  return -1;
}

static const char *chdr_ensure_array(CHdr *c, const LangType *t) {
  if (t == NULL || t->kind != LANG_TYPE_ARRAY) {
    chdr_err(c, "internal error: array wrapper requires an array type");
    return NULL;
  }
  int idx = chdr_find_array(c, t);
  if (idx >= 0) {
    return c->arrays[idx].name;
  }
  if (t->elem != NULL && t->elem->kind == LANG_TYPE_ARRAY &&
      chdr_ensure_array(c, t->elem) == NULL) {
    return NULL;
  }
  char namebuf[384];
  NameBuf nb;
  nb.len = 0;
  nb.overflow = 0;
  nb.data[0] = '\0';
  type_mangled_name(&nb, t);
  if (nb.overflow) {
    chdr_err(c, "array type name is too long for a C header");
    return NULL;
  }
  (void)snprintf(namebuf, sizeof(namebuf), "%s", nb.data);
  for (size_t i = 0; i < c->n_arrays; i++) {
    if (strcmp(c->arrays[i].name, namebuf) == 0) {
      return c->arrays[i].name;
    }
  }
  if (c->n_arrays == c->cap_arrays) {
    size_t nc = c->cap_arrays == 0u ? 8u : c->cap_arrays * 2u;
    CHdrArray *grown =
        (CHdrArray *)realloc(c->arrays, nc * sizeof(*grown));
    if (grown == NULL) {
      chdr_err(c, "out of memory naming C header arrays");
      return NULL;
    }
    c->arrays = grown;
    c->cap_arrays = nc;
  }
  char *stored = chdr_strdup(namebuf);
  if (stored == NULL) {
    chdr_err(c, "out of memory naming C header arrays");
    return NULL;
  }
  c->arrays[c->n_arrays].type = t;
  c->arrays[c->n_arrays].name = stored;
  c->n_arrays++;
  return stored;
}

static int emit_c_type_only(CHdr *c, FILE *out, const LangType *t) {
  if (t == NULL) {
    fputs("void", out);
    return 0;
  }
  if (t->kind == LANG_TYPE_VOID) {
    fputs("void", out);
    return 0;
  }
  if (t->is_ptr) {
    const LangType *elem = NULL;
    if (!lang_type_is_ptr(t, &elem) || elem == NULL ||
        elem->kind == LANG_TYPE_ARRAY) {
      chdr_err(c, "pointer type is not representable in a C header");
      return -1;
    }
    if (emit_c_type_only(c, out, elem) != 0) {
      return -1;
    }
    fputs(" *", out);
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    const char *name = chdr_ensure_array(c, t);
    if (name == NULL) {
      return -1;
    }
    fputs(name, out);
    return 0;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    const char *n = type_named_last(t);
    if (n == NULL) {
      chdr_err(c, "unnamed type in C header");
      return -1;
    }
    fputs(n, out);
    return 0;
  }
  const char *pn = prim_c_name(t->kind);
  if (pn == NULL) {
    chdr_err(c, "unsupported type in C header");
    return -1;
  }
  fputs(pn, out);
  return 0;
}

/* Emit a C declarator `TYPE name` with inline array suffixes for struct
 * fields and array wrapper fields. */
static int emit_c_decl(CHdr *c, FILE *out, const LangType *t,
                       const char *name) {
  if (t == NULL) {
    chdr_err(c, "missing declaration type in C header");
    return -1;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    const LangType *elem = t;
    int64_t dims[64];
    size_t ndims = 0u;
    while (elem != NULL && elem->kind == LANG_TYPE_ARRAY) {
      if (ndims >= 64u || elem->array_len <= 0) {
        chdr_err(c, "invalid array type in C header");
        return -1;
      }
      dims[ndims++] = elem->array_len;
      elem = elem->elem;
    }
    if (elem != NULL && elem->is_ptr) {
      const LangType *pe = NULL;
      if (!lang_type_is_ptr(elem, &pe) || pe == NULL ||
          pe->kind == LANG_TYPE_ARRAY) {
        chdr_err(c, "pointer array field is not representable in a C header");
        return -1;
      }
      if (emit_c_decl(c, out, pe, "") != 0) {
        return -1;
      }
      fprintf(out, " *%s", name);
    } else {
      if (emit_c_type_only(c, out, elem) != 0) {
        return -1;
      }
      fprintf(out, " %s", name);
    }
    for (size_t i = 0; i < ndims; i++) {
      fprintf(out, "[%lld]", (long long)dims[i]);
    }
    return 0;
  }
  if (t->is_ptr) {
    const LangType *elem = NULL;
    if (!lang_type_is_ptr(t, &elem) || elem == NULL ||
        elem->kind == LANG_TYPE_ARRAY) {
      chdr_err(c, "pointer type is not representable in a C header");
      return -1;
    }
    if (emit_c_type_only(c, out, elem) != 0) {
      return -1;
    }
    fprintf(out, " *%s", name);
    return 0;
  }
  if (emit_c_type_only(c, out, t) != 0) {
    return -1;
  }
  fprintf(out, " %s", name);
  return 0;
}

static int item_is_c_abi(const LangItem *it) {
  if (it == NULL || it->kind != LANG_ITEM_EXTERN) {
    return 0;
  }
  const char *abi = it->as.extern_decl.extern_name;
  return abi != NULL && (strcmp(abi, "\"C\"") == 0 || strcmp(abi, "C") == 0);
}

static int find_type_index(const CHdr *c, const LangItem *it) {
  for (size_t i = 0; i < c->n_types; i++) {
    if (c->types[i] == it) {
      return (int)i;
    }
  }
  return -1;
}

static int emit_type_def(CHdr *c, FILE *out, size_t idx, unsigned char *state);

static int emit_type_deps(CHdr *c, FILE *out, const LangType *t,
                          unsigned char *state) {
  if (t == NULL || t->is_ptr) {
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return emit_type_deps(c, out, t->elem, state);
  }
  if (t->kind == LANG_TYPE_NAMED) {
    const LangItem *it = resolve_named_item(c->mod, t);
    int di = find_type_index(c, it);
    if (di >= 0 && emit_type_def(c, out, (size_t)di, state) != 0) {
      return -1;
    }
  }
  (void)out;
  return 0;
}

static int emit_enum_payload_struct(CHdr *c, FILE *out,
                                    const LangVariant *var) {
  if (var->n_payload == 0u) {
    fputs("uint8_t _empty;", out);
    return 0;
  }
  for (size_t p = 0; p < var->n_payload; p++) {
    if (p > 0u) {
      fputs(" ", out);
    }
    char pname[32];
    (void)snprintf(pname, sizeof(pname), "p%zu", p);
    if (emit_c_decl(c, out, var->payload[p], pname) != 0) {
      return -1;
    }
    fputs(";", out);
  }
  return 0;
}

static int emit_type_def(CHdr *c, FILE *out, size_t idx,
                         unsigned char *state) {
  if (idx >= c->n_types) {
    return -1;
  }
  if (state[idx] == 2u) {
    return 0;
  }
  if (state[idx] == 1u) {
    chdr_err(c, "recursive by-value aggregate in C header");
    return -1;
  }
  state[idx] = 1u;
  const LangItem *it = c->types[idx];
  if (it->kind == LANG_ITEM_STRUCT) {
    for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
      if (emit_type_deps(c, out, it->as.struct_decl.fields[f].type, state) !=
          0) {
        return -1;
      }
    }
    fprintf(out, "struct %s {\n",
            it->name != NULL ? it->name : "Unnamed");
    for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
      const LangField *field = &it->as.struct_decl.fields[f];
      fputs("  ", out);
      if (emit_c_decl(c, out, field->type,
                      field->name != NULL ? field->name : "field") != 0) {
        return -1;
      }
      fputs(";\n", out);
    }
    fputs("};\n", out);
  } else {
    for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
      const LangVariant *var = &it->as.enum_decl.variants[v];
      for (size_t p = 0; p < var->n_payload; p++) {
        if (emit_type_deps(c, out, var->payload[p], state) != 0) {
          return -1;
        }
      }
    }
    const char *tag_type = "int32_t";
    if (it->repr_c && it->repr_c_tag == LANG_TYPE_U32) {
      tag_type = "uint32_t";
    } else if (it->repr_c && it->repr_c_tag != LANG_TYPE_I32) {
      chdr_err(c, "unsupported enum tag type in C header");
      return -1;
    }
    fprintf(out, "struct %s {\n  %s tag;\n",
            it->name != NULL ? it->name : "Unnamed", tag_type);
    for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
      const LangVariant *var = &it->as.enum_decl.variants[v];
      fprintf(out, "  struct { ");
      if (emit_enum_payload_struct(c, out, var) != 0) {
        return -1;
      }
      fprintf(out, " } v%zu;\n", v);
    }
    if (it->as.enum_decl.n_variants == 0u) {
      fputs("  uint8_t _empty;\n", out);
    }
    fputs("};\n", out);
  }
  state[idx] = 2u;
  return 0;
}

static int emit_extern_decl(CHdr *c, FILE *out, const LangItem *it) {
  const LangType *ret = it->as.extern_decl.return_type;
  if (ret != NULL && ret->kind == LANG_TYPE_VOID) {
    ret = NULL;
  }
  if (emit_c_type_only(c, out, ret) != 0) {
    return -1;
  }
  fprintf(out, " %s(", it->name != NULL ? it->name : "unnamed");
  for (size_t i = 0; i < it->as.extern_decl.n_params; i++) {
    const LangParam *p = &it->as.extern_decl.params[i];
    if (p->type == NULL || p->type->kind == LANG_TYPE_VOID) {
      chdr_err(c, "extern parameter '%s' cannot have type void",
               p->name != NULL ? p->name : "?");
      return -1;
    }
    if (i > 0u) {
      fputs(", ", out);
    }
    if (emit_c_type_only(c, out, p->type) != 0) {
      return -1;
    }
    if (p->name != NULL && p->name[0] != '\0') {
      fprintf(out, " %s", p->name);
    }
  }
  fputs(");\n", out);
  return 0;
}

int lang_c_header_emit_module(const LangModule *mod, FILE *out,
                              LangIrIssueList *issues) {
  if (mod == NULL || out == NULL || issues == NULL) {
    return -1;
  }
  CHdr c;
  memset(&c, 0, sizeof(c));
  c.mod = mod;
  c.issues = issues;
  /* Collect every @repr(c) declaration plus all types referenced by
   * `extern "C"` signatures, in deterministic module order. */
  for (size_t i = 0; i < mod->n_items && !c.failed; i++) {
    const LangItem *it = mod->items[i];
    if (is_repr_c_item(it)) {
      (void)chdr_add_type(&c, it);
    }
  }
  for (size_t i = 0; i < mod->n_items && !c.failed; i++) {
    const LangItem *it = mod->items[i];
    if (!item_is_c_abi(it)) {
      continue;
    }
    for (size_t p = 0; p < it->as.extern_decl.n_params && !c.failed; p++) {
      (void)chdr_collect_type(&c, it->as.extern_decl.params[p].type, 0u);
    }
    if (!c.failed) {
      (void)chdr_collect_type(&c, it->as.extern_decl.return_type, 0u);
    }
  }
  if (c.failed) {
    goto fail;
  }
  /* Array wrapper typedefs must be known before C type tokens are emitted. */
  for (size_t i = 0; i < mod->n_items && !c.failed; i++) {
    const LangItem *it = mod->items[i];
    if (!item_is_c_abi(it)) {
      continue;
    }
    const LangType *ret = it->as.extern_decl.return_type;
    if (ret != NULL && ret->kind == LANG_TYPE_ARRAY &&
        chdr_ensure_array(&c, ret) == NULL) {
      break;
    }
    for (size_t p = 0; p < it->as.extern_decl.n_params; p++) {
      const LangType *pt = it->as.extern_decl.params[p].type;
      if (pt != NULL && pt->kind == LANG_TYPE_ARRAY &&
          chdr_ensure_array(&c, pt) == NULL) {
        break;
      }
    }
  }
  if (c.failed) {
    goto fail;
  }

  fputs("#ifndef LORE_FFI_HEADER_H\n"
        "#define LORE_FFI_HEADER_H\n"
        "\n"
        "#include <stdbool.h>\n"
        "#include <stddef.h>\n"
        "#include <stdint.h>\n"
        "\n"
        "typedef struct LangStr {\n"
        "  const uint8_t *data;\n"
        "  uint64_t len;\n"
        "} LangStr;\n",
        out);
  if (c.n_types > 0u) {
    fputc('\n', out);
    for (size_t i = 0; i < c.n_types; i++) {
      const LangItem *it = c.types[i];
      fprintf(out, "typedef struct %s %s;\n",
              it->name != NULL ? it->name : "Unnamed",
              it->name != NULL ? it->name : "Unnamed");
    }
    fputc('\n', out);
    unsigned char *state =
        (unsigned char *)calloc(c.n_types == 0u ? 1u : c.n_types, 1u);
    if (state == NULL) {
      chdr_err(&c, "out of memory emitting C header types");
      goto fail;
    }
    for (size_t i = 0; i < c.n_types; i++) {
      if (emit_type_def(&c, out, i, state) != 0) {
        free(state);
        goto fail;
      }
    }
    free(state);
  }
  if (c.n_arrays > 0u) {
    fputc('\n', out);
    for (size_t i = 0; i < c.n_arrays; i++) {
      const LangType *at = c.arrays[i].type;
      const char *aname = c.arrays[i].name;
      fprintf(out, "typedef struct %s {\n  ", aname);
      if (at->elem != NULL && at->elem->kind == LANG_TYPE_ARRAY) {
        const char *inner = chdr_ensure_array(&c, at->elem);
        if (inner == NULL) {
          goto fail;
        }
        fprintf(out, "%s", inner);
      } else if (emit_c_type_only(&c, out, at->elem) != 0) {
        goto fail;
      }
      fprintf(out, " v[%lld];\n} %s;\n", (long long)at->array_len, aname);
    }
  }

  int any_fn = 0;
  for (size_t i = 0; i < mod->n_items; i++) {
    if (item_is_c_abi(mod->items[i])) {
      any_fn = 1;
      break;
    }
  }
  if (any_fn) {
    fputs("\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n", out);
    for (size_t i = 0; i < mod->n_items && !c.failed; i++) {
      const LangItem *it = mod->items[i];
      if (item_is_c_abi(it)) {
        (void)emit_extern_decl(&c, out, it);
      }
    }
    fputs("#ifdef __cplusplus\n}\n#endif\n", out);
  }
  fputs("\n#endif /* LORE_FFI_HEADER_H */\n", out);
  if (c.failed) {
    goto fail;
  }
  free(c.types);
  for (size_t i = 0; i < c.n_arrays; i++) {
    free(c.arrays[i].name);
  }
  free(c.arrays);
  return 0;

fail:
  free(c.types);
  for (size_t i = 0; i < c.n_arrays; i++) {
    free(c.arrays[i].name);
  }
  free(c.arrays);
  return -1;
}
