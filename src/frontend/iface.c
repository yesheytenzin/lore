#include "iface.h"

#include "hash.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct IfaceBuf {
  unsigned char *data;
  size_t len;
  size_t cap;
  int oom;
} IfaceBuf;

static void ib_free(IfaceBuf *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

static int ib_reserve(IfaceBuf *b, size_t extra) {
  if (b->oom) {
    return 0;
  }
  if (extra > SIZE_MAX - b->len) {
    b->oom = 1;
    return 0;
  }
  size_t need = b->len + extra;
  if (need <= b->cap) {
    return 1;
  }
  size_t ncap = b->cap == 0 ? 256u : b->cap;
  while (ncap < need) {
    if (ncap > SIZE_MAX / 2u) {
      ncap = need;
      break;
    }
    ncap *= 2u;
  }
  unsigned char *nd = (unsigned char *)realloc(b->data, ncap);
  if (nd == NULL) {
    b->oom = 1;
    return 0;
  }
  b->data = nd;
  b->cap = ncap;
  return 1;
}

static void ib_bytes(IfaceBuf *b, const void *data, size_t len) {
  if (!ib_reserve(b, len)) {
    return;
  }
  if (len > 0) {
    memcpy(b->data + b->len, data, len);
  }
  b->len += len;
}

static void ib_str(IfaceBuf *b, const char *s) {
  ib_bytes(b, s, strlen(s));
}

static const char *prim_type_name(LangTypeKind kind) {
  switch (kind) {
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
  case LANG_TYPE_ERROR:
    return "<error>";
  default:
    return NULL;
  }
}

static void iface_type(IfaceBuf *b, const LangType *t, int depth) {
  if (t == NULL) {
    ib_str(b, "<void>");
    return;
  }
  if (depth > 32) {
    ib_str(b, "<deep>");
    return;
  }
  if (t->is_view) {
    ib_str(b, t->view_mut ? "view mut " : "view ");
  }
  const char *prim = prim_type_name(t->kind);
  if (prim != NULL) {
    ib_str(b, prim);
    return;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    for (size_t i = 0; i < t->path.count; i++) {
      if (i > 0) {
        ib_str(b, "::");
      }
      ib_str(b, t->path.parts[i] != NULL ? t->path.parts[i] : "?");
    }
    if (t->n_generic_args > 0) {
      ib_str(b, "<");
      for (size_t i = 0; i < t->n_generic_args; i++) {
        if (i > 0) {
          ib_str(b, ",");
        }
        iface_type(b, t->generic_args[i], depth + 1);
      }
      ib_str(b, ">");
    }
    return;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    iface_type(b, t->elem, depth + 1);
    if (t->array_len < 0) {
      ib_str(b, "[]");
    } else {
      char num[32];
      (void)snprintf(num, sizeof(num), "[%lld]", (long long)t->array_len);
      ib_str(b, num);
    }
    return;
  }
  if (t->kind == LANG_TYPE_FN) {
    ib_str(b, "fn(");
    for (size_t i = 0; i < t->n_param_types; i++) {
      if (i > 0) {
        ib_str(b, ",");
      }
      iface_type(b, t->param_types[i], depth + 1);
    }
    ib_str(b, ")");
    if (t->return_type != NULL) {
      ib_str(b, "->");
      iface_type(b, t->return_type, depth + 1);
    }
    return;
  }
  ib_str(b, "<type>");
}

static void iface_path(IfaceBuf *b, const LangNamePath *p) {
  for (size_t i = 0; i < p->count; i++) {
    if (i > 0) {
      ib_str(b, "::");
    }
    ib_str(b, p->parts[i] != NULL ? p->parts[i] : "?");
  }
}

static void iface_generics(IfaceBuf *b, const LangItem *it) {
  if (it->n_generics == 0) {
    return;
  }
  ib_str(b, "<");
  for (size_t i = 0; i < it->n_generics; i++) {
    if (i > 0) {
      ib_str(b, ",");
    }
    ib_str(b, it->generics[i].name != NULL ? it->generics[i].name : "?");
    for (size_t j = 0; j < it->generics[i].n_bounds; j++) {
      ib_str(b, j == 0 ? ":" : "+");
      iface_path(b, &it->generics[i].bounds[j].path);
    }
  }
  ib_str(b, ">");
}

static void iface_fn_sig(IfaceBuf *b, const LangItem *it) {
  const char *name = it->name != NULL ? it->name : "?";
  ib_str(b, "fn ");
  ib_str(b, name);
  iface_generics(b, it);
  ib_str(b, "(");
  for (size_t i = 0; i < it->as.fn.n_params; i++) {
    if (i > 0) {
      ib_str(b, ",");
    }
    if (it->as.fn.params[i].is_move) {
      ib_str(b, "move ");
    }
    if (it->as.fn.params[i].is_mut) {
      ib_str(b, "mut ");
    }
    iface_type(b, it->as.fn.params[i].type, 0);
  }
  ib_str(b, ")");
  if (it->as.fn.return_type != NULL) {
    ib_str(b, "->");
    iface_type(b, it->as.fn.return_type, 0);
  }
  if (it->as.fn.n_needs > 0) {
    ib_str(b, " needs{");
    for (size_t i = 0; i < it->as.fn.n_needs; i++) {
      if (i > 0) {
        ib_str(b, ",");
      }
      iface_path(b, &it->as.fn.needs[i]);
    }
    ib_str(b, "}");
  }
  if (it->as.fn.n_contracts > 0) {
    ib_str(b, " contracts{");
    for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
      if (i > 0) {
        ib_str(b, ";");
      }
      ib_str(b, it->as.fn.contracts[i].keyword != NULL
                     ? it->as.fn.contracts[i].keyword
                     : "");
    }
    ib_str(b, "}");
  }
}

static void iface_item(IfaceBuf *b, const LangItem *it, int depth);

static void iface_methods(IfaceBuf *b, const LangItem *it, int depth) {
  const char *name = it->name != NULL ? it->name : "?";
  ib_str(b, " type? ");
  ib_str(b, name);
  for (size_t i = 0; i < it->as.methods.n_methods; i++) {
    ib_str(b, " {");
    iface_item(b, it->as.methods.methods[i], depth + 1);
    ib_str(b, "}");
  }
}

static void iface_item(IfaceBuf *b, const LangItem *it, int depth) {
  if (it == NULL || depth > 8) {
    return;
  }
  if (!it->is_pub) {
    return;
  }
  switch (it->kind) {
  case LANG_ITEM_FN:
    iface_fn_sig(b, it);
    break;
  case LANG_ITEM_STRUCT: {
    ib_str(b, "struct ");
    ib_str(b, it->name != NULL ? it->name : "?");
    iface_generics(b, it);
    if (it->is_copy || it->derive_copy) {
      ib_str(b, "@copy");
    }
    if (it->derive_eq) {
      ib_str(b, "@eq");
    }
    ib_str(b, "{");
    for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
      if (i > 0) {
        ib_str(b, ";");
      }
      ib_str(b, it->as.struct_decl.fields[i].name != NULL
                     ? it->as.struct_decl.fields[i].name
                     : "?");
      ib_str(b, ":");
      iface_type(b, it->as.struct_decl.fields[i].type, 0);
    }
    ib_str(b, "}");
    break;
  }
  case LANG_ITEM_ENUM: {
    ib_str(b, "enum ");
    ib_str(b, it->name != NULL ? it->name : "?");
    iface_generics(b, it);
    if (it->is_copy || it->derive_copy) {
      ib_str(b, "@copy");
    }
    if (it->derive_eq) {
      ib_str(b, "@eq");
    }
    ib_str(b, "{");
    for (size_t i = 0; i < it->as.enum_decl.n_variants; i++) {
      if (i > 0) {
        ib_str(b, ";");
      }
      ib_str(b, it->as.enum_decl.variants[i].name != NULL
                     ? it->as.enum_decl.variants[i].name
                     : "?");
      if (it->as.enum_decl.variants[i].n_payload > 0) {
        ib_str(b, "(");
        for (size_t j = 0; j < it->as.enum_decl.variants[i].n_payload; j++) {
          if (j > 0) {
            ib_str(b, ",");
          }
          iface_type(b, it->as.enum_decl.variants[i].payload[j], 0);
        }
        ib_str(b, ")");
      }
    }
    ib_str(b, "}");
    break;
  }
  case LANG_ITEM_TYPE:
    ib_str(b, "type ");
    ib_str(b, it->name != NULL ? it->name : "?");
    ib_str(b, "=");
    iface_type(b, it->as.type_decl.type, 0);
    break;
  case LANG_ITEM_CONST:
  case LANG_ITEM_GLOBAL:
    ib_str(b, it->kind == LANG_ITEM_GLOBAL ? "global " : "const ");
    ib_str(b, it->name != NULL ? it->name : "?");
    ib_str(b, ":");
    iface_type(b, it->as.const_decl.type, 0);
    break;
  case LANG_ITEM_EXTERN:
    ib_str(b, "extern ");
    ib_str(b, it->as.extern_decl.extern_name != NULL
                   ? it->as.extern_decl.extern_name
                   : "?");
    ib_str(b, "(");
    for (size_t i = 0; i < it->as.extern_decl.n_params; i++) {
      if (i > 0) {
        ib_str(b, ",");
      }
      iface_type(b, it->as.extern_decl.params[i].type, 0);
    }
    ib_str(b, ")");
    if (it->as.extern_decl.return_type != NULL) {
      ib_str(b, "->");
      iface_type(b, it->as.extern_decl.return_type, 0);
    }
    break;
  case LANG_ITEM_DROP:
    ib_str(b, "drop ");
    ib_str(b, it->name != NULL ? it->name : "?");
    ib_str(b, " ");
    iface_type(b, it->as.drop_decl.type, 0);
    break;
  case LANG_ITEM_TRAIT:
  case LANG_ITEM_IMPL:
    ib_str(b, it->kind == LANG_ITEM_TRAIT ? "trait " : "impl ");
    ib_str(b, it->name != NULL ? it->name : "?");
    if (it->kind == LANG_ITEM_IMPL) {
      iface_type(b, it->as.methods.for_type, 0);
    } else {
      iface_generics(b, it);
    }
    iface_methods(b, it, depth);
    break;
  case LANG_ITEM_SERVICE:
    ib_str(b, "service ");
    ib_str(b, it->name != NULL ? it->name : "?");
    ib_str(b, "{");
    for (size_t i = 0; i < it->as.service_decl.n_methods; i++) {
      if (i > 0) {
        ib_str(b, ";");
      }
      iface_fn_sig(b, it->as.service_decl.methods[i]);
    }
    ib_str(b, "}");
    break;
  case LANG_ITEM_PROVIDER:
    ib_str(b, "provider ");
    ib_str(b, it->name != NULL ? it->name : "?");
    ib_str(b, ":");
    iface_path(b, &it->as.provider_decl.service);
    ib_str(b, "{");
    for (size_t i = 0; i < it->as.provider_decl.n_methods; i++) {
      if (i > 0) {
        ib_str(b, ";");
      }
      iface_fn_sig(b, it->as.provider_decl.methods[i]);
    }
    ib_str(b, "}");
    break;
  case LANG_ITEM_TEST:
    /* tests are not part of the public interface */
    break;
  }
}

static int iface_render(const LangModule *mod, IfaceBuf *b) {
  ib_str(b, "LDR-IFACE-v1\n");
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || !it->is_pub) {
      continue;
    }
    iface_item(b, it, 0);
    ib_str(b, "\n");
  }
  return !b->oom;
}

char *lang_module_interface_text(const LangModule *mod, size_t *out_len) {
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (mod == NULL) {
    return NULL;
  }
  IfaceBuf b;
  memset(&b, 0, sizeof(b));
  if (!iface_render(mod, &b)) {
    ib_free(&b);
    return NULL;
  }
  size_t len = b.len;
  unsigned char *text = (unsigned char *)malloc(len + 1u);
  if (text == NULL) {
    ib_free(&b);
    return NULL;
  }
  if (len > 0 && b.data != NULL) {
    memcpy(text, b.data, len);
  }
  text[len] = '\0';
  ib_free(&b);
  if (out_len != NULL) {
    *out_len = len;
  }
  return (char *)text;
}

void lang_module_interface_hash(const LangModule *mod,
                                const unsigned char content_hash[32],
                                int parse_error, unsigned char out[32]) {
  if (parse_error || mod == NULL) {
    LangHash s;
    lang_hash_init(&s);
    const char *tag = "LDR-ERROR-IFACE";
    lang_hash_update(&s, tag, strlen(tag));
    lang_hash_update(&s, content_hash, 32);
    lang_hash_final(&s, out);
    return;
  }
  IfaceBuf b;
  memset(&b, 0, sizeof(b));
  if (!iface_render(mod, &b)) {
    ib_free(&b);
    memset(out, 0, 32);
    return;
  }
  LangHash s;
  lang_hash_init(&s);
  if (b.len > 0 && b.data != NULL) {
    lang_hash_update(&s, b.data, b.len);
  }
  lang_hash_final(&s, out);
  ib_free(&b);
}


