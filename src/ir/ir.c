#include "ir.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Utilities                                                              */
/* ---------------------------------------------------------------------- */

static char *ir_strdup(const char *s) {
  if (s == NULL) {
    s = "";
  }
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, s, n + 1u);
  return out;
}

/* ---------------------------------------------------------------------- */
/* Issue list                                                             */
/* ---------------------------------------------------------------------- */

void lang_ir_issues_init(LangIrIssueList *list) {
  if (list != NULL) {
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
  }
}

void lang_ir_issues_free(LangIrIssueList *list) {
  if (list == NULL) {
    return;
  }
  free(list->items);
  list->items = NULL;
  list->count = 0;
  list->cap = 0;
}

int lang_ir_issue_add(LangIrIssueList *list, const char *code,
                      const char *function, size_t instr, const char *fmt,
                      ...) {
  if (list == NULL) {
    return 0;
  }
  if (list->count == list->cap) {
    size_t nc = list->cap == 0 ? 8u : list->cap * 2u;
    if (nc < list->cap || nc > SIZE_MAX / sizeof(LangIrIssue)) {
      return -1;
    }
    LangIrIssue *grown =
        (LangIrIssue *)realloc(list->items, nc * sizeof(LangIrIssue));
    if (grown == NULL) {
      return -1;
    }
    list->items = grown;
    list->cap = nc;
  }
  LangIrIssue *it = &list->items[list->count];
  memset(it, 0, sizeof(*it));
  if (code != NULL) {
    snprintf(it->code, sizeof(it->code), "%s", code);
  } else {
    snprintf(it->code, sizeof(it->code), "%s", "E0000");
  }
  if (function != NULL) {
    snprintf(it->function, sizeof(it->function), "%s", function);
  }
  it->instr = instr;
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(it->message, sizeof(it->message), fmt, ap);
  va_end(ap);
  list->count++;
  return 0;
}

static void json_put_string(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s; *p != 0; p++) {
    unsigned char c = *p;
    switch (c) {
      case '"':
        fputs("\\\"", out);
        break;
      case '\\':
        fputs("\\\\", out);
        break;
      case '\n':
        fputs("\\n", out);
        break;
      case '\r':
        fputs("\\r", out);
        break;
      case '\t':
        fputs("\\t", out);
        break;
      default:
        if (c < 0x20u) {
          fprintf(out, "\\u%04x", (unsigned)c);
        } else {
          fputc((int)c, out);
        }
        break;
    }
  }
  fputc('"', out);
}

void lang_ir_issues_print(FILE *out, const LangIrIssueList *list,
                          const char *path, int json) {
  if (list == NULL) {
    return;
  }
  if (json) {
    fputs("{\"schema_version\":1,\"diagnostics\":[", out);
    for (size_t i = 0; i < list->count; i++) {
      const LangIrIssue *it = &list->items[i];
      if (i > 0) {
        fputc(',', out);
      }
      fputs("{\"severity\":\"error\",\"code\":", out);
      json_put_string(out, it->code);
      fputs(",\"message\":", out);
      json_put_string(out, it->message);
      if (path != NULL) {
        fputs(",\"file\":", out);
        json_put_string(out, path);
      }
      if (it->function[0] != '\0') {
        fputs(",\"function\":", out);
        json_put_string(out, it->function);
      }
      if (it->instr != SIZE_MAX) {
        fprintf(out, ",\"instruction\":%zu", it->instr);
      }
      fputc('}', out);
    }
    fputs("]}\n", out);
    return;
  }
  for (size_t i = 0; i < list->count; i++) {
    const LangIrIssue *it = &list->items[i];
    if (path != NULL && it->function[0] != '\0') {
      if (it->instr != SIZE_MAX) {
        fprintf(out, "%s: error: %s [%s] (function '%s', instruction %zu)\n",
                path, it->message, it->code, it->function, it->instr);
      } else {
        fprintf(out, "%s: error: %s [%s] (function '%s')\n", path,
                it->message, it->code, it->function);
      }
    } else if (path != NULL) {
      fprintf(out, "%s: error: %s [%s]\n", path, it->message, it->code);
    } else if (it->function[0] != '\0') {
      if (it->instr != SIZE_MAX) {
        fprintf(out, "error: %s [%s] (function '%s', instruction %zu)\n",
                it->message, it->code, it->function, it->instr);
      } else {
        fprintf(out, "error: %s [%s] (function '%s')\n", it->message,
                it->code, it->function);
      }
    } else {
      fprintf(out, "error: %s [%s]\n", it->message, it->code);
    }
  }
}

/* ---------------------------------------------------------------------- */
/* Types and builtins                                                     */
/* ---------------------------------------------------------------------- */

int lang_ir_enum_packing(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM) {
    return LANG_IR_ENUM_PACK_NONE;
  }
  return (int)mod->types[type].enum_packing;
}

static unsigned enum_src_kind_bits(uint8_t src_kind, uint32_t ir_kind) {
  switch (src_kind & LANG_IR_SRC_KIND_MASK) {
    case LANG_TYPE_BOOL:
      return 1u;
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
      break;
  }
  if (ir_kind == LIR_T_BOOL) {
    return 1u;
  }
  if (ir_kind == LIR_T_I32 || ir_kind == LIR_T_U32) {
    return 32u;
  }
  if (ir_kind == LIR_T_I64 || ir_kind == LIR_T_U64) {
    return 64u;
  }
  return 0u;
}

static unsigned enum_payload_width_at(const LangIrModule *mod,
                                      const LangIrVariant *var,
                                      uint32_t payload) {
  (void)mod;
  if (var->payload_types == NULL || payload >= var->n_payload) {
    return 0u;
  }
  uint8_t sk = 0u;
  if (var->payload_kinds != NULL) {
    sk = var->payload_kinds[payload];
  }
  return enum_src_kind_bits(sk, var->payload_types[payload]);
}

unsigned lang_ir_enum_payload_bits(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM) {
    return 64u;
  }
  const LangIrType *t = &mod->types[type];
  switch (t->enum_packing) {
    case LANG_IR_ENUM_PACK_BOOL:
      return 1u;
    case LANG_IR_ENUM_PACK_WORD32:
      return 32u;
    case LANG_IR_ENUM_PACK_FIELDS:
      return t->enum_payload_bits > 64u ? 64u : t->enum_payload_bits;
    case LANG_IR_ENUM_PACK_NICHE64:
      return 64u;
    default:
      return 64u;
  }
}

unsigned lang_ir_enum_tag_shift(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM) {
    return 64u;
  }
  const LangIrType *t = &mod->types[type];
  switch (t->enum_packing) {
    case LANG_IR_ENUM_PACK_BOOL:
      return 1u;
    case LANG_IR_ENUM_PACK_WORD32:
      return 32u;
    case LANG_IR_ENUM_PACK_FIELDS:
      return t->enum_payload_bits > 64u ? 64u : t->enum_payload_bits;
    default:
      return 64u;
  }
}

unsigned lang_ir_enum_payload_width(const LangIrModule *mod, uint32_t type,
                                    uint32_t variant, uint32_t payload) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM) {
    return 0u;
  }
  const LangIrType *t = &mod->types[type];
  if (t->enum_packing == LANG_IR_ENUM_PACK_NONE ||
      t->variants == NULL || variant >= t->n_variants) {
    return 0u;
  }
  if (t->enum_packing == LANG_IR_ENUM_PACK_NICHE64) {
    return 64u;
  }
  const LangIrVariant *var = &t->variants[variant];
  return enum_payload_width_at(mod, var, payload);
}

unsigned lang_ir_enum_payload_shift(const LangIrModule *mod, uint32_t type,
                                    uint32_t variant, uint32_t payload) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM) {
    return 0u;
  }
  const LangIrType *t = &mod->types[type];
  if (t->enum_packing != LANG_IR_ENUM_PACK_FIELDS) {
    return 0u;
  }
  if (t->variants == NULL || variant >= t->n_variants) {
    return 0u;
  }
  const LangIrVariant *var = &t->variants[variant];
  if (var->payload_types == NULL || payload >= var->n_payload) {
    return 0u;
  }
  unsigned shift = 0u;
  for (uint32_t p = 0; p < payload; p++) {
    shift += enum_payload_width_at(mod, var, p);
  }
  return shift;
}

int lang_ir_enum_payload_signed(const LangIrModule *mod, uint32_t type,
                                uint32_t variant, uint32_t payload) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM ||
      mod->types[type].variants == NULL ||
      variant >= mod->types[type].n_variants) {
    return 0;
  }
  const LangIrVariant *var = &mod->types[type].variants[variant];
  if (var->payload_types == NULL || payload >= var->n_payload) {
    return 0;
  }
  if (var->payload_kinds != NULL) {
    switch (var->payload_kinds[payload] & LANG_IR_SRC_KIND_MASK) {
      case LANG_TYPE_I8:
      case LANG_TYPE_I16:
      case LANG_TYPE_I32:
        return 1;
      case LANG_TYPE_U8:
      case LANG_TYPE_U16:
      case LANG_TYPE_U32:
        return 0;
      default:
        break;
    }
  }
  return var->payload_types[payload] == LIR_T_I32 ? 1 : 0;
}

unsigned lang_ir_enum_storage_width(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM) {
    return 8u;
  }
  const LangIrType *t = &mod->types[type];
  uint64_t bits = 64u;
  uint64_t nv = (uint64_t)t->n_variants;
  uint64_t tag_bits = 0u;
  while (tag_bits < 64u && (UINT64_C(1) << tag_bits) < nv) {
    tag_bits++;
  }
  switch (t->enum_packing) {
    case LANG_IR_ENUM_PACK_BOOL:
      bits = 1u + tag_bits;
      break;
    case LANG_IR_ENUM_PACK_WORD32:
      bits = 32u + tag_bits;
      break;
    case LANG_IR_ENUM_PACK_FIELDS:
      bits = (uint64_t)t->enum_payload_bits +
             (nv > 1u ? tag_bits : 0u);
      break;
    default:
      return 8u;
  }
  if (bits <= 8u) {
    return 1u;
  }
  if (bits <= 16u) {
    return 2u;
  }
  if (bits <= 32u) {
    return 4u;
  }
  return 8u;
}

int lang_ir_enum_niche_nullary(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM ||
      mod->types[type].enum_packing != LANG_IR_ENUM_PACK_NICHE64) {
    return -1;
  }
  return (int)mod->types[type].niche_nullary_variant;
}

int lang_ir_enum_niche_payload(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_ENUM ||
      mod->types[type].enum_packing != LANG_IR_ENUM_PACK_NICHE64) {
    return -1;
  }
  return (int)mod->types[type].niche_payload_variant;
}

int lang_ir_layout_field_offset(const LangIrModule *mod, uint32_t struct_type,
                                uint32_t field, uint64_t *out_offset) {
  if (mod == NULL || out_offset == NULL || struct_type >= mod->n_types) {
    return -1;
  }
  const LangIrType *t = &mod->types[struct_type];
  if (t->kind != LIR_T_STRUCT || !t->layout_valid ||
      t->field_offsets == NULL || field >= t->n_fields) {
    return -1;
  }
  *out_offset = t->field_offsets[field];
  return 0;
}

int lang_ir_layout_type_meta(const LangIrModule *mod, uint32_t type,
                             uint64_t *out_size, uint64_t *out_align,
                             uint64_t *out_stride) {
  if (mod == NULL || type >= mod->n_types) {
    return -1;
  }
  const LangIrType *t = &mod->types[type];
  if (!t->layout_valid) {
    return -1;
  }
  if (out_size != NULL) {
    *out_size = t->layout_size;
  }
  if (out_align != NULL) {
    *out_align = t->layout_align;
  }
  if (out_stride != NULL) {
    *out_stride = t->layout_stride;
  }
  return 0;
}

LangIrNativeSlot lang_ir_native_field(const LangIrModule *mod, uint32_t type,
                                      uint32_t field) {
  LangIrNativeSlot slot = {8u * (uint64_t)field, 8u, 3u, 0u};
  if (mod != NULL && type < mod->n_types) {
    const LangIrType *t = &mod->types[type];
    if (t->kind == LIR_T_STRUCT && t->native_valid != 0u &&
        t->native_fields != NULL && field < t->n_fields) {
      slot = t->native_fields[field];
    }
  }
  return slot;
}

LangIrNativeSlot lang_ir_native_elem(const LangIrModule *mod, uint32_t type) {
  LangIrNativeSlot slot = {0u, 8u, 3u, 0u};
  if (mod != NULL && type < mod->n_types) {
    const LangIrType *t = &mod->types[type];
    if (t->kind == LIR_T_ARRAY && t->native_valid != 0u) {
      if (t->native_elem_width == 4u) {
        slot.width = 4u;
        slot.shift = 2u;
        slot.is_signed = t->elem == (uint32_t)LIR_T_I32 ? 1u : 0u;
      } else if (t->native_elem_width == 2u) {
        slot.width = 2u;
        slot.shift = 1u;
        slot.is_signed = t->elem == (uint32_t)LIR_T_I32 ? 1u : 0u;
      } else if (t->native_elem_width == 1u) {
        slot.width = 1u;
        slot.shift = 0u;
        slot.is_signed = t->elem == (uint32_t)LIR_T_I32 ? 1u : 0u;
      }
    }
  }
  return slot;
}

uint64_t lang_ir_native_struct_words(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types ||
      mod->types[type].kind != LIR_T_STRUCT) {
    return 0u;
  }
  const LangIrType *t = &mod->types[type];
  return t->native_valid != 0u ? t->native_words : (uint64_t)t->n_fields;
}

uint64_t lang_ir_native_array_words(const LangIrModule *mod, uint32_t type,
                                    uint64_t count) {
  uint64_t per_word = 8u / (uint64_t)lang_ir_native_elem(mod, type).width;
  return count / per_word + (count % per_word != 0u ? 1u : 0u);
}

int lang_ir_type_is_integer(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types) {
    return 0;
  }
  LangIrTypeKind k = mod->types[type].kind;
  return k == LIR_T_I32 || k == LIR_T_I64 || k == LIR_T_U32 ||
         k == LIR_T_U64;
}

int lang_ir_type_is_signed(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types) {
    return 0;
  }
  LangIrTypeKind k = mod->types[type].kind;
  return k == LIR_T_I32 || k == LIR_T_I64;
}

int lang_ir_type_is_float(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types) {
    return 0;
  }
  return mod->types[type].kind == LIR_T_F64;
}

int lang_ir_type_is_numeric(const LangIrModule *mod, uint32_t type) {
  return lang_ir_type_is_integer(mod, type) ||
         lang_ir_type_is_float(mod, type);
}

LangTypeKind lang_ir_cast_kind(const LangIrModule *mod, uint32_t ir_type,
                               uint32_t stored) {
  LangTypeKind k = (LangTypeKind)(stored & LANG_IR_CAST_SRC_MASK);
  if (k == LANG_TYPE_BOOL || k == LANG_TYPE_F32 || k == LANG_TYPE_F64 ||
      lang_type_kind_is_integer(k)) {
    return k;
  }
  if (mod == NULL || ir_type >= mod->n_types) {
    return LANG_TYPE_VOID;
  }
  switch (mod->types[ir_type].kind) {
    case LIR_T_BOOL:
      return LANG_TYPE_BOOL;
    case LIR_T_I32:
      return LANG_TYPE_I32;
    case LIR_T_I64:
      return LANG_TYPE_I64;
    case LIR_T_U32:
      return LANG_TYPE_U32;
    case LIR_T_U64:
      return LANG_TYPE_U64;
    case LIR_T_F64:
      return LANG_TYPE_F64;
    default:
      return LANG_TYPE_VOID;
  }
}

void lang_ir_type_format(const LangIrModule *mod, uint32_t type, char *buf,
                         size_t cap) {
  if (cap == 0) {
    return;
  }
  if (mod == NULL || type >= mod->n_types) {
    snprintf(buf, cap, "<bad-type-%u>", (unsigned)type);
    return;
  }
  const LangIrType *t = &mod->types[type];
  switch (t->kind) {
    case LIR_T_VOID:
      snprintf(buf, cap, "void");
      break;
    case LIR_T_BOOL:
      snprintf(buf, cap, "bool");
      break;
    case LIR_T_I32:
      snprintf(buf, cap, "i32");
      break;
    case LIR_T_I64:
      snprintf(buf, cap, "i64");
      break;
    case LIR_T_U32:
      snprintf(buf, cap, "u32");
      break;
    case LIR_T_U64:
      snprintf(buf, cap, "u64");
      break;
    case LIR_T_F64:
      snprintf(buf, cap, "f64");
      break;
    case LIR_T_STR:
      snprintf(buf, cap, "str");
      break;
    case LIR_T_ARRAY: {
      char eb[64];
      lang_ir_type_format(mod, t->elem, eb, sizeof(eb));
      snprintf(buf, cap, "%s[%lld]", eb, (long long)t->len);
      break;
    }
    case LIR_T_STRUCT:
      snprintf(buf, cap, "struct %s",
               t->name != NULL ? t->name : "<anon>");
      break;
    case LIR_T_ENUM:
      snprintf(buf, cap, "enum %s", t->name != NULL ? t->name : "<anon>");
      break;
    case LIR_T_FN: {
      size_t used = 0;
      int n = snprintf(buf, cap, "fn(");
      if (n > 0) used = (size_t)n < cap ? (size_t)n : cap - 1u;
      for (uint32_t j = 0; j < t->n_fn_params &&
                          t->fn_params != NULL && used < cap - 1u; j++) {
        char pb[64];
        lang_ir_type_format(mod, t->fn_params[j], pb, sizeof(pb));
        n = snprintf(buf + used, cap - used, "%s%s",
                     j == 0u ? "" : ", ", pb);
        if (n > 0) used = used + (size_t)n < cap ? used + (size_t)n : cap - 1u;
      }
      if (used < cap - 1u) {
        if (t->fn_ret == LIR_T_VOID) {
          (void)snprintf(buf + used, cap - used, ")");
        } else {
          char rb[64];
          lang_ir_type_format(mod, t->fn_ret, rb, sizeof(rb));
          (void)snprintf(buf + used, cap - used, ") -> %s", rb);
        }
      }
      buf[cap - 1u] = '\0';
      break;
    }
    default:
      snprintf(buf, cap, "<bad-type>");
      break;
  }
}

/* Builtin signatures live in the frontend (ast.c) so the type checker and IR
 * lowering share one prelude surface table. Ordering here must match
 * LangIrBuiltin in ir.h. */
static const LangBuiltinFnSig *builtin_sig(unsigned id) {
  if (id == (unsigned)LIR_B_CONTRACT) {
    static const LangBuiltinFnSig contract_sig = {
        "__lang_contract_check", 1, LANG_TYPE_BOOL, LANG_TYPE_VOID,
        LANG_TYPE_VOID};
    return &contract_sig;
  }
  if (id >= (unsigned)lang_builtin_fn_count()) {
    return NULL;
  }
  return lang_builtin_fn(id);
}

static uint32_t lang_kind_to_ir_prim(LangTypeKind kind) {
  switch (kind) {
    case LANG_TYPE_BOOL:
      return LIR_T_BOOL;
    case LANG_TYPE_I32:
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
      return LIR_T_I32;
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
      return LIR_T_I64;
    case LANG_TYPE_U32:
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
      return LIR_T_U32;
    case LANG_TYPE_U64:
    case LANG_TYPE_USIZE:
      return LIR_T_U64;
    case LANG_TYPE_F64:
    case LANG_TYPE_F32:
      return LIR_T_F64;
    case LANG_TYPE_STR:
      return LIR_T_STR;
    default:
      return LIR_T_VOID;
  }
}

const char *lang_ir_builtin_name(unsigned id) {
  const LangBuiltinFnSig *sig = builtin_sig(id);
  return sig != NULL ? sig->name : NULL;
}

const char *lang_ir_os_builtin_symbol(unsigned id) {
  switch (id) {
    case LIR_B_OS_ARGS_COUNT: return "lang_rt_os_args_count";
    case LIR_B_OS_ARG: return "lang_rt_os_arg";
    case LIR_B_OS_ENV: return "lang_rt_os_env";
    case LIR_B_OS_ENV_EXISTS: return "lang_rt_os_env_exists";
    case LIR_B_OS_EXIT: return "lang_rt_os_exit";
    case LIR_B_OS_CWD: return "lang_rt_os_cwd";
    case LIR_B_OS_CHDIR: return "lang_rt_os_chdir";
    case LIR_B_OS_FILE_EXISTS: return "lang_rt_os_file_exists";
    case LIR_B_OS_FILE_READ: return "lang_rt_os_file_read";
    case LIR_B_OS_FILE_WRITE: return "lang_rt_os_file_write";
    case LIR_B_OS_FILE_REMOVE: return "lang_rt_os_file_remove";
    case LIR_B_OS_FILE_APPEND: return "lang_rt_os_file_append";
    case LIR_B_OS_FILE_SIZE: return "lang_rt_os_file_size";
    case LIR_B_OS_FILE_COPY: return "lang_rt_os_file_copy";
    case LIR_B_OS_MKDIR: return "lang_rt_os_mkdir";
    case LIR_B_OS_RMDIR: return "lang_rt_os_rmdir";
    case LIR_B_OS_RENAME: return "lang_rt_os_rename";
    case LIR_B_OS_DIR_EXISTS: return "lang_rt_os_dir_exists";
    case LIR_B_OS_SPAWN: return "lang_rt_os_spawn";
    case LIR_B_OS_WAIT: return "lang_rt_os_wait";
    case LIR_B_OS_WALL_TIME_SECS: return "lang_rt_os_wall_time_secs";
    case LIR_B_OS_WALL_TIME_NS: return "lang_rt_os_wall_time_ns";
    case LIR_B_OS_FD_OPEN: return "lang_rt_os_fd_open";
    case LIR_B_OS_FD_READ: return "lang_rt_os_fd_read";
    case LIR_B_OS_FD_WRITE: return "lang_rt_os_fd_write";
    case LIR_B_OS_FD_SEEK_SET: return "lang_rt_os_fd_seek_set";
    case LIR_B_OS_FD_SEEK_CUR: return "lang_rt_os_fd_seek_cur";
    case LIR_B_OS_FD_SEEK_END: return "lang_rt_os_fd_seek_end";
    case LIR_B_OS_FD_CLOSE: return "lang_rt_os_fd_close";
    case LIR_B_OS_FD_STAT: return "lang_rt_os_fd_stat";
    case LIR_B_OS_STAT: return "lang_rt_os_stat";
    case LIR_B_OS_LSTAT: return "lang_rt_os_lstat";
    case LIR_B_OS_FD_TRUNCATE: return "lang_rt_os_fd_truncate";
    case LIR_B_OS_TRUNCATE: return "lang_rt_os_truncate";
    case LIR_B_OS_CHMOD: return "lang_rt_os_chmod";
    case LIR_B_OS_FCHMOD: return "lang_rt_os_fchmod";
    case LIR_B_OS_SYMLINK: return "lang_rt_os_symlink";
    case LIR_B_OS_READLINK: return "lang_rt_os_readlink";
    case LIR_B_OS_PIPE: return "lang_rt_os_pipe";
    case LIR_B_OS_LIST_DIR: return "lang_rt_os_list_dir";
    case LIR_B_OS_ENV_RAW: return "lang_rt_os_env_raw";
    case LIR_B_OS_SPAWN_EX: return "lang_rt_os_spawn_ex";
    case LIR_B_OS_NET_SOCKET: return "lang_rt_os_net_socket";
    case LIR_B_OS_NET_BIND: return "lang_rt_os_net_bind";
    case LIR_B_OS_NET_LISTEN: return "lang_rt_os_net_listen";
    case LIR_B_OS_NET_ACCEPT: return "lang_rt_os_net_accept";
    case LIR_B_OS_NET_CONNECT: return "lang_rt_os_net_connect";
    case LIR_B_OS_NET_SEND: return "lang_rt_os_net_send";
    case LIR_B_OS_NET_RECV: return "lang_rt_os_net_recv";
    case LIR_B_OS_NET_SENDTO: return "lang_rt_os_net_sendto";
    case LIR_B_OS_NET_RECVFROM: return "lang_rt_os_net_recvfrom";
    case LIR_B_OS_NET_CLOSE: return "lang_rt_os_net_close";
    case LIR_B_OS_NET_LOCAL_PORT: return "lang_rt_os_net_local_port";
    case LIR_B_OS_NET_SOCKET6: return "lang_rt_os_net_socket6";
    case LIR_B_OS_NET_BIND6: return "lang_rt_os_net_bind6";
    case LIR_B_OS_NET_CONNECT6: return "lang_rt_os_net_connect6";
    case LIR_B_OS_NET_SENDTO6: return "lang_rt_os_net_sendto6";
    case LIR_B_OS_NET_RECVFROM6: return "lang_rt_os_net_recvfrom6";
    case LIR_B_OS_NET_UNIX_SOCKET: return "lang_rt_os_net_unix_socket";
    case LIR_B_OS_NET_UNIX_BIND: return "lang_rt_os_net_unix_bind";
    case LIR_B_OS_NET_UNIX_CONNECT: return "lang_rt_os_net_unix_connect";
    default: return NULL;
  }
}

int lang_ir_builtin_lookup(const char *name) {
  if (name == NULL) {
    return -1;
  }
  for (int i = 0; i < (int)LIR_B_COUNT; i++) {
    const LangBuiltinFnSig *sig = builtin_sig((unsigned)i);
    if (sig != NULL && strcmp(name, sig->name) == 0) {
      return i;
    }
  }
  return -1;
}

int lang_ir_builtin_arity(unsigned id) {
  const LangBuiltinFnSig *sig = builtin_sig(id);
  return sig != NULL ? sig->arity : -1;
}

uint32_t lang_ir_builtin_arg_type(unsigned id, unsigned arg) {
  const LangBuiltinFnSig *sig = builtin_sig(id);
  if (sig == NULL || arg >= (unsigned)sig->arity) {
    return LIR_T_VOID;
  }
  return lang_kind_to_ir_prim(arg == 0u ? sig->arg0 : sig->arg1);
}

uint32_t lang_ir_builtin_ret_type(unsigned id) {
  const LangBuiltinFnSig *sig = builtin_sig(id);
  if (sig == NULL) {
    return LIR_T_VOID;
  }
  return lang_kind_to_ir_prim(sig->ret);
}

#define LANG_CTOR_PREFIX "__lang_ctor_"
#define LANG_STR_OP_PREFIX "__lang_str_"
#define LANG_IMPL_FN_PREFIX "__lang_impl_"

static void impl_method_ir_name(size_t item_index, size_t method_index,
                                char *buf, size_t cap) {
  (void)snprintf(buf, cap, "%s%zu_%zu", LANG_IMPL_FN_PREFIX, item_index,
                 method_index);
}

/* ---------------------------------------------------------------------- */
/* Pre-sema string operator compatibility rewrite                         */
/* ---------------------------------------------------------------------- */

typedef struct StrSym {
  const char *name;
  const LangType *type;
  int is_str;
} StrSym;

typedef struct StrScope {
  StrSym *syms;
  size_t n;
  size_t cap;
} StrScope;

typedef struct ExprInfo {
  int is_str;
  const LangType *type;
} ExprInfo;

static int lang_type_is_str_resolved(const LangModule *mod,
                                     const LangType *t, int depth) {
  if (t == NULL || depth > 32) {
    return 0;
  }
  if (t->kind == LANG_TYPE_STR) {
    return 1;
  }
  if (t->kind == LANG_TYPE_NAMED && t->path.count == 1 &&
      t->path.parts != NULL && mod != NULL) {
    for (size_t i = 0; i < mod->n_items; i++) {
      const LangItem *it = mod->items[i];
      if (it != NULL && it->kind == LANG_ITEM_TYPE &&
          it->name != NULL && t->path.parts[0] != NULL &&
          strcmp(it->name, t->path.parts[0]) == 0) {
        return lang_type_is_str_resolved(mod, it->as.type_decl.type,
                                         depth + 1);
      }
    }
  }
  return 0;
}

static void strscope_push(StrScope *sc, const char *name,
                          const LangType *type, int is_str) {
  if (name == NULL) {
    return;
  }
  if (sc->n == sc->cap) {
    size_t nc = sc->cap == 0 ? 64u : sc->cap * 2u;
    StrSym *grown = (StrSym *)realloc(sc->syms, nc * sizeof(StrSym));
    if (grown == NULL) {
      return;
    }
    sc->syms = grown;
    sc->cap = nc;
  }
  sc->syms[sc->n].name = name;
  sc->syms[sc->n].type = type;
  sc->syms[sc->n].is_str = is_str;
  sc->n++;
}

static const StrSym *strscope_find_local(const StrScope *sc,
                                         const char *name) {
  if (sc == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = sc->n; i > 0; i--) {
    if (sc->syms[i - 1u].name != NULL &&
        strcmp(sc->syms[i - 1u].name, name) == 0) {
      return &sc->syms[i - 1u];
    }
  }
  return NULL;
}

static const LangItem *find_item_by_name(const LangModule *mod,
                                         const char *name,
                                         LangItemKind *kinds,
                                         size_t n_kinds) {
  if (mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || it->name == NULL || strcmp(it->name, name) != 0) {
      continue;
    }
    for (size_t k = 0; k < n_kinds; k++) {
      if (it->kind == kinds[k]) {
        return it;
      }
    }
  }
  return NULL;
}

static int str_rewrite_expr(LangModule *mod, StrScope *sc, LangExpr *e);
static void str_rewrite_block(LangModule *mod, StrScope *sc, LangBlock *blk);

static ExprInfo str_expr_info(LangModule *mod, StrScope *sc, const LangExpr *e) {
  ExprInfo info;
  memset(&info, 0, sizeof(info));
  if (e == NULL) {
    return info;
  }
  switch (e->kind) {
    case LANG_EXPR_STRING:
      info.is_str = 1;
      return info;
    case LANG_EXPR_IDENT: {
      const char *nm = e->as.ident.name;
      const StrSym *sym = strscope_find_local(sc, nm);
      if (sym != NULL) {
        info.is_str = sym->is_str;
        info.type = sym->type;
        return info;
      }
      LangItemKind kinds[2] = {LANG_ITEM_CONST, LANG_ITEM_GLOBAL};
      const LangItem *it = find_item_by_name(mod, nm, kinds, 2);
      if (it != NULL) {
        info.type = it->as.const_decl.type;
        info.is_str =
            lang_type_is_str_resolved(mod, info.type, 0);
      }
      return info;
    }
    case LANG_EXPR_CALL: {
      const LangExpr *callee = e->as.call.callee;
      if (callee == NULL || callee->kind != LANG_EXPR_IDENT) {
        return info;
      }
      const char *nm = callee->as.ident.name;
      if (nm != NULL && strcmp(nm, "str_concat") == 0) {
        info.is_str = 1;
        return info;
      }
      if (nm != NULL && strcmp(nm, "str_len") == 0) {
        return info;
      }
      LangItemKind kinds[2] = {LANG_ITEM_FN, LANG_ITEM_EXTERN};
      const LangItem *fn = find_item_by_name(mod, nm, kinds, 2);
      if (fn != NULL) {
        const LangType *rt = fn->kind == LANG_ITEM_FN
                                 ? fn->as.fn.return_type
                                 : fn->as.extern_decl.return_type;
        info.type = rt;
        info.is_str = lang_type_is_str_resolved(mod, rt, 0);
      }
      return info;
    }
    case LANG_EXPR_UNARY: {
      if (e->as.unary.op == LANG_UN_MUT ||
          e->as.unary.op == LANG_UN_MOVE) {
        return str_expr_info(mod, sc, e->as.unary.operand);
      }
      return info;
    }
    case LANG_EXPR_CAST:
      return info;
    case LANG_EXPR_BINARY: {
      if (e->as.binary.op == LANG_BIN_ADD) {
        ExprInfo l = str_expr_info(mod, sc, e->as.binary.lhs);
        ExprInfo r = str_expr_info(mod, sc, e->as.binary.rhs);
        if (l.is_str && r.is_str) {
          info.is_str = 1;
        }
      }
      return info;
    }
    case LANG_EXPR_ASSIGN: {
      ExprInfo t = str_expr_info(mod, sc, e->as.assign.target);
      return t;
    }
    case LANG_EXPR_FIELD: {
      ExprInfo b = str_expr_info(mod, sc, e->as.field.base);
      if (b.type != NULL && b.type->kind == LANG_TYPE_NAMED &&
          b.type->path.count == 1 && b.type->path.parts != NULL) {
        LangItemKind kinds[1] = {LANG_ITEM_STRUCT};
        const LangItem *st =
            find_item_by_name(mod, b.type->path.parts[0], kinds, 1);
        if (st != NULL) {
          for (size_t fi = 0; fi < st->as.struct_decl.n_fields; fi++) {
            if (st->as.struct_decl.fields[fi].name != NULL &&
                e->as.field.field != NULL &&
                strcmp(st->as.struct_decl.fields[fi].name,
                       e->as.field.field) == 0) {
              info.type = st->as.struct_decl.fields[fi].type;
              info.is_str =
                  lang_type_is_str_resolved(mod, info.type, 0);
              break;
            }
          }
        }
      }
      return info;
    }
    default:
      return info;
  }
}

static int str_rewrite_to_call(LangModule *mod, LangExpr *e,
                               const char *fn_name) {
  LangExpr *lhs = e->as.binary.lhs;
  LangExpr *rhs = e->as.binary.rhs;
  LangSpan span = e->span;
  LangExpr *callee =
      (LangExpr *)lang_arena_alloc(&mod->arena, sizeof(LangExpr));
  LangExpr **args =
      (LangExpr **)lang_arena_alloc(&mod->arena, 2u * sizeof(LangExpr *));
  if (callee == NULL || args == NULL) {
    return -1;
  }
  memset(callee, 0, sizeof(*callee));
  callee->kind = LANG_EXPR_IDENT;
  callee->span = span;
  callee->as.ident.name =
      (const char *)lang_arena_strndup(&mod->arena, fn_name,
                                       strlen(fn_name));
  if (callee->as.ident.name == NULL) {
    return -1;
  }
  args[0] = lhs;
  args[1] = rhs;
  memset(e, 0, sizeof(*e));
  e->kind = LANG_EXPR_CALL;
  e->span = span;
  e->as.call.callee = callee;
  e->as.call.args = args;
  e->as.call.n_args = 2;
  return 0;
}

static int str_rewrite_expr(LangModule *mod, StrScope *sc, LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  switch (e->kind) {
    case LANG_EXPR_UNARY:
      return str_rewrite_expr(mod, sc, e->as.unary.operand);
    case LANG_EXPR_BINARY: {
      if (str_rewrite_expr(mod, sc, e->as.binary.lhs) != 0 ||
          str_rewrite_expr(mod, sc, e->as.binary.rhs) != 0) {
        return -1;
      }
      ExprInfo l = str_expr_info(mod, sc, e->as.binary.lhs);
      ExprInfo r = str_expr_info(mod, sc, e->as.binary.rhs);
      if (l.is_str && r.is_str) {
        const char *repl = NULL;
        switch (e->as.binary.op) {
          case LANG_BIN_ADD:
            repl = "str_concat";
            break;
          case LANG_BIN_LT:
            repl = LANG_STR_OP_PREFIX "lt";
            break;
          case LANG_BIN_LE:
            repl = LANG_STR_OP_PREFIX "le";
            break;
          case LANG_BIN_GT:
            repl = LANG_STR_OP_PREFIX "gt";
            break;
          case LANG_BIN_GE:
            repl = LANG_STR_OP_PREFIX "ge";
            break;
          default:
            break;
        }
        if (repl != NULL &&
            str_rewrite_to_call(mod, e, repl) != 0) {
          return -1;
        }
      }
      return 0;
    }
    case LANG_EXPR_ASSIGN:
      if (str_rewrite_expr(mod, sc, e->as.assign.target) != 0 ||
          str_rewrite_expr(mod, sc, e->as.assign.value) != 0) {
        return -1;
      }
      return 0;
    case LANG_EXPR_CALL: {
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        if (str_rewrite_expr(mod, sc, e->as.call.args[i]) != 0) {
          return -1;
        }
      }
      return 0;
    }
    case LANG_EXPR_INDEX:
      if (str_rewrite_expr(mod, sc, e->as.index.base) != 0 ||
          str_rewrite_expr(mod, sc, e->as.index.index) != 0) {
        return -1;
      }
      return 0;
    case LANG_EXPR_FIELD:
      return str_rewrite_expr(mod, sc, e->as.field.base);
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (str_rewrite_expr(mod, sc, e->as.array.elems[i]) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        if (str_rewrite_expr(mod, sc, e->as.tuple.elems[i]) != 0) {
          return -1;
        }
      }
      return 0;
    case LANG_EXPR_BLOCK:
      str_rewrite_block(mod, sc, e->as.block.block);
      return 0;
    case LANG_EXPR_CAST:
      return str_rewrite_expr(mod, sc, e->as.cast.operand);
    case LANG_EXPR_TRY:
      return str_rewrite_expr(mod, sc, e->as.try_expr.operand);
    case LANG_EXPR_COALESCE:
      if (str_rewrite_expr(mod, sc, e->as.coalesce.lhs) != 0 ||
          str_rewrite_expr(mod, sc, e->as.coalesce.rhs) != 0) {
        return -1;
      }
      return 0;
    case LANG_EXPR_SPAWN:
      if (str_rewrite_expr(mod, sc, e->as.spawn.delay) != 0 ||
          str_rewrite_expr(mod, sc, e->as.spawn.call) != 0) {
        return -1;
      }
      return 0;
    case LANG_EXPR_TIMER:
      return str_rewrite_expr(mod, sc, e->as.timer.call);
    default:
      return 0;
  }
}

/* Find the enum variant named by a path pattern (after loader mangling). */
static const LangVariant *pattern_enum_variant(const LangModule *mod,
                                               const LangPattern *pat) {
  if (mod == NULL || pat == NULL || pat->kind != LANG_PAT_PATH ||
      pat->path.count < 2 || pat->path.parts == NULL) {
    return NULL;
  }
  const char *ename = pat->path.parts[pat->path.count - 2u];
  const char *vname = pat->path.parts[pat->path.count - 1u];
  LangItemKind kinds[1] = {LANG_ITEM_ENUM};
  const LangItem *en = find_item_by_name(mod, ename, kinds, 1);
  if (en == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < en->as.enum_decl.n_variants; i++) {
    if (strcmp(en->as.enum_decl.variants[i].name, vname) == 0) {
      return &en->as.enum_decl.variants[i];
    }
  }
  return NULL;
}

/* Record payload-bound names so string operators in guards/bodies resolve. */
static void strscope_push_pattern(const LangModule *mod, StrScope *sc,
                                  const LangPattern *pat,
                                  const LangType *type) {
  if (pat == NULL) {
    return;
  }
  if (pat->kind == LANG_PAT_IDENT) {
    strscope_push(sc, pat->name, type,
                  lang_type_is_str_resolved(mod, type, 0));
    return;
  }
  if (pat->kind == LANG_PAT_STRUCT) {
    LangItemKind kinds[1] = {LANG_ITEM_STRUCT};
    const LangItem *st =
        pat->name != NULL
            ? find_item_by_name(mod, pat->name, kinds, 1)
            : NULL;
    if (st == NULL) {
      return;
    }
    for (size_t i = 0; i < pat->n_subpatterns &&
                       i < st->as.struct_decl.n_fields;
         i++) {
      strscope_push_pattern(mod, sc, &pat->subpatterns[i],
                            st->as.struct_decl.fields[i].type);
    }
    return;
  }
  if (pat->kind == LANG_PAT_TUPLE) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (type == NULL || !lang_tuple_type_elements(type, &elems, &nelems)) {
      return;
    }
    for (size_t i = 0; i < pat->n_subpatterns && i < nelems; i++) {
      strscope_push_pattern(mod, sc, &pat->subpatterns[i],
                            elems[i]);
    }
    return;
  }
  if (pat->kind != LANG_PAT_PATH || pat->n_subpatterns == 0) {
    return;
  }
  const LangVariant *var = pattern_enum_variant(mod, pat);
  if (var == NULL) {
    return;
  }
  for (size_t i = 0; i < pat->n_subpatterns && i < var->n_payload; i++) {
    strscope_push_pattern(mod, sc, &pat->subpatterns[i], var->payload[i]);
  }
}

static void str_rewrite_stmt(LangModule *mod, StrScope *sc, LangStmt *st) {
  if (st == NULL) {
    return;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      (void)str_rewrite_expr(mod, sc, st->as.local.init);
      strscope_push(sc, st->as.local.name, st->as.local.type,
                    lang_type_is_str_resolved(mod, st->as.local.type, 0));
      break;
    case LANG_STMT_EXPR:
      (void)str_rewrite_expr(mod, sc, st->as.expr_stmt.expr);
      break;
    case LANG_STMT_IF:
      (void)str_rewrite_expr(mod, sc, st->as.if_stmt.cond);
      str_rewrite_block(mod, sc, st->as.if_stmt.then_block);
      if (st->as.if_stmt.else_if != NULL) {
        LangStmt *one = st->as.if_stmt.else_if;
        LangBlock tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.stmts = &one;
        tmp.count = 1;
        str_rewrite_block(mod, sc, &tmp);
      }
      str_rewrite_block(mod, sc, st->as.if_stmt.else_block);
      break;
    case LANG_STMT_WHILE:
      (void)str_rewrite_expr(mod, sc, st->as.while_stmt.cond);
      str_rewrite_block(mod, sc, st->as.while_stmt.body);
      break;
    case LANG_STMT_FOR: {
      (void)str_rewrite_expr(mod, sc, st->as.for_stmt.iter);
      size_t mark = sc->n;
      strscope_push(sc, st->as.for_stmt.var, NULL, 0);
      str_rewrite_block(mod, sc, st->as.for_stmt.body);
      sc->n = mark;
      break;
    }
    case LANG_STMT_LOOP:
      str_rewrite_block(mod, sc, st->as.loop_stmt.body);
      break;
    case LANG_STMT_RETURN:
      (void)str_rewrite_expr(mod, sc, st->as.return_stmt.value);
      break;
    case LANG_STMT_DEFER:
      str_rewrite_block(mod, sc, st->as.defer_stmt.body);
      break;
    case LANG_STMT_UNCHECKED:
      (void)str_rewrite_expr(mod, sc, st->as.unchecked_stmt.requires);
      str_rewrite_block(mod, sc, st->as.unchecked_stmt.body);
      break;
    case LANG_STMT_SCOPE:
      str_rewrite_block(mod, sc, st->as.scope_stmt.body);
      break;
    case LANG_STMT_MATCH: {
      (void)str_rewrite_expr(mod, sc, st->as.match_stmt.scrutinee);
      ExprInfo sinfo =
          str_expr_info(mod, sc, st->as.match_stmt.scrutinee);
      for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
        LangMatchArm *arm = &st->as.match_stmt.arms[a];
        size_t mark = sc->n;
        strscope_push_pattern(mod, sc, &arm->pattern, sinfo.type);
        (void)str_rewrite_expr(mod, sc, arm->guard);
        if (arm->block != NULL) {
          str_rewrite_block(mod, sc, arm->block);
        } else {
          (void)str_rewrite_expr(mod, sc, arm->expr);
        }
        sc->n = mark;
      }
      break;
    }
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      break;
  }
}

static void str_rewrite_block(LangModule *mod, StrScope *sc, LangBlock *blk) {
  if (blk == NULL) {
    return;
  }
  size_t mark = sc->n;
  for (size_t i = 0; i < blk->count; i++) {
    str_rewrite_stmt(mod, sc, blk->stmts[i]);
  }
  sc->n = mark;
}

static int rewrite_string_ops(LangModule *mod) {
  if (mod == NULL) {
    return 0;
  }
  StrScope sc;
  memset(&sc, 0, sizeof(sc));
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it == NULL) {
      continue;
    }
    if (it->kind == LANG_ITEM_FN && it->as.fn.body != NULL) {
      sc.n = 0;
      for (size_t p = 0; p < it->as.fn.n_params; p++) {
        const LangType *pt = it->as.fn.params[p].type;
        strscope_push(&sc, it->as.fn.params[p].name, pt,
                      lang_type_is_str_resolved(mod, pt, 0));
      }
      str_rewrite_block(mod, &sc, it->as.fn.body);
    } else if (it->kind == LANG_ITEM_CONST ||
               it->kind == LANG_ITEM_GLOBAL) {
      sc.n = 0;
      (void)str_rewrite_expr(mod, &sc, it->as.const_decl.init);
    } else if (it->kind == LANG_ITEM_TEST && it->as.test_decl.body != NULL) {
      sc.n = 0;
      for (size_t p = 0; p < it->as.test_decl.n_params; p++) {
        const LangType *pt = it->as.test_decl.params[p].type;
        strscope_push(&sc, it->as.test_decl.params[p].name, pt,
                      lang_type_is_str_resolved(mod, pt, 0));
      }
      str_rewrite_block(mod, &sc, it->as.test_decl.body);
    }
  }
  free(sc.syms);
  return 0;
}

static const LangItem *find_struct_for_ctor(const LangModule *mod,
                                            const char *name) {
  if (mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_FN && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return NULL;
    }
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_STRUCT && it->name != NULL &&
        strcmp(it->name, name) == 0 && it->n_generics == 0) {
      return it;
    }
  }
  return NULL;
}

static const char *make_ctor_name(LangModule *mod, const char *struct_name) {
  size_t n = strlen(LANG_CTOR_PREFIX) + strlen(struct_name);
  char *buf = (char *)malloc(n + 1u);
  if (buf == NULL) {
    return NULL;
  }
  memcpy(buf, LANG_CTOR_PREFIX, strlen(LANG_CTOR_PREFIX));
  memcpy(buf + strlen(LANG_CTOR_PREFIX), struct_name, strlen(struct_name));
  buf[n] = '\0';
  const char *out =
      (const char *)lang_arena_strndup(&mod->arena, buf, n);
  free(buf);
  return out;
}

static void rewrite_ctor_expr(LangModule *mod, LangExpr *e);

static void rewrite_ctor_block(LangModule *mod, LangBlock *blk) {
  if (blk == NULL) {
    return;
  }
  for (size_t i = 0; i < blk->count; i++) {
    LangStmt *st = blk->stmts[i];
    if (st == NULL) {
      continue;
    }
    switch (st->kind) {
      case LANG_STMT_LOCAL:
        rewrite_ctor_expr(mod, st->as.local.init);
        break;
      case LANG_STMT_EXPR:
        rewrite_ctor_expr(mod, st->as.expr_stmt.expr);
        break;
      case LANG_STMT_IF:
        rewrite_ctor_expr(mod, st->as.if_stmt.cond);
        rewrite_ctor_block(mod, st->as.if_stmt.then_block);
        if (st->as.if_stmt.else_if != NULL) {
          LangBlock tmp;
          memset(&tmp, 0, sizeof(tmp));
          tmp.count = 1;
          LangStmt *one = st->as.if_stmt.else_if;
          tmp.stmts = &one;
          rewrite_ctor_block(mod, &tmp);
        }
        rewrite_ctor_block(mod, st->as.if_stmt.else_block);
        break;
      case LANG_STMT_WHILE:
        rewrite_ctor_expr(mod, st->as.while_stmt.cond);
        rewrite_ctor_block(mod, st->as.while_stmt.body);
        break;
      case LANG_STMT_FOR:
        rewrite_ctor_expr(mod, st->as.for_stmt.iter);
        rewrite_ctor_block(mod, st->as.for_stmt.body);
        break;
      case LANG_STMT_LOOP:
        rewrite_ctor_block(mod, st->as.loop_stmt.body);
        break;
      case LANG_STMT_RETURN:
        rewrite_ctor_expr(mod, st->as.return_stmt.value);
        break;
      case LANG_STMT_DEFER:
        rewrite_ctor_block(mod, st->as.defer_stmt.body);
        break;
      case LANG_STMT_UNCHECKED:
        rewrite_ctor_expr(mod, st->as.unchecked_stmt.requires);
        rewrite_ctor_block(mod, st->as.unchecked_stmt.body);
        break;
      case LANG_STMT_SCOPE:
        rewrite_ctor_block(mod, st->as.scope_stmt.body);
        break;
      case LANG_STMT_MATCH:
        rewrite_ctor_expr(mod, st->as.match_stmt.scrutinee);
        for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
          LangMatchArm *arm = &st->as.match_stmt.arms[a];
          rewrite_ctor_expr(mod, arm->guard);
          rewrite_ctor_block(mod, arm->block);
          rewrite_ctor_expr(mod, arm->expr);
        }
        break;
      case LANG_STMT_BREAK:
      case LANG_STMT_CONTINUE:
        break;
    }
  }
}

static void rewrite_ctor_expr(LangModule *mod, LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_CALL: {
      LangExpr *callee = e->as.call.callee;
      if (callee != NULL && callee->kind == LANG_EXPR_IDENT &&
          find_struct_for_ctor(mod, callee->as.ident.name) != NULL) {
        const char *nn = make_ctor_name(mod, callee->as.ident.name);
        if (nn != NULL) {
          callee->as.ident.name = nn;
        }
      }
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        rewrite_ctor_expr(mod, e->as.call.args[i]);
      }
      break;
    }
    case LANG_EXPR_UNARY:
      rewrite_ctor_expr(mod, e->as.unary.operand);
      break;
    case LANG_EXPR_BINARY:
      rewrite_ctor_expr(mod, e->as.binary.lhs);
      rewrite_ctor_expr(mod, e->as.binary.rhs);
      break;
    case LANG_EXPR_ASSIGN:
      rewrite_ctor_expr(mod, e->as.assign.target);
      rewrite_ctor_expr(mod, e->as.assign.value);
      break;
    case LANG_EXPR_INDEX:
      rewrite_ctor_expr(mod, e->as.index.base);
      rewrite_ctor_expr(mod, e->as.index.index);
      break;
    case LANG_EXPR_FIELD:
      rewrite_ctor_expr(mod, e->as.field.base);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        rewrite_ctor_expr(mod, e->as.array.elems[i]);
      }
      break;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        rewrite_ctor_expr(mod, e->as.tuple.elems[i]);
      }
      break;
    case LANG_EXPR_BLOCK:
      rewrite_ctor_block(mod, e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      rewrite_ctor_expr(mod, e->as.cast.operand);
      break;
    case LANG_EXPR_TRY:
      rewrite_ctor_expr(mod, e->as.try_expr.operand);
      break;
    case LANG_EXPR_COALESCE:
      rewrite_ctor_expr(mod, e->as.coalesce.lhs);
      rewrite_ctor_expr(mod, e->as.coalesce.rhs);
      break;
    case LANG_EXPR_SPAWN:
      rewrite_ctor_expr(mod, e->as.spawn.delay);
      rewrite_ctor_expr(mod, e->as.spawn.call);
      break;
    case LANG_EXPR_TIMER:
      rewrite_ctor_expr(mod, e->as.timer.call);
      break;
    default:
      break;
  }
}

static int rewrite_struct_ctors(LangModule *mod) {
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it == NULL) {
      continue;
    }
    if (it->kind == LANG_ITEM_FN && it->as.fn.body != NULL) {
      rewrite_ctor_block(mod, it->as.fn.body);
    } else if (it->kind == LANG_ITEM_CONST ||
               it->kind == LANG_ITEM_GLOBAL) {
      rewrite_ctor_expr(mod, it->as.const_decl.init);
    } else if (it->kind == LANG_ITEM_TEST && it->as.test_decl.body != NULL) {
      rewrite_ctor_block(mod, it->as.test_decl.body);
    }
  }
  return 0;
}

static int mod_has_item_name(const LangModule *mod,
                             LangItem *const *extra, size_t n_extra,
                             const char *name, int value_only) {
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || it->name == NULL || strcmp(it->name, name) != 0) {
      continue;
    }
    if (!value_only || it->kind == LANG_ITEM_FN ||
        it->kind == LANG_ITEM_EXTERN || it->kind == LANG_ITEM_CONST ||
        it->kind == LANG_ITEM_GLOBAL) {
      return 1;
    }
  }
  for (size_t i = 0; i < n_extra; i++) {
    const LangItem *it = extra[i];
    if (it != NULL && it->name != NULL && strcmp(it->name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

int lang_ir_inject_builtins(LangModule *mod) {
  if (mod == NULL) {
    return 1;
  }
  if (rewrite_struct_ctors(mod) != 0) {
    return 1;
  }
  if (rewrite_string_ops(mod) != 0) {
    return 1;
  }
  size_t cap_add = (size_t)LIR_B_COUNT + 2u * mod->n_items + 8u;
  LangItem **add = (LangItem **)calloc(cap_add == 0 ? 1u : cap_add,
                                       sizeof(LangItem *));
  if (add == NULL) {
    return 1;
  }
  size_t n_add = 0;
  for (int b = 0; b < (int)LIR_B_COUNT; b++) {
    if (b == (int)LIR_B_CONTRACT) {
      continue;
    }
    const LangBuiltinFnSig *sig = builtin_sig((unsigned)b);
    if (sig == NULL) {
      free(add);
      return 1;
    }
    const char *name = sig->name;
    if (mod_has_item_name(mod, add, n_add, name, 0)) {
      continue;
    }
    if (n_add == cap_add) {
      free(add);
      return 1;
    }
    LangItem *it =
        (LangItem *)lang_arena_alloc(&mod->arena, sizeof(LangItem));
    if (it == NULL) {
      free(add);
      return 1;
    }
    memset(it, 0, sizeof(*it));
    it->kind = LANG_ITEM_EXTERN;
    it->name = (const char *)lang_arena_strndup(&mod->arena, name,
                                                strlen(name));
    if (it->name == NULL) {
      free(add);
      return 1;
    }
    int arity = sig->arity;
    LangParam *params = NULL;
    if (arity > 0) {
      params = (LangParam *)lang_arena_alloc(
          &mod->arena, (size_t)arity * sizeof(LangParam));
      if (params == NULL) {
        free(add);
        return 1;
      }
      memset(params, 0, (size_t)arity * sizeof(LangParam));
      for (int pi = 0; pi < arity; pi++) {
        LangType *pt =
            (LangType *)lang_arena_alloc(&mod->arena, sizeof(LangType));
        if (pt == NULL) {
          free(add);
          return 1;
        }
        memset(pt, 0, sizeof(*pt));
        pt->kind = pi == 0 ? sig->arg0 : sig->arg1;
        pt->array_len = -1;
        char pname[16];
        (void)snprintf(pname, sizeof(pname), "arg%d", pi);
        params[pi].name = (const char *)lang_arena_strndup(
            &mod->arena, pname, strlen(pname));
        if (params[pi].name == NULL) {
          free(add);
          return 1;
        }
        params[pi].type = pt;
      }
    }
    it->as.extern_decl.extern_name =
        (const char *)lang_arena_strndup(&mod->arena, "lang", 4u);
    if (it->as.extern_decl.extern_name == NULL) {
      free(add);
      return 1;
    }
    it->as.extern_decl.params = params;
    it->as.extern_decl.n_params = (size_t)arity;
    LangType *rt = NULL;
    if (sig->ret != LANG_TYPE_VOID) {
      rt = (LangType *)lang_arena_alloc(&mod->arena, sizeof(LangType));
      if (rt == NULL) {
        free(add);
        return 1;
      }
      memset(rt, 0, sizeof(*rt));
      rt->kind = sig->ret;
      rt->array_len = -1;
    }
    it->as.extern_decl.return_type = rt;
    add[n_add++] = it;
  }
  /* Struct constructors are lowered as dedicated IR ops, but sema resolves
   * calls by value name; synthesize a matching extern signature so checked
   * source can call `Pair(a, b)`. */
  size_t n_items_at_start = mod->n_items;
  for (size_t i = 0; i < n_items_at_start; i++) {
    const LangItem *st = mod->items[i];
    if (st == NULL || st->kind != LANG_ITEM_STRUCT || st->name == NULL ||
        st->n_generics != 0) {
      continue;
    }
    if (find_struct_for_ctor(mod, st->name) == NULL) {
      continue;
    }
    const char *ctor_name = make_ctor_name(mod, st->name);
    if (ctor_name == NULL) {
      free(add);
      return 1;
    }
    if (mod_has_item_name(mod, add, n_add, ctor_name, 0)) {
      continue;
    }
    if (n_add == cap_add) {
      free(add);
      return 1;
    }
    LangItem *it =
        (LangItem *)lang_arena_alloc(&mod->arena, sizeof(LangItem));
    if (it == NULL) {
      free(add);
      return 1;
    }
    memset(it, 0, sizeof(*it));
    it->kind = LANG_ITEM_EXTERN;
    it->name = ctor_name;
    it->span = st->name_span;
    size_t nf = st->as.struct_decl.n_fields;
    LangParam *params = NULL;
    if (nf > 0) {
      params = (LangParam *)lang_arena_alloc(
          &mod->arena, nf * sizeof(LangParam));
      if (params == NULL) {
        free(add);
        return 1;
      }
      memset(params, 0, nf * sizeof(LangParam));
      for (size_t fi = 0; fi < nf; fi++) {
        params[fi].name = st->as.struct_decl.fields[fi].name;
        params[fi].span = st->as.struct_decl.fields[fi].span;
        params[fi].type = st->as.struct_decl.fields[fi].type;
      }
    }
    it->as.extern_decl.extern_name =
        (const char *)lang_arena_strndup(&mod->arena, "lang", 4u);
    if (it->as.extern_decl.extern_name == NULL) {
      free(add);
      return 1;
    }
    it->as.extern_decl.params = params;
    it->as.extern_decl.n_params = nf;
    LangType *rt = (LangType *)lang_arena_alloc(&mod->arena, sizeof(LangType));
    if (rt == NULL) {
      free(add);
      return 1;
    }
    memset(rt, 0, sizeof(*rt));
    rt->kind = LANG_TYPE_NAMED;
    rt->span = st->name_span;
    const char **parts =
        (const char **)lang_arena_alloc(&mod->arena, sizeof(const char *));
    if (parts == NULL) {
      free(add);
      return 1;
    }
    parts[0] = st->name;
    rt->path.parts = parts;
    rt->path.count = 1;
    rt->path.span = st->name_span;
    rt->array_len = -1;
    it->as.extern_decl.return_type = rt;
    add[n_add++] = it;
  }
  /* Synthetic helpers for source-level string ordering comparisons rewritten
   * before sema (the frontend only permits relational ops on numerics). */
  static const char *const k_str_ops[4] = {
      LANG_STR_OP_PREFIX "lt", LANG_STR_OP_PREFIX "le",
      LANG_STR_OP_PREFIX "gt", LANG_STR_OP_PREFIX "ge"};
  for (size_t si = 0; si < 4u; si++) {
    const char *sname = k_str_ops[si];
    if (mod_has_item_name(mod, add, n_add, sname, 0)) {
      continue;
    }
    if (n_add == cap_add) {
      free(add);
      return 1;
    }
    LangItem *it =
        (LangItem *)lang_arena_alloc(&mod->arena, sizeof(LangItem));
    if (it == NULL) {
      free(add);
      return 1;
    }
    memset(it, 0, sizeof(*it));
    it->kind = LANG_ITEM_EXTERN;
    it->name = (const char *)lang_arena_strndup(&mod->arena, sname,
                                                strlen(sname));
    if (it->name == NULL) {
      free(add);
      return 1;
    }
    LangParam *params = (LangParam *)lang_arena_alloc(
        &mod->arena, 2u * sizeof(LangParam));
    if (params == NULL) {
      free(add);
      return 1;
    }
    memset(params, 0, 2u * sizeof(LangParam));
    for (int pi = 0; pi < 2; pi++) {
      LangType *pt =
          (LangType *)lang_arena_alloc(&mod->arena, sizeof(LangType));
      if (pt == NULL) {
        free(add);
        return 1;
      }
      memset(pt, 0, sizeof(*pt));
      pt->kind = LANG_TYPE_STR;
      pt->array_len = -1;
      char pname[16];
      (void)snprintf(pname, sizeof(pname), "a%d", pi);
      params[pi].name = (const char *)lang_arena_strndup(&mod->arena, pname,
                                                         strlen(pname));
      if (params[pi].name == NULL) {
        free(add);
        return 1;
      }
      params[pi].type = pt;
    }
    it->as.extern_decl.extern_name =
        (const char *)lang_arena_strndup(&mod->arena, "lang", 4u);
    if (it->as.extern_decl.extern_name == NULL) {
      free(add);
      return 1;
    }
    it->as.extern_decl.params = params;
    it->as.extern_decl.n_params = 2;
    LangType *rt = (LangType *)lang_arena_alloc(&mod->arena, sizeof(LangType));
    if (rt == NULL) {
      free(add);
      return 1;
    }
    memset(rt, 0, sizeof(*rt));
    rt->kind = LANG_TYPE_BOOL;
    rt->array_len = -1;
    it->as.extern_decl.return_type = rt;
    add[n_add++] = it;
  }
  if (n_add > 0) {
    LangItem **items = (LangItem **)lang_arena_alloc(
        &mod->arena, (mod->n_items + n_add) * sizeof(LangItem *));
    if (items == NULL) {
      free(add);
      return 1;
    }
    for (size_t i = 0; i < mod->n_items; i++) {
      items[i] = mod->items[i];
    }
    for (size_t i = 0; i < n_add; i++) {
      items[mod->n_items + i] = add[i];
    }
    mod->items = items;
    mod->n_items += n_add;
  }
  free(add);
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Module lifetime                                                        */
/* ---------------------------------------------------------------------- */

void lang_ir_module_set_source_path(LangIrModule *mod, const char *path) {
  if (mod == NULL) {
    return;
  }
  free(mod->source_path);
  mod->source_path = NULL;
  if (path != NULL && path[0] != '\0') {
    size_t n = strlen(path) + 1u;
    mod->source_path = (char *)malloc(n);
    if (mod->source_path != NULL) {
      memcpy(mod->source_path, path, n);
    }
  }
}

void lang_ir_module_free(LangIrModule *mod) {
  if (mod == NULL) {
    return;
  }
  free(mod->source_path);
  for (size_t i = LANG_IR_PRIM_COUNT; i < mod->n_types; i++) {
    LangIrType *t = &mod->types[i];
    free(t->name);
    for (uint32_t f = 0; f < t->n_fields; f++) {
      free(t->fields[f].name);
    }
    free(t->fields);
    free(t->field_offsets);
    free(t->native_fields);
    for (uint32_t v = 0; v < t->n_variants; v++) {
      free(t->variants[v].name);
      free(t->variants[v].payload_types);
      free(t->variants[v].payload_kinds);
    }
    free(t->variants);
    free(t->fn_params);
  }
  free(mod->types);
  for (size_t i = 0; i < mod->n_strings; i++) {
    free(mod->strings[i].data);
  }
  free(mod->strings);
  for (size_t i = 0; i < mod->n_globals; i++) {
    free(mod->globals[i].name);
  }
  free(mod->globals);
  for (size_t i = 0; i < mod->n_funcs; i++) {
    LangIrFunction *fn = &mod->funcs[i];
    free(fn->name);
    free(fn->param_types);
    for (size_t j = 0; j < fn->n_locals; j++) {
      free(fn->locals[j].name);
    }
    free(fn->locals);
    free(fn->instrs);
  }
  free(mod->funcs);
  free(mod);
}

/* ---------------------------------------------------------------------- */
/* Textual IR dump                                                        */
/* ---------------------------------------------------------------------- */

static const char *op_name(LangIrOp op) {
  switch (op) {
    case LIR_NOP:
      return "nop";
    case LIR_LABEL:
      return "label";
    case LIR_PUSH_I32:
      return "push.i32";
    case LIR_PUSH_I64:
      return "push.i64";
    case LIR_PUSH_U32:
      return "push.u32";
    case LIR_PUSH_U64:
      return "push.u64";
    case LIR_PUSH_BOOL:
      return "push.bool";
    case LIR_PUSH_F64:
      return "push.f64";
    case LIR_PUSH_STR:
      return "push.str";
    case LIR_FN_ADDR:
      return "fn.addr";
    case LIR_LOAD_LOCAL:
      return "load.local";
    case LIR_STORE_LOCAL:
      return "store.local";
    case LIR_LOAD_GLOBAL:
      return "load.global";
    case LIR_STORE_GLOBAL:
      return "store.global";
    case LIR_ARRAY_NEW:
      return "array.new";
    case LIR_ARRAY_GET:
      return "array.get";
    case LIR_ARRAY_SET:
      return "array.set";
    case LIR_STR_LEN:
      return "str.len";
    case LIR_STR_GET:
      return "str.get";
    case LIR_CAST:
      return "cast";
    case LIR_NEG:
      return "neg";
    case LIR_NOT:
      return "not";
    case LIR_BITNOT:
      return "bitnot";
    case LIR_ADD:
      return "add";
    case LIR_SUB:
      return "sub";
    case LIR_MUL:
      return "mul";
    case LIR_DIV:
      return "div";
    case LIR_MOD:
      return "mod";
    case LIR_BITAND:
      return "bitand";
    case LIR_BITOR:
      return "bitor";
    case LIR_BITXOR:
      return "bitxor";
    case LIR_SHL:
      return "shl";
    case LIR_SHR:
      return "shr";
    case LIR_EQ:
      return "eq";
    case LIR_NE:
      return "ne";
    case LIR_LT:
      return "lt";
    case LIR_LE:
      return "le";
    case LIR_GT:
      return "gt";
    case LIR_GE:
      return "ge";
    case LIR_DUP:
      return "dup";
    case LIR_POP:
      return "pop";
    case LIR_JMP:
      return "jmp";
    case LIR_JZ:
      return "jz";
    case LIR_JNZ:
      return "jnz";
    case LIR_CALL:
      return "call";
    case LIR_CALL_BUILTIN:
      return "call.builtin";
    case LIR_CALL_INDIRECT:
      return "call.indirect";
    case LIR_RET:
      return "ret";
    case LIR_STRUCT_NEW:
      return "struct.new";
    case LIR_STRUCT_GET:
      return "struct.get";
    case LIR_STRUCT_SET:
      return "struct.set";
    case LIR_ENUM_NEW:
      return "enum.new";
    case LIR_ENUM_TAG:
      return "enum.tag";
    case LIR_ENUM_PAYLOAD:
      return "enum.payload";
    case LIR_BOX_NEW:
      return "box.new";
    case LIR_BOX_GET:
      return "box.get";
    case LIR_BOX_SET:
      return "box.set";
    case LIR_BOX_FREE:
      return "box.free";
    case LIR_LADDR_LOCAL:
      return "laddr.local";
    case LIR_LADDR_GLOBAL:
      return "laddr.global";
    case LIR_LFIELD_ADDR:
      return "lfield.addr";
    case LIR_LARRAY_ADDR:
      return "larray.addr";
    case LIR_PTR_LOAD:
      return "ptr.load";
    case LIR_PTR_STORE:
      return "ptr.store";
    case LIR_VIEW_NEW:
      return "view.new";
    case LIR_VIEW_GET:
      return "view.get";
    case LIR_VIEW_SET:
      return "view.set";
    case LIR_VIEW_TARGET:
      return "view.target";
    case LIR_VIEW_INDEX_ADDR:
      return "view.index.addr";
    case LIR_VIEW_INDEX_GET:
      return "view.index.get";
    case LIR_VIEW_INDEX_SET:
      return "view.index.set";
    default:
      return "?";
  }
}

static void print_escaped_string(FILE *out, const unsigned char *data,
                                 size_t len) {
  fputc('"', out);
  for (size_t i = 0; i < len; i++) {
    unsigned char c = data[i];
    switch (c) {
      case '"':
        fputs("\\\"", out);
        break;
      case '\\':
        fputs("\\\\", out);
        break;
      case '\n':
        fputs("\\n", out);
        break;
      case '\r':
        fputs("\\r", out);
        break;
      case '\t':
        fputs("\\t", out);
        break;
      default:
        if (c >= 0x20u && c < 0x7fu) {
          fputc((int)c, out);
        } else {
          fprintf(out, "\\x%02x", (unsigned)c);
        }
        break;
    }
  }
  fputc('"', out);
}

int lang_ir_emit_text(const LangIrModule *mod, FILE *out) {
  if (mod == NULL || out == NULL) {
    return -1;
  }
  fputs("ir v1\n", out);
  fputs("types:\n", out);
  for (size_t i = 0; i < mod->n_types; i++) {
    char tb[96];
    lang_ir_type_format(mod, (uint32_t)i, tb, sizeof(tb));
    fprintf(out, "  %%%zu = %s\n", i, tb);
  }
  fputs("strings:\n", out);
  for (size_t i = 0; i < mod->n_strings; i++) {
    fprintf(out, "  $%zu len=%zu ", i, mod->strings[i].len);
    print_escaped_string(out, mod->strings[i].data, mod->strings[i].len);
    fputc('\n', out);
  }
  fputs("globals:\n", out);
  for (size_t i = 0; i < mod->n_globals; i++) {
    char tb[96];
    lang_ir_type_format(mod, mod->globals[i].type, tb, sizeof(tb));
    fprintf(out, "  @%zu %s: %s\n", i, mod->globals[i].name, tb);
  }
  if (mod->has_init) {
    fprintf(out, "init: fn %u\n", (unsigned)mod->init_func);
  } else {
    fputs("init: none\n", out);
  }
  fputs("functions:\n", out);
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    char rb[96];
    lang_ir_type_format(mod, fn->ret_type, rb, sizeof(rb));
    fprintf(out, "  fn %%%zu %s(%zu)", fi, fn->name, fn->n_params);
    if (fn->is_extern) {
      fputs(" extern", out);
    }
    fprintf(out, " -> %s:\n", rb);
    for (size_t pi = 0; pi < fn->n_params; pi++) {
      char pb[96];
      lang_ir_type_format(mod, fn->param_types[pi], pb, sizeof(pb));
      fprintf(out, "    param %%%zu : %s\n", pi, pb);
    }
    for (size_t li = 0; li < fn->n_locals; li++) {
      char lb[96];
      lang_ir_type_format(mod, fn->locals[li].type, lb, sizeof(lb));
      fprintf(out, "    local %%%zu %s : %s\n", li, fn->locals[li].name, lb);
    }
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      const LangIrInstr *in = &fn->instrs[ii];
      char tb[96];
      if (in->type != LANG_IR_NO_INDEX && in->type < mod->n_types) {
        lang_ir_type_format(mod, in->type, tb, sizeof(tb));
      } else {
        snprintf(tb, sizeof(tb), "-");
      }
      fprintf(out, "    %4zu: %-12s %s", ii, op_name(in->op), tb);
      switch (in->op) {
        case LIR_LABEL:
        case LIR_JMP:
        case LIR_JZ:
        case LIR_JNZ:
          fprintf(out, " L%u", (unsigned)in->a);
          break;
        case LIR_PUSH_I32:
        case LIR_PUSH_I64:
          fprintf(out, " %lld", (long long)in->i64);
          break;
        case LIR_PUSH_U32:
        case LIR_PUSH_U64:
        case LIR_PUSH_BOOL:
          fprintf(out, " %llu", (unsigned long long)in->u64);
          break;
        case LIR_PUSH_F64:
          fprintf(out, " %a", in->f64);
          break;
        case LIR_PUSH_STR:
          fprintf(out, " $%u", (unsigned)in->a);
          break;
        case LIR_FN_ADDR:
          fprintf(out, " @%u", (unsigned)in->a);
          break;
        case LIR_LOAD_LOCAL:
        case LIR_STORE_LOCAL:
          fprintf(out, " %%%u", (unsigned)in->a);
          break;
        case LIR_LOAD_GLOBAL:
        case LIR_STORE_GLOBAL:
          fprintf(out, " @%u", (unsigned)in->a);
          break;
        case LIR_ARRAY_NEW:
          fprintf(out, " count=%u", (unsigned)in->a);
          break;
        case LIR_CALL:
          fprintf(out, " %%%u argc=%u", (unsigned)in->a,
                  (unsigned)in->b);
          break;
        case LIR_CALL_BUILTIN: {
          const char *bn = lang_ir_builtin_name(in->a);
          fprintf(out, " %s argc=%u", bn != NULL ? bn : "?", (unsigned)in->b);
          break;
        }
        case LIR_CALL_INDIRECT:
          fprintf(out, " fn=%%%u argc=%u", (unsigned)in->a,
                  (unsigned)in->b);
          break;
        case LIR_STRUCT_NEW:
          fprintf(out, " count=%u", (unsigned)in->a);
          break;
        case LIR_STRUCT_GET:
        case LIR_STRUCT_SET:
          fprintf(out, " field=%u", (unsigned)in->a);
          break;
        case LIR_ENUM_NEW:
          fprintf(out, " variant=%u payload=%u", (unsigned)in->a,
                  (unsigned)in->b);
          break;
        case LIR_ENUM_PAYLOAD:
          fprintf(out, " variant=%u payload=%u", (unsigned)in->a,
                  (unsigned)in->b);
          break;
        case LIR_LADDR_LOCAL:
        case LIR_LADDR_GLOBAL:
        case LIR_LFIELD_ADDR:
          fprintf(out, " %u", (unsigned)in->a);
          break;
        case LIR_VIEW_NEW:
          fprintf(out, " len=%u mut=%u", (unsigned)in->a,
                  (unsigned)in->b);
          break;
        default:
          break;
      }
      if (in->line != 0u) {
        fprintf(out, " ; line %u", (unsigned)in->line);
      }
      fputc('\n', out);
    }
  }
  return ferror(out) ? -1 : 0;
}

static void json_put_nullable_string(FILE *out, const char *s) {
  if (s == NULL) {
    fputs("null", out);
  } else {
    json_put_string(out, s);
  }
}

int lang_ir_emit_json(const LangIrModule *mod, FILE *out) {
  if (mod == NULL || out == NULL ||
      (mod->n_types > 0u && mod->types == NULL) ||
      (mod->n_strings > 0u && mod->strings == NULL) ||
      (mod->n_globals > 0u && mod->globals == NULL) ||
      (mod->n_funcs > 0u && mod->funcs == NULL)) {
    return -1;
  }
  fputs("{\"schema\":\"lore-ir\",\"version\":1,\"has_init\":", out);
  fputs(mod->has_init ? "true" : "false", out);
  fprintf(out, ",\"init_func\":%u,\"source_path\":",
          (unsigned)mod->init_func);
  json_put_nullable_string(out, mod->source_path);
  fputs(",\"types\":[", out);
  for (size_t i = 0u; i < mod->n_types; i++) {
    const LangIrType *t = &mod->types[i];
    if (i != 0u) fputc(',', out);
    fprintf(out,
            "{\"kind\":%u,\"elem\":%u,\"len\":%" PRId64
            ",\"name\":",
            (unsigned)t->kind, (unsigned)t->elem, t->len);
    json_put_nullable_string(out, t->name);
    fputs(",\"fields\":[", out);
    if (t->n_fields > 0u && t->fields == NULL) return -1;
    for (uint32_t j = 0u; j < t->n_fields; j++) {
      if (j != 0u) fputc(',', out);
      fputs("{\"name\":", out);
      json_put_nullable_string(out, t->fields[j].name);
      fprintf(out, ",\"type\":%u", (unsigned)t->fields[j].type);
      if (t->fields[j].compact_width != 0u) {
        fprintf(out, ",\"compact_width\":%u",
                (unsigned)t->fields[j].compact_width);
      }
      fputc('}', out);
    }
    fputs("],\"variants\":[", out);
    if (t->n_variants > 0u && t->variants == NULL) return -1;
    for (uint32_t j = 0u; j < t->n_variants; j++) {
      const LangIrVariant *v = &t->variants[j];
      if (j != 0u) fputc(',', out);
      fputs("{\"name\":", out);
      json_put_nullable_string(out, v->name);
      fputs(",\"payload_types\":[", out);
      if (v->n_payload > 0u && v->payload_types == NULL) return -1;
      for (uint32_t k = 0u; k < v->n_payload; k++) {
        if (k != 0u) fputc(',', out);
        fprintf(out, "%u", (unsigned)v->payload_types[k]);
      }
      fputs("]}", out);
    }
    fprintf(out,
            "],\"enum_packing\":%u,\"enum_payload_bits\":%u",
            (unsigned)t->enum_packing, (unsigned)t->enum_payload_bits);
    if (t->enum_packing == LANG_IR_ENUM_PACK_NICHE64) {
      fprintf(out,
              ",\"enum_niche_nullary\":%u,\"enum_niche_payload\":%u",
              (unsigned)t->niche_nullary_variant,
              (unsigned)t->niche_payload_variant);
    }
    if (t->compact_elem_width != 0u) {
      fprintf(out, ",\"compact_elem_width\":%u",
              (unsigned)t->compact_elem_width);
    }
    fprintf(out,
            ",\"layout_valid\":%u,\"layout_size\":%" PRIu64
            ",\"layout_align\":%" PRIu64 ",\"layout_stride\":%" PRIu64
            ",\"field_offsets\":[",
            (unsigned)t->layout_valid, t->layout_size, t->layout_align,
            t->layout_stride);
    if (t->layout_valid != 0u && t->n_fields > 0u &&
        t->field_offsets == NULL) {
      return -1;
    }
    for (uint32_t j = 0u; j < t->n_fields && t->layout_valid != 0u; j++) {
      if (j != 0u) fputc(',', out);
      fprintf(out, "%" PRIu64, t->field_offsets[j]);
    }
    fprintf(out, "],\"native_valid\":%u,\"native_elem_width\":%u,"
                 "\"native_words\":%" PRIu64 ",\"native_fields\":[",
            (unsigned)t->native_valid, (unsigned)t->native_elem_width,
            t->native_words);
    if (t->native_valid != 0u && t->n_fields > 0u &&
        t->native_fields == NULL) {
      return -1;
    }
    for (uint32_t j = 0u; j < t->n_fields && t->native_valid != 0u; j++) {
      const LangIrNativeSlot *slot = &t->native_fields[j];
      if (j != 0u) fputc(',', out);
      fprintf(out,
              "{\"offset\":%" PRIu64 ",\"width\":%u,\"shift\":%u,"
              "\"is_signed\":%u}",
              slot->offset, (unsigned)slot->width, (unsigned)slot->shift,
              (unsigned)slot->is_signed);
    }
    fputs("],\"fn_params\":[", out);
    if (t->n_fn_params > 0u && t->fn_params == NULL) return -1;
    for (uint32_t j = 0u; j < t->n_fn_params; j++) {
      if (j != 0u) fputc(',', out);
      fprintf(out, "%u", (unsigned)t->fn_params[j]);
    }
    fprintf(out, "],\"fn_ret\":%u}", (unsigned)t->fn_ret);
  }
  fputs("],\"strings\":[", out);
  for (size_t i = 0u; i < mod->n_strings; i++) {
    const LangIrString *s = &mod->strings[i];
    if (s->len > 0u && s->data == NULL) return -1;
    if (i != 0u) fputc(',', out);
    fprintf(out, "{\"len\":%zu,\"hex\":\"", s->len);
    for (size_t j = 0u; j < s->len; j++) {
      fprintf(out, "%02x", (unsigned)s->data[j]);
    }
    fputs("\"}", out);
  }
  fputs("],\"globals\":[", out);
  for (size_t i = 0u; i < mod->n_globals; i++) {
    if (i != 0u) fputc(',', out);
    fputs("{\"name\":", out);
    json_put_nullable_string(out, mod->globals[i].name);
    fprintf(out, ",\"type\":%u}", (unsigned)mod->globals[i].type);
  }
  fputs("],\"functions\":[", out);
  for (size_t i = 0u; i < mod->n_funcs; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if ((fn->n_params > 0u && fn->param_types == NULL) ||
        (fn->n_locals > 0u && fn->locals == NULL) ||
        (fn->n_instrs > 0u && fn->instrs == NULL)) {
      return -1;
    }
    if (i != 0u) fputc(',', out);
    fputs("{\"name\":", out);
    json_put_nullable_string(out, fn->name);
    fprintf(out, ",\"is_extern\":%s,\"ret_type\":%u,\"decl_line\":%u,"
                 "\"n_labels\":%u,\"params\":[",
            fn->is_extern ? "true" : "false", (unsigned)fn->ret_type,
            (unsigned)fn->decl_line, (unsigned)fn->n_labels);
    for (size_t j = 0u; j < fn->n_params; j++) {
      if (j != 0u) fputc(',', out);
      fprintf(out, "%u", (unsigned)fn->param_types[j]);
    }
    fputs("],\"locals\":[", out);
    for (size_t j = 0u; j < fn->n_locals; j++) {
      if (j != 0u) fputc(',', out);
      fputs("{\"name\":", out);
      json_put_nullable_string(out, fn->locals[j].name);
      fprintf(out, ",\"type\":%u}", (unsigned)fn->locals[j].type);
    }
    fputs("],\"instrs\":[", out);
    for (size_t j = 0u; j < fn->n_instrs; j++) {
      const LangIrInstr *in = &fn->instrs[j];
      uint64_t f64_bits = 0u;
      if (in->op == LIR_PUSH_F64) {
        memcpy(&f64_bits, &in->f64, sizeof(f64_bits));
      }
      if (j != 0u) fputc(',', out);
      fprintf(out,
              "{\"op\":%u,\"type\":%u,\"a\":%u,\"b\":%u,"
              "\"i64\":%" PRId64 ",\"u64\":%" PRIu64
              ",\"f64_bits\":%" PRIu64 ",\"line\":%u,\"col\":%u}",
              (unsigned)in->op, (unsigned)in->type, (unsigned)in->a,
              (unsigned)in->b, in->i64, in->u64, f64_bits,
              (unsigned)in->line, (unsigned)in->col);
    }
    fputs("]}", out);
  }
  fputs("]}\n", out);
  return ferror(out) ? -1 : 0;
}

/* ---------------------------------------------------------------------- */
/* Lowering                                                               */
/* ---------------------------------------------------------------------- */

typedef struct LocalEntry {
  const char *name;
  uint32_t slot;
} LocalEntry;

typedef struct LoopCtx {
  uint32_t break_label;
  uint32_t continue_label;
  const char *label;
  size_t scope_depth; /* lexical block depth enclosing the loop */
} LoopCtx;

typedef struct DeferEntry {
  const LangStmt *st;
  size_t scope_depth;
} DeferEntry;

#define LIR_MAX_DROP_DIMS 8u
#define LIR_MAX_DROP_FLAG_BITS 65536u

typedef struct DropFlagState {
  uint32_t type;
  uint32_t flag; /* hidden local: bool scalar or [u64] chunk mask */
  uint32_t flag_type;
  int is_mask;
  uint32_t n_dims;
  uint32_t dims[LIR_MAX_DROP_DIMS];
  uint32_t flat_len;
  uint32_t chunks;
  uint32_t field; /* parent struct field index; UINT32_MAX for root/elem */
  struct DropFlagState *children;
  size_t n_children;
  struct DropFlagState *elem; /* array element state */
} DropFlagState;

typedef struct DropEntry {
  uint32_t slot;
  uint32_t type;
  uint32_t flag; /* hidden bool local: 1 when the value is live */
  uint32_t guard_kind; /* 0 normal drop, 1 MutexGuard, 2 RwLockGuard */
  LangSpan span;
  size_t scope_depth;
  DropFlagState *state;
} DropEntry;

typedef struct Lower {
  const LangModule *mod;
  const char *src;
  size_t src_len;
  LangIrModule *irm;
  LangIrIssueList *issues;
  const char *resolving[64];
  size_t n_resolving;
} Lower;

typedef struct ScopeSite {
  const LangExpr *expr;
  int kind; /* 0 = spawn task, 1 = timer */
  uint32_t slot;
  uint32_t scratch;
} ScopeSite;

typedef struct ScopeCtx {
  ScopeSite *sites;
  size_t n_sites;
  size_t cap_sites;
  size_t depth;
} ScopeCtx;

typedef struct FnLower {
  Lower *L;
  LangIrFunction *fn;
  uint32_t fidx;
  ScopeCtx scopes[64];
  size_t n_scopes;
  LocalEntry *entries;
  size_t n_entries;
  size_t cap_entries;
  LoopCtx loops[64];
  size_t n_loops;
  DeferEntry *defers;
  size_t n_defers;
  size_t cap_defers;
  DropEntry *drops;
  size_t n_drops;
  size_t cap_drops;
  const LangItem *drop_stack[64];
  size_t n_drop_stack;
  size_t scope_depth;
  int in_defer;
  int skip_locals;
  int const_depth;
  int failed;
  const LangItem *contract_item; /* function whose contracts are active */
  uint32_t result_slot;        /* hidden local slot for `result` in ensures */
  int has_result_slot;
  uint32_t view_token_slot;    /* hidden i64 owner-liveness token for views */
  int has_view_token;
  uint32_t drop_tmp_slot;      /* hidden u64 scratch for drop flag updates */
  int has_drop_tmp;
  uint32_t drop_flat_slot;     /* hidden u64 scratch for flattened flag bit */
  int has_drop_flat;
} FnLower;

#define MAX_IR_DEPTH 256

static void fn_issue(FnLower *F, size_t instr, const char *code,
                     const char *fmt, ...) {
  char buf[200];
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  (void)lang_ir_issue_add(F->L->issues, code, F->fn->name, instr, "%s", buf);
  F->failed = 1;
}

static void mod_issue(Lower *L, const char *code, const char *fmt, ...) {
  char buf[200];
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  (void)lang_ir_issue_add(L->issues, code, NULL, SIZE_MAX, "%s", buf);
}

/* Append an instruction. Returns instruction index or SIZE_MAX on OOM. */
static size_t fn_emit(FnLower *F, LangIrOp op, uint32_t type, LangSpan span) {
  LangIrFunction *fn = F->fn;
  if (fn->n_instrs == SIZE_MAX / sizeof(LangIrInstr)) {
    fn_issue(F, SIZE_MAX, "E0000", "instruction count overflow");
    return SIZE_MAX;
  }
  size_t ni = fn->n_instrs + 1u;
  LangIrInstr *grown =
      (LangIrInstr *)realloc(fn->instrs, ni * sizeof(LangIrInstr));
  if (grown == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "out of memory lowering function");
    return SIZE_MAX;
  }
  fn->instrs = grown;
  size_t idx = fn->n_instrs;
  LangIrInstr *in = &fn->instrs[idx];
  memset(in, 0, sizeof(*in));
  in->op = op;
  in->type = type;
  in->a = LANG_IR_NO_INDEX;
  in->b = 0;
  in->line = span.line;
  in->col = span.column;
  fn->n_instrs = ni;
  return idx;
}

static uint32_t fn_new_label(FnLower *F) {
  return F->fn->n_labels++;
}

static int fn_add_local(FnLower *F, const char *name, uint32_t type,
                        uint32_t *out_slot) {
  LangIrFunction *fn = F->fn;
  char *nm = ir_strdup(name);
  if (nm == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "out of memory adding local");
    return 1;
  }
  LangIrLocal *grown = (LangIrLocal *)realloc(
      fn->locals, (fn->n_locals + 1u) * sizeof(LangIrLocal));
  if (grown == NULL) {
    free(nm);
    fn_issue(F, SIZE_MAX, "E0000", "out of memory adding local");
    return 1;
  }
  fn->locals = grown;
  uint32_t slot = (uint32_t)fn->n_locals;
  fn->locals[fn->n_locals].name = nm;
  fn->locals[fn->n_locals].type = type;
  fn->n_locals++;
  if (out_slot != NULL) {
    *out_slot = slot;
  }
  return 0;
}

static int fn_push_entry(FnLower *F, const char *name, uint32_t slot) {
  if (F->n_entries == F->cap_entries) {
    size_t nc = F->cap_entries == 0 ? 16u : F->cap_entries * 2u;
    LocalEntry *grown = (LocalEntry *)realloc(
        F->entries, nc * sizeof(LocalEntry));
    if (grown == NULL) {
      fn_issue(F, SIZE_MAX, "E0000", "out of memory tracking locals");
      return 1;
    }
    F->entries = grown;
    F->cap_entries = nc;
  }
  F->entries[F->n_entries].name = name;
  F->entries[F->n_entries].slot = slot;
  F->n_entries++;
  return 0;
}

static int fn_find_local(FnLower *F, const char *name, uint32_t *out_slot) {
  if (F->skip_locals > 0) {
    return 0;
  }
  for (size_t i = F->n_entries; i > 0; i--) {
    if (strcmp(F->entries[i - 1u].name, name) == 0) {
      *out_slot = F->entries[i - 1u].slot;
      return 1;
    }
  }
  return 0;
}

static int fn_find_global(Lower *L, const char *name, uint32_t *out_idx) {
  for (size_t i = 0; i < L->irm->n_globals; i++) {
    if (strcmp(L->irm->globals[i].name, name) == 0) {
      *out_idx = (uint32_t)i;
      return 1;
    }
  }
  return 0;
}

static const LangItem *mod_find_item(const LangModule *mod, LangItemKind kind,
                                     const char *name) {
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it != NULL && it->kind == kind && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static int enum_variant_index(const LangItem *en, const char *name) {
  if (en == NULL || en->kind != LANG_ITEM_ENUM || name == NULL) {
    return -1;
  }
  for (size_t i = 0; i < en->as.enum_decl.n_variants; i++) {
    const char *vn = en->as.enum_decl.variants[i].name;
    if (vn != NULL && strcmp(vn, name) == 0) {
      return (int)i;
    }
  }
  return -1;
}

/* Classify an IR enum type by its canonical Result/Option variant names. */
static LangTryEnumKind lir_try_shape(const LangIrType *t, LangTryShape *out) {
  if (out != NULL) {
    out->kind = LANG_TRY_ENUM_NONE;
    out->ok_variant = -1;
    out->err_variant = -1;
  }
  if (t == NULL || t->kind != LIR_T_ENUM || t->n_variants != 2) {
    return LANG_TRY_ENUM_NONE;
  }
  int some = -1;
  int none = -1;
  int ok = -1;
  int err = -1;
  for (uint32_t i = 0; i < t->n_variants; i++) {
    const char *nm = t->variants[i].name;
    if (nm == NULL) {
      return LANG_TRY_ENUM_NONE;
    }
    uint32_t np = t->variants[i].n_payload;
    if (strcmp(nm, "Some") == 0 && np == 1) {
      some = (int)i;
    } else if (strcmp(nm, "None") == 0 && np == 0) {
      none = (int)i;
    } else if (strcmp(nm, "Ok") == 0 && np == 1) {
      ok = (int)i;
    } else if (strcmp(nm, "Err") == 0 && np == 1) {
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

static int find_func_index(Lower *L, const char *name, uint32_t *out) {
  for (size_t i = 0; i < L->irm->n_funcs; i++) {
    if (!L->irm->funcs[i].is_extern &&
        strcmp(L->irm->funcs[i].name, name) == 0) {
      *out = (uint32_t)i;
      return 1;
    }
  }
  for (size_t i = 0; i < L->irm->n_funcs; i++) {
    if (strcmp(L->irm->funcs[i].name, name) == 0) {
      *out = (uint32_t)i;
      return 1;
    }
  }
  return 0;
}

static const char *lang_path_last(const LangNamePath *p) {
  if (p == NULL || p->count == 0 || p->parts == NULL) {
    return "";
  }
  return p->parts[p->count - 1u] != NULL ? p->parts[p->count - 1u] : "";
}

/* Structural LangType equality for concrete (non-generic) conversion impl
 * matching in the IR layer. */
static int ir_lang_type_equal(const LangType *a, const LangType *b) {
  if (a == NULL || b == NULL) {
    return a == b;
  }
  if (a->is_view != b->is_view || a->view_mut != b->view_mut) {
    return 0;
  }
  if (a->kind != b->kind) {
    return 0;
  }
  if (a->kind == LANG_TYPE_NAMED) {
    if (lang_tuple_type_arity(a) > 0 || lang_tuple_type_arity(b) > 0) {
      LangType **ae = NULL;
      LangType **be = NULL;
      size_t an = 0;
      size_t bn = 0;
      if (!lang_tuple_type_elements(a, &ae, &an) ||
          !lang_tuple_type_elements(b, &be, &bn) || an != bn) {
        return 0;
      }
      for (size_t i = 0; i < an; i++) {
        if (!ir_lang_type_equal(ae[i], be[i])) {
          return 0;
        }
      }
      return 1;
    }
    return strcmp(lang_path_last(&a->path), lang_path_last(&b->path)) == 0 &&
           a->n_generic_args == b->n_generic_args;
  }
  if (a->kind == LANG_TYPE_ARRAY) {
    return a->array_len == b->array_len &&
           ir_lang_type_equal(a->elem, b->elem);
  }
  if (a->kind == LANG_TYPE_FN) {
    if (a->n_param_types != b->n_param_types) {
      return 0;
    }
    for (size_t i = 0; i < a->n_param_types; i++) {
      if (!ir_lang_type_equal(a->param_types[i], b->param_types[i])) {
        return 0;
      }
    }
    return ir_lang_type_equal(a->return_type, b->return_type);
  }
  return 1;
}

static const LangItem *ir_find_module_fn(const LangModule *mod,
                                         const char *name) {
  if (mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_FN && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

/* Find a declared `impl From for Dst { fn from(x: Src) -> Dst { ... } }` and
 * return its lowered function index. Returns 1 when found. */
static int find_from_conversion(Lower *L, const LangType *src,
                                const LangType *dst, uint32_t *out_fidx) {
  if (L == NULL || L->mod == NULL || src == NULL || dst == NULL) {
    return 0;
  }
  for (size_t i = 0; i < L->mod->n_items; i++) {
    const LangItem *it = L->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") != 0 || it->n_generics > 0) {
      continue;
    }
    if (!ir_lang_type_equal(it->as.methods.for_type, dst)) {
      continue;
    }
    for (size_t j = 0; j < it->as.methods.n_methods; j++) {
      const LangItem *m = it->as.methods.methods[j];
      if (m == NULL || m->kind != LANG_ITEM_FN || m->name == NULL ||
          strcmp(m->name, "from") != 0 || m->as.fn.n_params != 1 ||
          m->as.fn.body == NULL) {
        continue;
      }
      if (!ir_lang_type_equal(m->as.fn.params[0].type, src) ||
          !ir_lang_type_equal(m->as.fn.return_type, dst)) {
        continue;
      }
      char nm[64];
      impl_method_ir_name(i, j, nm, sizeof(nm));
      uint32_t fidx = 0;
      if (find_func_index(L, nm, &fidx)) {
        if (out_fidx != NULL) {
          *out_fidx = fidx;
        }
        return 1;
      }
    }
  }
  return 0;
}

/* Resolve a statically dispatched method call on receiver type `recv` to the
 * hidden implementation function. Returns 1 when found, 0 when absent, -1
 * when multiple traits provide an ambiguous method. */
static int find_impl_method_ir(Lower *L, const LangType *recv,
                               const char *mname, uint32_t *out_fidx,
                               const LangItem **out_method) {
  if (L == NULL || L->mod == NULL || recv == NULL || mname == NULL) {
    return 0;
  }
  const LangItem *found = NULL;
  size_t found_i = 0;
  size_t found_j = 0;
  int count = 0;
  for (size_t i = 0; i < L->mod->n_items; i++) {
    const LangItem *it = L->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") == 0 || it->n_generics > 0) {
      continue;
    }
    if (!ir_lang_type_equal(it->as.methods.for_type, recv)) {
      continue;
    }
    for (size_t j = 0; j < it->as.methods.n_methods; j++) {
      const LangItem *m = it->as.methods.methods[j];
      if (m == NULL || m->kind != LANG_ITEM_FN || m->name == NULL ||
          strcmp(m->name, mname) != 0 || m->as.fn.n_params == 0 ||
          m->as.fn.params == NULL || m->as.fn.params[0].name == NULL ||
          strcmp(m->as.fn.params[0].name, "self") != 0) {
        continue;
      }
      found = m;
      found_i = i;
      found_j = j;
      count++;
    }
  }
  if (count == 0 || found == NULL) {
    return 0;
  }
  if (count > 1) {
    return -1;
  }
  char nm[64];
  impl_method_ir_name(found_i, found_j, nm, sizeof(nm));
  if (!find_func_index(L, nm, out_fidx)) {
    return 0;
  }
  if (out_method != NULL) {
    *out_method = found;
  }
  return 1;
}

/* Resolve a concrete static method path `Type::method` to the hidden impl
 * function index. The function value type includes the receiver as its first
 * parameter, so no closure or receiver binding is required. */
static int find_method_path_ir(Lower *L, const char *tname, const char *mname,
                               uint32_t *out_fidx, const LangItem **out_method) {
  if (L == NULL || L->mod == NULL || tname == NULL || mname == NULL) {
    return 0;
  }
  const LangItem *found = NULL;
  size_t found_i = 0;
  size_t found_j = 0;
  int count = 0;
  for (size_t i = 0; i < L->mod->n_items; i++) {
    const LangItem *it = L->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") == 0 || it->n_generics > 0 ||
        it->as.methods.for_type == NULL) {
      continue;
    }
    const LangType *ft = it->as.methods.for_type;
    if (ft->kind != LANG_TYPE_NAMED || ft->path.count == 0 ||
        ft->path.parts == NULL || ft->path.parts[ft->path.count - 1u] == NULL ||
        strcmp(ft->path.parts[ft->path.count - 1u], tname) != 0) {
      continue;
    }
    for (size_t j = 0; j < it->as.methods.n_methods; j++) {
      const LangItem *m = it->as.methods.methods[j];
      if (m == NULL || m->kind != LANG_ITEM_FN || m->name == NULL ||
          strcmp(m->name, mname) != 0 || m->n_generics > 0 ||
          m->as.fn.n_params == 0 || m->as.fn.params == NULL ||
          m->as.fn.params[0].name == NULL ||
          strcmp(m->as.fn.params[0].name, "self") != 0) {
        continue;
      }
      found = m;
      found_i = i;
      found_j = j;
      count++;
    }
  }
  if (count != 1 || found == NULL) {
    return count > 1 ? -1 : 0;
  }
  char nm[64];
  impl_method_ir_name(found_i, found_j, nm, sizeof(nm));
  if (!find_func_index(L, nm, out_fidx)) {
    return 0;
  }
  if (out_method != NULL) {
    *out_method = found;
  }
  return 1;
}

static const LangType *enum_error_payload_type(const LangModule *mod,
                                               const LangType *t) {
  if (mod == NULL || t == NULL || t->kind != LANG_TYPE_NAMED ||
      t->path.count == 0) {
    return NULL;
  }
  const char *name = lang_path_last(&t->path);
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_ENUM || it->name == NULL ||
        strcmp(it->name, name) != 0) {
      continue;
    }
    LangTryShape sh;
    if (lang_enum_try_shape(it, &sh) != LANG_TRY_ENUM_RESULT) {
      return NULL;
    }
    return it->as.enum_decl.variants[(size_t)sh.err_variant].payload[0];
  }
  return NULL;
}

static uint8_t ir_payload_kind_byte(const LangType *t) {
  if (t == NULL) {
    return 0u;
  }
  uint8_t bits = (uint8_t)t->kind;
  if (t->is_view && !t->is_ptr) {
    bits |= LANG_IR_SRC_NONNULL_HANDLE;
  } else if (t->kind == LANG_TYPE_FN) {
    bits |= LANG_IR_SRC_NONNULL_HANDLE;
  } else if (t->kind == LANG_TYPE_NAMED && lang_type_is_box(t, NULL)) {
    bits |= LANG_IR_SRC_NONNULL_HANDLE;
  }
  return bits;
}

static int lower_type(Lower *L, const LangType *t, uint32_t *out) {
  if (t == NULL) {
    mod_issue(L, "E0200", "missing type");
    return 1;
  }
  if (t->is_view) {
    /* Borrowed views/slices are opaque non-null runtime handles. */
    *out = LIR_T_I64;
    return 0;
  }
  if (t->is_ptr) {
    /* Raw nullable pointers are plain 64-bit addresses (0 is null). */
    *out = LIR_T_I64;
    return 0;
  }
  switch (t->kind) {
    case LANG_TYPE_VOID:
      *out = LIR_T_VOID;
      return 0;
    case LANG_TYPE_BOOL:
      *out = LIR_T_BOOL;
      return 0;
    case LANG_TYPE_I32:
      *out = LIR_T_I32;
      return 0;
    case LANG_TYPE_I64:
    case LANG_TYPE_ISIZE:
      *out = LIR_T_I64;
      return 0;
    case LANG_TYPE_U32:
      *out = LIR_T_U32;
      return 0;
    case LANG_TYPE_U64:
    case LANG_TYPE_USIZE:
      *out = LIR_T_U64;
      return 0;
    case LANG_TYPE_F64:
      *out = LIR_T_F64;
      return 0;
    case LANG_TYPE_STR:
      *out = LIR_T_STR;
      return 0;
    case LANG_TYPE_I8:
    case LANG_TYPE_I16:
      /* Narrow signed integers have no distinct IR primitive; represent them
       * as i32 (values are range-checked by the frontend/original source). */
      *out = LIR_T_I32;
      return 0;
    case LANG_TYPE_U8:
    case LANG_TYPE_U16:
      *out = LIR_T_U32;
      return 0;
    case LANG_TYPE_F32:
      *out = LIR_T_F64;
      return 0;
    case LANG_TYPE_NAMED: {
      if (lang_type_is_box(t, NULL)) {
        /* Box[T] handles are opaque 64-bit non-null heap pointers. */
        *out = LIR_T_I64;
        return 0;
      }
      if (lang_type_is_timer(t)) {
        /* Timer handles are opaque 64-bit runtime tokens. */
        *out = LIR_T_I64;
        return 0;
      }
      LangBuiltinGeneric bg = LANG_BG_NONE;
      if (lang_type_is_builtin_generic(t, &bg)) {
        /* Built-in concurrency handles are opaque 64-bit tokens. */
        *out = LIR_T_I64;
        return 0;
      }
      if (t->path.count != 1 || t->path.parts == NULL ||
          t->path.parts[0] == NULL) {
        mod_issue(L, "E0200",
                  "qualified named types are not supported by the native backend");
        return 1;
      }
      if (t->n_generic_args != 0) {
        mod_issue(L, "E0200",
                  "generic named type '%s' is not supported by the native "
                  "backend", t->path.parts[0]);
        return 1;
      }
      const char *name = t->path.parts[0];
      const LangItem *decl = NULL;
      for (size_t i = 0; i < L->mod->n_items; i++) {
        const LangItem *it = L->mod->items[i];
        if (it == NULL || it->name == NULL || strcmp(it->name, name) != 0) {
          continue;
        }
        if (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM) {
          decl = it;
          break;
        }
      }
      if (decl == NULL) {
        mod_issue(L, "E0200",
                  "type '%s' is not supported by the native backend", name);
        return 1;
      }
      if (decl->n_generics != 0) {
        mod_issue(L, "E0200",
                  "generic type '%s' is not supported by the native backend",
                  name);
        return 1;
      }
      LangIrTypeKind want_kind =
          decl->kind == LANG_ITEM_STRUCT ? LIR_T_STRUCT : LIR_T_ENUM;
      for (size_t i = LANG_IR_PRIM_COUNT; i < L->irm->n_types; i++) {
        LangIrType *et = &L->irm->types[i];
        if (et->kind == want_kind && et->name != NULL &&
            strcmp(et->name, name) == 0) {
          *out = (uint32_t)i;
          return 0;
        }
      }
      for (size_t i = 0; i < L->n_resolving; i++) {
        if (strcmp(L->resolving[i], name) == 0) {
          mod_issue(L, "E0200",
                    "recursive aggregate type '%s' is not supported by the "
                    "native backend",
                    name);
          return 1;
        }
      }
      if (L->n_resolving >= sizeof(L->resolving) / sizeof(L->resolving[0])) {
        mod_issue(L, "E0200", "type nesting too deep");
        return 1;
      }
      L->resolving[L->n_resolving++] = name;
      if (want_kind == LIR_T_STRUCT) {
        size_t nf = decl->as.struct_decl.n_fields;
        LangIrField *fields = NULL;
        if (nf > 0) {
          fields = (LangIrField *)calloc(nf, sizeof(LangIrField));
          if (fields == NULL) {
            L->n_resolving--;
            mod_issue(L, "E0000", "out of memory adding struct type");
            return 1;
          }
        }
        for (size_t fi = 0; fi < nf; fi++) {
          uint32_t ft = 0;
          if (lower_type(L, decl->as.struct_decl.fields[fi].type, &ft) != 0) {
            for (size_t k = 0; k < fi; k++) {
              free(fields[k].name);
            }
            free(fields);
            L->n_resolving--;
            return 1;
          }
          if (ft == LIR_T_VOID) {
            for (size_t k = 0; k < fi; k++) {
              free(fields[k].name);
            }
            free(fields);
            L->n_resolving--;
            mod_issue(L, "E0200", "struct field cannot have type void");
            return 1;
          }
          fields[fi].type = ft;
          fields[fi].src_kind =
              (uint8_t)decl->as.struct_decl.fields[fi].type->kind;
          fields[fi].name = ir_strdup(decl->as.struct_decl.fields[fi].name);
          if (fields[fi].name == NULL) {
            for (size_t k = 0; k <= fi; k++) {
              free(fields[k].name);
            }
            free(fields);
            L->n_resolving--;
            mod_issue(L, "E0000", "out of memory adding struct type");
            return 1;
          }
        }
        if (L->irm->n_types == L->irm->cap_types) {
          size_t nc = L->irm->cap_types == 0 ? 16u : L->irm->cap_types * 2u;
          LangIrType *grown = (LangIrType *)realloc(
              L->irm->types, nc * sizeof(LangIrType));
          if (grown == NULL) {
            for (size_t k = 0; k < nf; k++) {
              free(fields[k].name);
            }
            free(fields);
            L->n_resolving--;
            mod_issue(L, "E0000", "out of memory adding struct type");
            return 1;
          }
          L->irm->types = grown;
          L->irm->cap_types = nc;
        }
        LangIrType *nt = &L->irm->types[L->irm->n_types];
        memset(nt, 0, sizeof(*nt));
        nt->kind = LIR_T_STRUCT;
        nt->elem = LANG_IR_NO_INDEX;
        nt->repr_c = decl->repr_c ? 1u : 0u;
        nt->name = ir_strdup(name);
        if (nt->name == NULL) {
          for (size_t k = 0; k < nf; k++) {
            free(fields[k].name);
          }
          free(fields);
          L->n_resolving--;
          mod_issue(L, "E0000", "out of memory adding struct type");
          return 1;
        }
        nt->fields = fields;
        nt->n_fields = (uint32_t)nf;
        *out = (uint32_t)L->irm->n_types;
        L->irm->n_types++;
      } else {
        size_t nv = decl->as.enum_decl.n_variants;
        LangIrVariant *vars = NULL;
        if (nv > 0) {
          vars = (LangIrVariant *)calloc(nv, sizeof(LangIrVariant));
          if (vars == NULL) {
            L->n_resolving--;
            mod_issue(L, "E0000", "out of memory adding enum type");
            return 1;
          }
        }
        for (size_t vi = 0; vi < nv; vi++) {
          const LangVariant *srcv = &decl->as.enum_decl.variants[vi];
          size_t np = srcv->n_payload;
          vars[vi].name = ir_strdup(srcv->name);
          if (vars[vi].name == NULL) {
            for (size_t k = 0; k < vi; k++) {
              free(vars[k].name);
              free(vars[k].payload_types);
              free(vars[k].payload_kinds);
            }
            free(vars);
            L->n_resolving--;
            mod_issue(L, "E0000", "out of memory adding enum type");
            return 1;
          }
          if (np > 0) {
            vars[vi].payload_types =
                (uint32_t *)calloc(np, sizeof(uint32_t));
            vars[vi].payload_kinds =
                (uint8_t *)calloc(np, sizeof(uint8_t));
            if (vars[vi].payload_types == NULL ||
                vars[vi].payload_kinds == NULL) {
              free(vars[vi].name);
              free(vars[vi].payload_types);
              free(vars[vi].payload_kinds);
              for (size_t k = 0; k < vi; k++) {
                free(vars[k].name);
                free(vars[k].payload_types);
                free(vars[k].payload_kinds);
              }
              free(vars);
              L->n_resolving--;
              mod_issue(L, "E0000", "out of memory adding enum type");
              return 1;
            }
          }
          for (size_t pi = 0; pi < np; pi++) {
            uint32_t pt = 0;
            if (lower_type(L, srcv->payload[pi], &pt) != 0 || pt == LIR_T_VOID) {
              if (pt == LIR_T_VOID) {
                mod_issue(L, "E0200", "enum payload cannot have type void");
              }
              for (size_t k = 0; k <= vi; k++) {
                free(vars[k].name);
                free(vars[k].payload_types);
                free(vars[k].payload_kinds);
              }
              free(vars);
              L->n_resolving--;
              return 1;
            }
            vars[vi].payload_types[pi] = pt;
            vars[vi].payload_kinds[pi] =
                ir_payload_kind_byte(srcv->payload[pi]);
          }
          vars[vi].n_payload = (uint32_t)np;
        }
        if (L->irm->n_types == L->irm->cap_types) {
          size_t nc = L->irm->cap_types == 0 ? 16u : L->irm->cap_types * 2u;
          LangIrType *grown = (LangIrType *)realloc(
              L->irm->types, nc * sizeof(LangIrType));
          if (grown == NULL) {
            for (size_t k = 0; k < nv; k++) {
              free(vars[k].name);
              free(vars[k].payload_types);
              free(vars[k].payload_kinds);
            }
            free(vars);
            L->n_resolving--;
            mod_issue(L, "E0000", "out of memory adding enum type");
            return 1;
          }
          L->irm->types = grown;
          L->irm->cap_types = nc;
        }
        LangIrType *nt = &L->irm->types[L->irm->n_types];
        memset(nt, 0, sizeof(*nt));
        nt->kind = LIR_T_ENUM;
        nt->elem = LANG_IR_NO_INDEX;
        nt->repr_c = decl->repr_c ? 1u : 0u;
        nt->name = ir_strdup(name);
        if (nt->name == NULL) {
          for (size_t k = 0; k < nv; k++) {
            free(vars[k].name);
            free(vars[k].payload_types);
            free(vars[k].payload_kinds);
          }
          free(vars);
          L->n_resolving--;
          mod_issue(L, "E0000", "out of memory adding enum type");
          return 1;
        }
        nt->variants = vars;
        nt->n_variants = (uint32_t)nv;
        *out = (uint32_t)L->irm->n_types;
        L->irm->n_types++;
      }
      L->n_resolving--;
      return 0;
    }
    case LANG_TYPE_ARRAY: {
      if (t->elem == NULL) {
        mod_issue(L, "E0200", "array type without element type");
        return 1;
      }
      if (t->array_len < 0) {
        mod_issue(L, "E0200", "unsized array type is not supported");
        return 1;
      }
      uint32_t elem = 0;
      if (lower_type(L, t->elem, &elem) != 0) {
        return 1;
      }
      if (elem == LIR_T_VOID) {
        mod_issue(L, "E0200", "array of void is not valid");
        return 1;
      }
      for (size_t i = LANG_IR_PRIM_COUNT; i < L->irm->n_types; i++) {
        LangIrType *et = &L->irm->types[i];
        if (et->kind == LIR_T_ARRAY && et->elem == elem &&
            et->len == t->array_len &&
            et->elem_src_kind == (uint8_t)t->elem->kind) {
          *out = (uint32_t)i;
          return 0;
        }
      }
      if (L->irm->n_types == L->irm->cap_types) {
        size_t nc = L->irm->cap_types == 0 ? 16u : L->irm->cap_types * 2u;
        LangIrType *grown =
            (LangIrType *)realloc(L->irm->types, nc * sizeof(LangIrType));
        if (grown == NULL) {
          mod_issue(L, "E0000", "out of memory adding IR type");
          return 1;
        }
        L->irm->types = grown;
        L->irm->cap_types = nc;
      }
      LangIrType *nt = &L->irm->types[L->irm->n_types];
      memset(nt, 0, sizeof(*nt));
      nt->kind = LIR_T_ARRAY;
      nt->elem = elem;
      nt->len = t->array_len;
      nt->elem_src_kind = (uint8_t)t->elem->kind;
      *out = (uint32_t)L->irm->n_types;
      L->irm->n_types++;
      return 0;
    }
    case LANG_TYPE_FN: {
      if (t->n_param_types > LANG_FN_VALUE_MAX_PARAMS) {
        mod_issue(L, "E0200",
                  "function type has too many parameters (max %u)",
                  (unsigned)LANG_FN_VALUE_MAX_PARAMS);
        return 1;
      }
      uint32_t ret = LIR_T_VOID;
      if (t->return_type != NULL && t->return_type->kind != LANG_TYPE_VOID &&
          lower_type(L, t->return_type, &ret) != 0) {
        return 1;
      }
      uint32_t *params = NULL;
      if (t->n_param_types > 0) {
        params = (uint32_t *)calloc(t->n_param_types, sizeof(uint32_t));
        if (params == NULL) {
          mod_issue(L, "E0000", "out of memory adding function type");
          return 1;
        }
        for (size_t i = 0; i < t->n_param_types; i++) {
          if (lower_type(L, t->param_types[i], &params[i]) != 0) {
            free(params);
            return 1;
          }
        }
      }
      for (size_t i = LANG_IR_PRIM_COUNT; i < L->irm->n_types; i++) {
        const LangIrType *et = &L->irm->types[i];
        if (et->kind == LIR_T_FN && et->fn_ret == ret &&
            et->n_fn_params == (uint32_t)t->n_param_types &&
            (t->n_param_types == 0 ||
             (et->fn_params != NULL &&
              memcmp(et->fn_params, params, t->n_param_types * sizeof(uint32_t)) == 0))) {
          free(params);
          *out = (uint32_t)i;
          return 0;
        }
      }
      if (L->irm->n_types == L->irm->cap_types) {
        size_t nc = L->irm->cap_types == 0 ? 16u : L->irm->cap_types * 2u;
        LangIrType *grown =
            (LangIrType *)realloc(L->irm->types, nc * sizeof(LangIrType));
        if (grown == NULL) {
          free(params);
          mod_issue(L, "E0000", "out of memory adding IR type");
          return 1;
        }
        L->irm->types = grown;
        L->irm->cap_types = nc;
      }
      LangIrType *nt = &L->irm->types[L->irm->n_types];
      memset(nt, 0, sizeof(*nt));
      nt->kind = LIR_T_FN;
      nt->elem = LANG_IR_NO_INDEX;
      nt->fn_ret = ret;
      nt->fn_params = params;
      nt->n_fn_params = (uint32_t)t->n_param_types;
      *out = (uint32_t)L->irm->n_types;
      L->irm->n_types++;
      return 0;
    }
    default: {
      char tb[96];
      lang_type_format(t, tb, sizeof(tb));
      mod_issue(L, "E0200",
                "type '%s' is not supported by the native backend", tb);
      return 1;
    }
  }
}

static uint32_t add_string(Lower *L, const char *data, size_t len) {
  for (size_t i = 0; i < L->irm->n_strings; i++) {
    if (L->irm->strings[i].len == len &&
        (len == 0 || memcmp(L->irm->strings[i].data, data, len) == 0)) {
      return (uint32_t)i;
    }
  }
  if (L->irm->n_strings == L->irm->cap_strings) {
    size_t nc = L->irm->cap_strings == 0 ? 16u : L->irm->cap_strings * 2u;
    LangIrString *grown = (LangIrString *)realloc(
        L->irm->strings, nc * sizeof(LangIrString));
    if (grown == NULL) {
      mod_issue(L, "E0000", "out of memory adding string");
      return LANG_IR_NO_INDEX;
    }
    L->irm->strings = grown;
    L->irm->cap_strings = nc;
  }
  size_t alloc_len = len == 0 ? 1u : len;
  unsigned char *copy = (unsigned char *)malloc(alloc_len);
  if (copy == NULL) {
    mod_issue(L, "E0000", "out of memory adding string");
    return LANG_IR_NO_INDEX;
  }
  if (len > 0) {
    memcpy(copy, data, len);
  } else {
    copy[0] = 0;
  }
  uint32_t idx = (uint32_t)L->irm->n_strings;
  L->irm->strings[L->irm->n_strings].data = copy;
  L->irm->strings[L->irm->n_strings].len = len;
  L->irm->n_strings++;
  return idx;
}

static int lower_expr(FnLower *F, const LangExpr *e);
static int lower_expr_type(FnLower *F, const LangExpr *e, uint32_t *out);
static int lower_stmt(FnLower *F, const LangStmt *st);
static int lower_block(FnLower *F, const LangBlock *blk);
static int ir_call_extern(FnLower *F, const char *name, uint32_t ret,
                          const uint32_t *params, size_t n_params,
                          LangSpan span);
static int emit_int_push(FnLower *F, uint32_t ptype, uint64_t value,
                         LangSpan span);

/* Run one deferred block. `errdefer` blocks only run on error exits. */
static int fn_emit_defer_one(FnLower *F, const LangStmt *st, int is_error) {
  if (st == NULL) {
    return 0;
  }
  if (st->as.defer_stmt.is_errdefer && !is_error) {
    return 0;
  }
  F->in_defer++;
  int rc = lower_block(F, st->as.defer_stmt.body);
  F->in_defer--;
  return rc;
}

/* Emit deferred blocks from the top of the active defer stack down to
 * `lower_bound` (exclusive) in LIFO order. Used on fallthrough. */
static int fn_emit_defers_from(FnLower *F, size_t lower_bound) {
  for (size_t i = F->n_defers; i > lower_bound; i--) {
    const LangStmt *dst = F->defers[i - 1u].st;
    if (fn_emit_defer_one(F, dst, 0) != 0) {
      return 1;
    }
  }
  return 0;
}

/* Emit deferred blocks for all scopes deeper than `keep_depth` (LIFO). Used
 * for return/break/continue/error transfers that exit one or more scopes. */
static int fn_emit_defers_exiting_depth(FnLower *F, size_t keep_depth,
                                        int is_error) {
  for (size_t i = F->n_defers; i > 0; i--) {
    if (F->defers[i - 1u].scope_depth <= keep_depth) {
      continue;
    }
    const LangStmt *dst = F->defers[i - 1u].st;
    if (fn_emit_defer_one(F, dst, is_error) != 0) {
      return 1;
    }
  }
  return 0;
}

static int fn_has_active_defer(const FnLower *F) {
  for (size_t i = F->n_defers; i > 0; i--) {
    if (!F->defers[i - 1u].st->as.defer_stmt.is_errdefer) {
      return 1;
    }
  }
  return 0;
}

static int fn_has_any_defer(const FnLower *F) { return F->n_defers > 0; }

static int fn_has_active_errdefer(const FnLower *F) {
  for (size_t i = F->n_defers; i > 0; i--) {
    if (F->defers[i - 1u].st->as.defer_stmt.is_errdefer) {
      return 1;
    }
  }
  return 0;
}

static int fn_add_defer(FnLower *F, const LangStmt *st) {
  if (F->n_defers == F->cap_defers) {
    size_t nc = F->cap_defers == 0 ? 8u : F->cap_defers * 2u;
    if (nc < F->cap_defers || nc > SIZE_MAX / sizeof(DeferEntry)) {
      fn_issue(F, SIZE_MAX, "E0000", "defer stack overflow");
      return 1;
    }
    DeferEntry *grown =
        (DeferEntry *)realloc(F->defers, nc * sizeof(DeferEntry));
    if (grown == NULL) {
      fn_issue(F, SIZE_MAX, "E0000", "out of memory recording defer");
      return 1;
    }
    F->defers = grown;
    F->cap_defers = nc;
  }
  F->defers[F->n_defers].st = st;
  F->defers[F->n_defers].scope_depth = F->scope_depth;
  F->n_defers++;
  return 0;
}

static int fn_has_any_drop(const FnLower *F) { return F->n_drops > 0; }

static const LangItem *find_drop_item_for_type(Lower *L, const LangType *t) {
  if (L == NULL || L->mod == NULL || t == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < L->mod->n_items; i++) {
    const LangItem *it = L->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_DROP) {
      continue;
    }
    if (ir_lang_type_equal(it->as.drop_decl.type, t)) {
      return it;
    }
  }
  return NULL;
}

static const LangItem *find_drop_item_for_ir_type(Lower *L, uint32_t type) {
  if (L == NULL || L->mod == NULL || L->irm == NULL ||
      type >= L->irm->n_types) {
    return NULL;
  }
  const LangIrType *t = &L->irm->types[type];
  if ((t->kind != LIR_T_STRUCT && t->kind != LIR_T_ENUM) ||
      t->name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < L->mod->n_items; i++) {
    const LangItem *it = L->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_DROP ||
        it->as.drop_decl.type == NULL) {
      continue;
    }
    const LangNamePath *p = &it->as.drop_decl.type->path;
    if (p->count > 0 && p->parts != NULL &&
        p->parts[p->count - 1u] != NULL &&
        strcmp(p->parts[p->count - 1u], t->name) == 0 &&
        it->as.drop_decl.type->n_generic_args == 0) {
      return it;
    }
  }
  return NULL;
}

static int ir_type_needs_drop_rec(Lower *L, uint32_t type,
                                  unsigned depth) {
  if (L == NULL || L->irm == NULL || type >= L->irm->n_types ||
      depth > 64u) {
    return 0;
  }
  if (find_drop_item_for_ir_type(L, type) != NULL) {
    return 1;
  }
  const LangIrType *t = &L->irm->types[type];
  if (t->kind == LIR_T_STRUCT) {
    for (uint32_t f = 0; f < t->n_fields; f++) {
      if (ir_type_needs_drop_rec(L, t->fields[f].type, depth + 1u)) {
        return 1;
      }
    }
  } else if (t->kind == LIR_T_ENUM) {
    for (uint32_t v = 0; v < t->n_variants; v++) {
      const LangIrVariant *var = &t->variants[v];
      for (uint32_t p = 0; p < var->n_payload; p++) {
        if (ir_type_needs_drop_rec(L, var->payload_types[p], depth + 1u)) {
          return 1;
        }
      }
    }
  } else if (t->kind == LIR_T_ARRAY) {
    return ir_type_needs_drop_rec(L, t->elem, depth + 1u);
  }
  return 0;
}

static int fn_type_needs_drop(FnLower *F, uint32_t type) {
  return ir_type_needs_drop_rec(F->L, type, 0u);
}

static uint32_t ir_lang_type_guard_kind(const LangType *t) {
  LangBuiltinGeneric bg = LANG_BG_NONE;
  if (t == NULL || !lang_type_is_builtin_generic(t, &bg)) {
    return 0u;
  }
  if (bg == LANG_BG_MUTEX_GUARD) {
    return 1u;
  }
  if (bg == LANG_BG_RWLOCK_GUARD) {
    return 2u;
  }
  return 0u;
}

static int ir_lang_type_needs_drop_rec(Lower *L, const LangType *t,
                                       unsigned depth) {
  if (L == NULL || L->mod == NULL || t == NULL || depth > 64u) {
    return 0;
  }
  if (find_drop_item_for_type(L, t) != NULL) {
    return 1;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return ir_lang_type_needs_drop_rec(L, t->elem, depth + 1u);
  }
  if (t->kind != LANG_TYPE_NAMED || t->path.count == 0 ||
      t->path.parts == NULL || t->path.parts[t->path.count - 1u] == NULL) {
    return 0;
  }
  const char *name = t->path.parts[t->path.count - 1u];
  for (size_t i = 0; i < L->mod->n_items; i++) {
    const LangItem *it = L->mod->items[i];
    if (it == NULL || it->name == NULL || strcmp(it->name, name) != 0) {
      continue;
    }
    if (it->kind == LANG_ITEM_TYPE) {
      return ir_lang_type_needs_drop_rec(L, it->as.type_decl.type,
                                         depth + 1u);
    }
    if (it->kind == LANG_ITEM_STRUCT) {
      for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
        if (ir_lang_type_needs_drop_rec(
                L, it->as.struct_decl.fields[f].type, depth + 1u)) {
          return 1;
        }
      }
      return 0;
    }
    if (it->kind == LANG_ITEM_ENUM) {
      for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
        const LangVariant *var = &it->as.enum_decl.variants[v];
        for (size_t p = 0; p < var->n_payload; p++) {
          if (ir_lang_type_needs_drop_rec(L, var->payload[p],
                                          depth + 1u)) {
            return 1;
          }
        }
      }
      return 0;
    }
  }
  return 0;
}

static int fn_set_flag(FnLower *F, uint32_t flag, int live, LangSpan span) {
  size_t pi = fn_emit(F, LIR_PUSH_BOOL, LIR_T_BOOL, span);
  if (pi == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[pi].u64 = live ? 1u : 0u;
  size_t si = fn_emit(F, LIR_STORE_LOCAL, LIR_T_BOOL, span);
  if (si == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[si].a = flag;
  return 0;
}

static DropEntry *fn_find_drop_for_slot(FnLower *F, uint32_t slot) {
  for (size_t i = F->n_drops; i > 0; i--) {
    if (F->drops[i - 1u].slot == slot) {
      return &F->drops[i - 1u];
    }
  }
  return NULL;
}

static void fn_free_flag_state_parts(DropFlagState *st) {
  if (st == NULL) {
    return;
  }
  if (st->children != NULL) {
    for (size_t i = 0; i < st->n_children; i++) {
      fn_free_flag_state_parts(&st->children[i]);
    }
    free(st->children);
    st->children = NULL;
  }
  if (st->elem != NULL) {
    fn_free_flag_state_parts(st->elem);
    free(st->elem);
    st->elem = NULL;
  }
}

static void fn_free_flag_state(DropFlagState *st) {
  if (st == NULL) {
    return;
  }
  fn_free_flag_state_parts(st);
  free(st);
}

static void fn_free_drop_entries(FnLower *F) {
  if (F == NULL || F->drops == NULL) {
    return;
  }
  for (size_t i = 0; i < F->n_drops; i++) {
    fn_free_flag_state(F->drops[i].state);
  }
  free(F->drops);
  F->drops = NULL;
  F->n_drops = 0;
  F->cap_drops = 0;
}

static int fn_intern_array_type(FnLower *F, uint32_t elem, uint32_t len,
                                uint32_t *out) {
  Lower *L = F->L;
  for (size_t i = LANG_IR_PRIM_COUNT; i < L->irm->n_types; i++) {
    const LangIrType *et = &L->irm->types[i];
    if (et->kind == LIR_T_ARRAY && et->elem == elem &&
        et->len == (int64_t)len) {
      *out = (uint32_t)i;
      return 0;
    }
  }
  if (L->irm->n_types == L->irm->cap_types) {
    size_t nc = L->irm->cap_types == 0 ? 16u : L->irm->cap_types * 2u;
    LangIrType *grown =
        (LangIrType *)realloc(L->irm->types, nc * sizeof(LangIrType));
    if (grown == NULL) {
      fn_issue(F, SIZE_MAX, "E0000", "out of memory adding IR type");
      return 1;
    }
    L->irm->types = grown;
    L->irm->cap_types = nc;
  }
  LangIrType *nt = &L->irm->types[L->irm->n_types];
  memset(nt, 0, sizeof(*nt));
  nt->kind = LIR_T_ARRAY;
  nt->elem = elem;
  nt->len = (int64_t)len;
  *out = (uint32_t)L->irm->n_types;
  L->irm->n_types++;
  return 0;
}

static uint32_t fn_ir_prim_lang_kind(uint32_t t) {
  switch (t) {
    case LIR_T_BOOL:
      return (uint32_t)LANG_TYPE_BOOL;
    case LIR_T_I32:
      return (uint32_t)LANG_TYPE_I32;
    case LIR_T_I64:
      return (uint32_t)LANG_TYPE_I64;
    case LIR_T_U32:
      return (uint32_t)LANG_TYPE_U32;
    case LIR_T_U64:
      return (uint32_t)LANG_TYPE_U64;
    case LIR_T_F64:
      return (uint32_t)LANG_TYPE_F64;
    default:
      return (uint32_t)LANG_TYPE_I64;
  }
}

typedef struct DropIndex {
  int is_const;
  uint64_t value;
  uint32_t slot;
  uint32_t type;
} DropIndex;

static int emit_u64_const(FnLower *F, uint64_t v, LangSpan span) {
  size_t idx = fn_emit(F, LIR_PUSH_U64, LIR_T_U64, span);
  if (idx == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[idx].u64 = v;
  return 0;
}

static int fn_drop_tmp_slot(FnLower *F, uint32_t *out) {
  if (!F->has_drop_tmp) {
    if (fn_add_local(F, "$droptmp", LIR_T_U64, &F->drop_tmp_slot) != 0) {
      return 1;
    }
    F->has_drop_tmp = 1;
  }
  *out = F->drop_tmp_slot;
  return 0;
}

static int emit_index_u64(FnLower *F, const DropIndex *ix, LangSpan span) {
  if (ix->is_const) {
    return emit_u64_const(F, ix->value, span);
  }
  size_t li = fn_emit(F, LIR_LOAD_LOCAL, ix->type, span);
  if (li == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[li].a = ix->slot;
  if (ix->type == LIR_T_U64) {
    return 0;
  }
  size_t ci = fn_emit(F, LIR_CAST, LIR_T_U64, span);
  if (ci == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ci].a = (uint32_t)LANG_TYPE_U64;
  F->fn->instrs[ci].b = fn_ir_prim_lang_kind(ix->type);
  return 0;
}

static int emit_flat_index(FnLower *F, const DropFlagState *st,
                           const DropIndex *idxs, LangSpan span) {
  if (st->n_dims == 0) {
    return emit_u64_const(F, 0, span);
  }
  if (emit_index_u64(F, &idxs[0], span) != 0) {
    return 1;
  }
  for (uint32_t d = 1; d < st->n_dims; d++) {
    if (emit_u64_const(F, st->dims[d], span) != 0) {
      return 1;
    }
    size_t mul = fn_emit(F, LIR_MUL, LIR_T_U64, span);
    if (mul == SIZE_MAX) {
      return 1;
    }
    if (emit_index_u64(F, &idxs[d], span) != 0) {
      return 1;
    }
    size_t add = fn_emit(F, LIR_ADD, LIR_T_U64, span);
    if (add == SIZE_MAX) {
      return 1;
    }
  }
  return 0;
}

static int emit_state_flag_read(FnLower *F, const DropFlagState *st,
                                const DropIndex *idxs, LangSpan span) {
  if (!st->is_mask) {
    size_t li = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_BOOL, span);
    if (li == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[li].a = st->flag;
    return 0;
  }
  size_t la = fn_emit(F, LIR_LOAD_LOCAL, st->flag_type, span);
  if (la == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[la].a = st->flag;
  if (emit_flat_index(F, st, idxs, span) != 0 ||
      emit_u64_const(F, 6, span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_SHR, LIR_T_U64, span) == SIZE_MAX) {
    return 1;
  }
  if (fn_emit(F, LIR_ARRAY_GET, st->flag_type, span) == SIZE_MAX) {
    return 1;
  }
  if (emit_u64_const(F, 1, span) != 0 ||
      emit_flat_index(F, st, idxs, span) != 0 ||
      emit_u64_const(F, 63, span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_BITAND, LIR_T_U64, span) == SIZE_MAX) {
    return 1;
  }
  if (fn_emit(F, LIR_SHL, LIR_T_U64, span) == SIZE_MAX) {
    return 1;
  }
  if (fn_emit(F, LIR_BITAND, LIR_T_U64, span) == SIZE_MAX) {
    return 1;
  }
  if (emit_u64_const(F, 0, span) != 0) {
    return 1;
  }
  return fn_emit(F, LIR_NE, LIR_T_U64, span) == SIZE_MAX ? 1 : 0;
}

static int emit_state_flag_set(FnLower *F, const DropFlagState *st,
                               const DropIndex *idxs, int live,
                               LangSpan span) {
  if (!st->is_mask) {
    return fn_set_flag(F, st->flag, live, span);
  }
  uint32_t tmp = 0;
  if (fn_drop_tmp_slot(F, &tmp) != 0) {
    return 1;
  }
  size_t la = fn_emit(F, LIR_LOAD_LOCAL, st->flag_type, span);
  if (la == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[la].a = st->flag;
  if (emit_flat_index(F, st, idxs, span) != 0 ||
      emit_u64_const(F, 6, span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_SHR, LIR_T_U64, span) == SIZE_MAX) {
    return 1;
  }
  if (fn_emit(F, LIR_ARRAY_GET, st->flag_type, span) == SIZE_MAX) {
    return 1;
  }
  if (emit_u64_const(F, 1, span) != 0 ||
      emit_flat_index(F, st, idxs, span) != 0 ||
      emit_u64_const(F, 63, span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_BITAND, LIR_T_U64, span) == SIZE_MAX) {
    return 1;
  }
  if (fn_emit(F, LIR_SHL, LIR_T_U64, span) == SIZE_MAX) {
    return 1;
  }
  if (live) {
    if (fn_emit(F, LIR_BITOR, LIR_T_U64, span) == SIZE_MAX) {
      return 1;
    }
  } else {
    if (fn_emit(F, LIR_BITNOT, LIR_T_U64, span) == SIZE_MAX) {
      return 1;
    }
    if (fn_emit(F, LIR_BITAND, LIR_T_U64, span) == SIZE_MAX) {
      return 1;
    }
  }
  size_t sim = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U64, span);
  if (sim == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sim].a = tmp;
  la = fn_emit(F, LIR_LOAD_LOCAL, st->flag_type, span);
  if (la == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[la].a = st->flag;
  if (emit_flat_index(F, st, idxs, span) != 0 ||
      emit_u64_const(F, 6, span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_SHR, LIR_T_U64, span) == SIZE_MAX) {
    return 1;
  }
  size_t lv = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U64, span);
  if (lv == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lv].a = tmp;
  if (fn_emit(F, LIR_ARRAY_SET, st->flag_type, span) == SIZE_MAX) {
    return 1;
  }
  size_t sf = fn_emit(F, LIR_STORE_LOCAL, st->flag_type, span);
  if (sf == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sf].a = st->flag;
  return 0;
}

static int drop_state_build(FnLower *F, uint32_t type, const uint32_t *dims,
                            uint32_t ndims, uint32_t field, int live,
                            LangSpan span, DropFlagState **out) {
  *out = NULL;
  if (type >= F->L->irm->n_types) {
    return 0;
  }
  if (ndims > LIR_MAX_DROP_DIMS) {
    fn_issue(F, SIZE_MAX, "E0200",
             "aggregate drop flag shape exceeds partial-move nesting bound");
    return 1;
  }
  DropFlagState *st = (DropFlagState *)calloc(1, sizeof(DropFlagState));
  if (st == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "out of memory recording drop state");
    return 1;
  }
  st->type = type;
  st->field = field;
  st->n_dims = ndims;
  uint64_t flat = 1;
  for (uint32_t d = 0; d < ndims; d++) {
    st->dims[d] = dims[d];
    flat *= dims[d];
    if (flat > (uint64_t)LIR_MAX_DROP_FLAG_BITS) {
      fn_free_flag_state(st);
      fn_issue(F, SIZE_MAX, "E0200",
               "array drop flag state exceeds partial-move flag bound");
      return 1;
    }
  }
  st->flat_len = (uint32_t)flat;
  if (ndims == 0) {
    if (fn_add_local(F, "$dropflag", LIR_T_BOOL, &st->flag) != 0 ||
        fn_set_flag(F, st->flag, live, span) != 0) {
      fn_free_flag_state(st);
      return 1;
    }
    st->flag_type = LIR_T_BOOL;
    st->is_mask = 0;
  } else {
    uint32_t chunks = (st->flat_len + 63u) / 64u;
    if (chunks == 0) {
      chunks = 1;
    }
    st->chunks = chunks;
    if (fn_intern_array_type(F, LIR_T_U64, chunks, &st->flag_type) != 0 ||
        fn_add_local(F, "$dropflags", st->flag_type, &st->flag) != 0) {
      fn_free_flag_state(st);
      return 1;
    }
    st->is_mask = 1;
    uint64_t fill = live ? UINT64_MAX : 0u;
    for (uint32_t c = 0; c < chunks; c++) {
      if (emit_u64_const(F, fill, span) != 0) {
        fn_free_flag_state(st);
        return 1;
      }
    }
    size_t an = fn_emit(F, LIR_ARRAY_NEW, st->flag_type, span);
    if (an == SIZE_MAX) {
      fn_free_flag_state(st);
      return 1;
    }
    F->fn->instrs[an].a = chunks;
    size_t si = fn_emit(F, LIR_STORE_LOCAL, st->flag_type, span);
    if (si == SIZE_MAX) {
      fn_free_flag_state(st);
      return 1;
    }
    F->fn->instrs[si].a = st->flag;
  }
  const LangIrType *t = &F->L->irm->types[type];
  if (t->kind == LIR_T_STRUCT) {
    uint32_t count = 0;
    for (uint32_t f = 0; f < t->n_fields; f++) {
      if (fn_type_needs_drop(F, t->fields[f].type)) {
        count++;
      }
    }
    if (count > 0) {
      st->children =
          (DropFlagState *)calloc(count, sizeof(DropFlagState));
      if (st->children == NULL) {
        fn_free_flag_state(st);
        fn_issue(F, SIZE_MAX, "E0000",
                 "out of memory recording drop fields");
        return 1;
      }
      size_t w = 0;
      for (uint32_t f = 0; f < t->n_fields; f++) {
        uint32_t ft = t->fields[f].type;
        if (!fn_type_needs_drop(F, ft)) {
          continue;
        }
        DropFlagState *child = NULL;
        if (drop_state_build(F, ft, dims, ndims, f, live, span, &child) != 0) {
          st->n_children = w;
          fn_free_flag_state(st);
          return 1;
        }
        st->children[w++] = *child;
        free(child);
      }
      st->n_children = w;
    }
  } else if (t->kind == LIR_T_ARRAY && t->len > 0 &&
             fn_type_needs_drop(F, t->elem)) {
    if (ndims + 1u > LIR_MAX_DROP_DIMS) {
      fn_free_flag_state(st);
      fn_issue(F, SIZE_MAX, "E0200",
               "nested array drop flags exceed partial-move nesting bound");
      return 1;
    }
    uint32_t ndims2 = ndims + 1u;
    uint32_t dims2[LIR_MAX_DROP_DIMS];
    for (uint32_t d = 0; d < ndims; d++) {
      dims2[d] = dims[d];
    }
    dims2[ndims] = (uint32_t)t->len;
    DropFlagState *elem = NULL;
    if (drop_state_build(F, t->elem, dims2, ndims2, UINT32_MAX, live, span,
                         &elem) != 0) {
      fn_free_flag_state(st);
      return 1;
    }
    st->elem = elem;
  }
  *out = st;
  return 0;
}

static int fn_add_drop(FnLower *F, uint32_t slot, uint32_t type,
                       size_t scope_depth, LangSpan span, int live) {
  if (F->n_drops == F->cap_drops) {
    size_t nc = F->cap_drops == 0 ? 8u : F->cap_drops * 2u;
    if (nc < F->cap_drops || nc > SIZE_MAX / sizeof(DropEntry)) {
      fn_issue(F, SIZE_MAX, "E0000", "drop stack overflow");
      return 1;
    }
    DropEntry *grown =
        (DropEntry *)realloc(F->drops, nc * sizeof(DropEntry));
    if (grown == NULL) {
      fn_issue(F, SIZE_MAX, "E0000", "out of memory recording drop");
      return 1;
    }
    F->drops = grown;
    F->cap_drops = nc;
  }
  DropFlagState *state = NULL;
  if (drop_state_build(F, type, NULL, 0u, UINT32_MAX, live, span, &state) !=
      0) {
    return 1;
  }
  size_t idx = F->n_drops++;
  DropEntry *e = &F->drops[idx];
  memset(e, 0, sizeof(*e));
  e->slot = slot;
  e->type = type;
  e->flag = state->flag;
  e->guard_kind = 0u;
  e->span = span;
  e->scope_depth = scope_depth;
  e->state = state;
  return 0;
}

static const DropFlagState *drop_state_field_child(const DropFlagState *st,
                                                   uint32_t field) {
  if (st == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < st->n_children; i++) {
    if (st->children[i].field == field) {
      return &st->children[i];
    }
  }
  return NULL;
}

static int emit_state_reset_subtree(FnLower *F, const DropFlagState *st,
                                    const DropIndex *idxs, uint32_t n_idxs,
                                    int live, LangSpan span) {
  if (st == NULL) {
    return 0;
  }
  if (n_idxs != st->n_dims) {
    fn_issue(F, SIZE_MAX, "E0000", "drop flag index depth mismatch");
    return 1;
  }
  if (emit_state_flag_set(F, st, idxs, live, span) != 0) {
    return 1;
  }
  const LangIrType *t = &F->L->irm->types[st->type];
  if (t->kind == LIR_T_STRUCT) {
    for (size_t i = 0; i < st->n_children; i++) {
      if (emit_state_reset_subtree(F, &st->children[i], idxs, n_idxs, live,
                                   span) != 0) {
        return 1;
      }
    }
    return 0;
  }
  if (t->kind == LIR_T_ARRAY && st->elem != NULL) {
    if (n_idxs >= LIR_MAX_DROP_DIMS) {
      fn_issue(F, SIZE_MAX, "E0200",
               "nested array drop flags exceed partial-move nesting bound");
      return 1;
    }
    uint32_t idx_slot = 0;
    if (fn_add_local(F, "$dropridx", LIR_T_U64, &idx_slot) != 0 ||
        emit_u64_const(F, 0, span) != 0) {
      return 1;
    }
    size_t zi = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U64, span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].a = idx_slot;
    uint32_t loop = fn_new_label(F);
    uint32_t done = fn_new_label(F);
    size_t ll = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
    if (ll == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ll].a = loop;
    size_t li = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U64, span);
    if (li == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[li].a = idx_slot;
    if (emit_u64_const(F, (uint64_t)t->len, span) != 0) {
      return 1;
    }
    if (fn_emit(F, LIR_LT, LIR_T_U64, span) == SIZE_MAX) {
      return 1;
    }
    size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
    if (jz == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[jz].a = done;
    DropIndex next[LIR_MAX_DROP_DIMS];
    for (uint32_t d = 0; d < n_idxs; d++) {
      next[d] = idxs[d];
    }
    next[n_idxs].is_const = 0;
    next[n_idxs].value = 0;
    next[n_idxs].slot = idx_slot;
    next[n_idxs].type = LIR_T_U64;
    if (emit_state_reset_subtree(F, st->elem, next, n_idxs + 1u, live,
                                 span) != 0) {
      return 1;
    }
    li = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U64, span);
    if (li == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[li].a = idx_slot;
    if (emit_u64_const(F, 1, span) != 0) {
      return 1;
    }
    if (fn_emit(F, LIR_ADD, LIR_T_U64, span) == SIZE_MAX) {
      return 1;
    }
    size_t si = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U64, span);
    if (si == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[si].a = idx_slot;
    size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, span);
    if (jm == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[jm].a = loop;
    size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
    if (le == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[le].a = done;
  }
  return 0;
}

static int fn_set_entry_flags(FnLower *F, DropEntry *d, int live,
                              LangSpan span) {
  if (d == NULL || d->state == NULL) {
    return 0;
  }
  return emit_state_reset_subtree(F, d->state, NULL, 0u, live, span);
}

static int fn_add_guard_drop(FnLower *F, uint32_t slot, uint32_t guard_kind,
                             size_t scope_depth, LangSpan span) {
  if (fn_add_drop(F, slot, LIR_T_I64, scope_depth, span, 1) != 0) {
    return 1;
  }
  if (F->n_drops > 0) {
    F->drops[F->n_drops - 1u].guard_kind = guard_kind;
  }
  return 0;
}

static int fn_emit_destroy_state(FnLower *F, uint32_t slot, uint32_t type,
                                 const DropFlagState *state,
                                 const DropIndex *idxs, uint32_t n_idxs,
                                 LangSpan span, unsigned depth);

static int fn_emit_destroy_body(FnLower *F, uint32_t slot, uint32_t type,
                                const LangItem *drop, LangSpan span) {
  if (drop == NULL || drop->as.drop_decl.body == NULL) {
    return 0;
  }
  for (size_t i = 0; i < F->n_drop_stack; i++) {
    if (F->drop_stack[i] == drop) {
      fn_issue(F, SIZE_MAX, "E0200",
               "recursive drop body for type '%s' is not supported",
               drop->as.drop_decl.type != NULL &&
                       drop->as.drop_decl.type->path.count > 0
                   ? drop->as.drop_decl.type
                         ->path.parts[drop->as.drop_decl.type->path.count -
                                      1u]
                   : "?");
      return 1;
    }
  }
  if (F->n_drop_stack >= sizeof(F->drop_stack) /
                             sizeof(F->drop_stack[0])) {
    fn_issue(F, SIZE_MAX, "E0000", "drop nesting too deep");
    return 1;
  }
  uint32_t tmp = 0;
  if (fn_add_local(F, "$drop_self", type, &tmp) != 0) {
    return 1;
  }
  size_t ld = fn_emit(F, LIR_LOAD_LOCAL, type, span);
  if (ld == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ld].a = slot;
  size_t st = fn_emit(F, LIR_STORE_LOCAL, type, span);
  if (st == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st].a = tmp;
  size_t save_entries = F->n_entries;
  if (fn_push_entry(F, "self", tmp) != 0) {
    return 1;
  }
  F->drop_stack[F->n_drop_stack++] = drop;
  F->in_defer++;
  int rc = lower_block(F, drop->as.drop_decl.body);
  F->in_defer--;
  F->n_drop_stack--;
  F->n_entries = save_entries;
  return rc;
}

static int fn_emit_destroy_state(FnLower *F, uint32_t slot, uint32_t type,
                                 const DropFlagState *state,
                                 const DropIndex *idxs, uint32_t n_idxs,
                                 LangSpan span, unsigned depth) {
  if (F == NULL || F->L == NULL || F->L->irm == NULL ||
      type >= F->L->irm->n_types || depth > 64u) {
    return 0;
  }
  const LangItem *drop = find_drop_item_for_ir_type(F->L, type);
  if (drop != NULL && fn_emit_destroy_body(F, slot, type, drop, span) != 0) {
    return 1;
  }
  const LangIrType *t = &F->L->irm->types[type];
  if (t->kind == LIR_T_STRUCT) {
    for (uint32_t f = 0; f < t->n_fields; f++) {
      uint32_t ftype = t->fields[f].type;
      if (!fn_type_needs_drop(F, ftype)) {
        continue;
      }
      const DropFlagState *child =
          state != NULL ? drop_state_field_child(state, f) : NULL;
      if (state != NULL && child == NULL) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "missing drop flag for nested aggregate field");
        return 1;
      }
      uint32_t skip = LANG_IR_NO_INDEX;
      if (child != NULL) {
        skip = fn_new_label(F);
        if (emit_state_flag_read(F, child, idxs, span) != 0) {
          return 1;
        }
        size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
        if (jz == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[jz].a = skip;
      }
      uint32_t tmp = 0;
      if (fn_add_local(F, "$drop_field", ftype, &tmp) != 0) {
        return 1;
      }
      size_t ld = fn_emit(F, LIR_LOAD_LOCAL, type, span);
      if (ld == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ld].a = slot;
      size_t gi = fn_emit(F, LIR_STRUCT_GET, type, span);
      if (gi == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[gi].a = f;
      size_t st = fn_emit(F, LIR_STORE_LOCAL, ftype, span);
      if (st == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[st].a = tmp;
      if (fn_emit_destroy_state(F, tmp, ftype, child, idxs, n_idxs, span,
                                depth + 1u) != 0) {
        return 1;
      }
      if (child != NULL) {
        size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
        if (le == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[le].a = skip;
      }
    }
    return 0;
  }
  if (t->kind == LIR_T_ENUM) {
    int any = 0;
    for (uint32_t v = 0; v < t->n_variants && !any; v++) {
      const LangIrVariant *var = &t->variants[v];
      for (uint32_t p = 0; p < var->n_payload; p++) {
        if (fn_type_needs_drop(F, var->payload_types[p])) {
          any = 1;
          break;
        }
      }
    }
    if (!any) {
      return 0;
    }
    uint32_t tag = 0;
    if (fn_add_local(F, "$drop_tag", LIR_T_I32, &tag) != 0) {
      return 1;
    }
    size_t ld = fn_emit(F, LIR_LOAD_LOCAL, type, span);
    if (ld == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ld].a = slot;
    if (fn_emit(F, LIR_ENUM_TAG, type, span) == SIZE_MAX) {
      return 1;
    }
    size_t st = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I32, span);
    if (st == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[st].a = tag;
    uint32_t done = fn_new_label(F);
    for (uint32_t v = 0; v < t->n_variants; v++) {
      const LangIrVariant *var = &t->variants[v];
      int has_drop_payload = 0;
      for (uint32_t p = 0; p < var->n_payload; p++) {
        if (fn_type_needs_drop(F, var->payload_types[p])) {
          has_drop_payload = 1;
          break;
        }
      }
      if (!has_drop_payload) {
        continue;
      }
      uint32_t next = fn_new_label(F);
      size_t lt = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I32, span);
      if (lt == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lt].a = tag;
      if (emit_int_push(F, LIR_T_I32, (uint64_t)v, span) != 0) {
        return 1;
      }
      if (fn_emit(F, LIR_EQ, LIR_T_I32, span) == SIZE_MAX) {
        return 1;
      }
      size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
      if (jz == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jz].a = next;
      for (uint32_t p = 0; p < var->n_payload; p++) {
        uint32_t ptype = var->payload_types[p];
        if (!fn_type_needs_drop(F, ptype)) {
          continue;
        }
        uint32_t tmp = 0;
        if (fn_add_local(F, "$drop_payload", ptype, &tmp) != 0) {
          return 1;
        }
        size_t lp = fn_emit(F, LIR_LOAD_LOCAL, type, span);
        if (lp == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[lp].a = slot;
        size_t pe = fn_emit(F, LIR_ENUM_PAYLOAD, type, span);
        if (pe == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[pe].a = v;
        F->fn->instrs[pe].b = p;
        size_t pst = fn_emit(F, LIR_STORE_LOCAL, ptype, span);
        if (pst == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[pst].a = tmp;
        if (fn_emit_destroy_state(F, tmp, ptype, NULL, NULL, 0u, span,
                                  depth + 1u) != 0) {
          return 1;
        }
      }
      size_t jd = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, span);
      if (jd == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jd].a = done;
      size_t ln = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
      if (ln == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ln].a = next;
    }
    size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
    if (le == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[le].a = done;
    return 0;
  }
  if (t->kind == LIR_T_ARRAY && t->len > 0 &&
      fn_type_needs_drop(F, t->elem)) {
    if (state != NULL && state->elem == NULL) {
      fn_issue(F, SIZE_MAX, "E0200",
               "missing drop flag for array element");
      return 1;
    }
    uint32_t idx = 0;
    if (fn_add_local(F, "$drop_idx", LIR_T_I64, &idx) != 0) {
      return 1;
    }
    size_t z = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, span);
    if (z == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[z].i64 = 0;
    size_t zi = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].a = idx;
    uint32_t loop = fn_new_label(F);
    uint32_t done = fn_new_label(F);
    size_t ll = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
    if (ll == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ll].a = loop;
    size_t li = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, span);
    if (li == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[li].a = idx;
    size_t lenp = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, span);
    if (lenp == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lenp].i64 = t->len;
    if (fn_emit(F, LIR_LT, LIR_T_I64, span) == SIZE_MAX) {
      return 1;
    }
    size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
    if (jz == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[jz].a = done;
    DropIndex next[LIR_MAX_DROP_DIMS];
    const DropIndex *elem_idxs = NULL;
    uint32_t n_elem_idxs = 0;
    if (state != NULL && state->elem != NULL) {
      if (n_idxs >= LIR_MAX_DROP_DIMS) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "nested array drop flags exceed partial-move nesting bound");
        return 1;
      }
      for (uint32_t d = 0; d < n_idxs; d++) {
        next[d] = idxs[d];
      }
      next[n_idxs].is_const = 0;
      next[n_idxs].value = 0;
      next[n_idxs].slot = idx;
      next[n_idxs].type = LIR_T_I64;
      elem_idxs = next;
      n_elem_idxs = n_idxs + 1u;
    }
    uint32_t skip = LANG_IR_NO_INDEX;
    if (state != NULL && state->elem != NULL) {
      skip = fn_new_label(F);
      if (emit_state_flag_read(F, state->elem, next, span) != 0) {
        return 1;
      }
      size_t sjz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
      if (sjz == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[sjz].a = skip;
    }
    uint32_t tmp = 0;
    if (fn_add_local(F, "$drop_elem", t->elem, &tmp) != 0) {
      return 1;
    }
    size_t la = fn_emit(F, LIR_LOAD_LOCAL, type, span);
    if (la == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[la].a = slot;
    size_t lj = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, span);
    if (lj == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lj].a = idx;
    if (fn_emit(F, LIR_ARRAY_GET, type, span) == SIZE_MAX) {
      return 1;
    }
    size_t es = fn_emit(F, LIR_STORE_LOCAL, t->elem, span);
    if (es == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[es].a = tmp;
    if (fn_emit_destroy_state(F, tmp, t->elem,
                              state != NULL ? state->elem : NULL, elem_idxs,
                              n_elem_idxs, span, depth + 1u) != 0) {
      return 1;
    }
    if (skip != LANG_IR_NO_INDEX) {
      size_t sk = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
      if (sk == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[sk].a = skip;
    }
    size_t li2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, span);
    if (li2 == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[li2].a = idx;
    size_t one = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, span);
    if (one == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[one].i64 = 1;
    if (fn_emit(F, LIR_ADD, LIR_T_I64, span) == SIZE_MAX) {
      return 1;
    }
    size_t si = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, span);
    if (si == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[si].a = idx;
    size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, span);
    if (jm == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[jm].a = loop;
    size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
    if (le == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[le].a = done;
    return 0;
  }
  return 0;
}

static int fn_emit_destroy_value(FnLower *F, uint32_t slot, uint32_t type,
                                 LangSpan span, unsigned depth) {
  return fn_emit_destroy_state(F, slot, type, NULL, NULL, 0u, span, depth);
}

static int fn_emit_drop_one(FnLower *F, const DropEntry *d, LangSpan span) {
  if (d == NULL) {
    return 0;
  }
  uint32_t slot = d->slot;
  uint32_t type = d->type;
  uint32_t flag = d->flag;
  uint32_t end_label = fn_new_label(F);
  size_t lf = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_BOOL, span);
  if (lf == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lf].a = flag;
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = end_label;
  if (fn_set_flag(F, flag, 0, span) != 0) {
    return 1;
  }
  if (d->guard_kind != 0u) {
    size_t gv = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, span);
    if (gv == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[gv].a = slot;
    uint32_t p1[1] = {LIR_T_I64};
    const char *sym = d->guard_kind == 1u ? "__lang_mutex_guard_drop"
                                          : "__lang_rwlock_guard_drop";
    if (ir_call_extern(F, sym, LIR_T_I64, p1, 1u, span) != 0) {
      return 1;
    }
    if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, span) == SIZE_MAX) {
      return 1;
    }
  } else if (fn_emit_destroy_state(F, slot, type, d->state, NULL, 0u, span,
                                   0u) != 0) {
    return 1;
  }
  size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
  if (le == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[le].a = end_label;
  return 0;
}

static int fn_mark_slot_moved(FnLower *F, uint32_t slot, LangSpan span) {
  DropEntry *d = fn_find_drop_for_slot(F, slot);
  if (d == NULL) {
    return 0;
  }
  if (d->state != NULL) {
    return emit_state_flag_set(F, d->state, NULL, 0, span);
  }
  return fn_set_flag(F, d->flag, 0, span);
}

#define LIR_MAX_FIELD_PATH 16u
#define LIR_PATH_ARRAY_FLAG 0x80000000u
#define LIR_PATH_IS_ARRAY(seg) (((seg) & LIR_PATH_ARRAY_FLAG) != 0u)
#define LIR_PATH_ARRAY_INDEX(seg) ((seg) & ~LIR_PATH_ARRAY_FLAG)

static int ir_field_index(const LangIrModule *m, uint32_t stype,
                          const char *name);

typedef struct FnFieldPathInfo {
  uint32_t slot;
  uint32_t path[LIR_MAX_FIELD_PATH];
  size_t n;
  int has_index;
  int invalid_path;
  int has_leaf_type;
  uint32_t leaf_type;
} FnFieldPathInfo;

static int fn_collect_field_path(FnLower *F, const LangExpr *raw,
                                 FnFieldPathInfo *out, int *out_found) {
  memset(out, 0, sizeof(*out));
  *out_found = 0;
  const LangExpr *e = raw;
  while (e != NULL && e->kind == LANG_EXPR_UNARY &&
         (e->as.unary.op == LANG_UN_MOVE ||
          e->as.unary.op == LANG_UN_MUT)) {
    e = e->as.unary.operand;
  }
  if (e == NULL) {
    return 0;
  }
  if (e->type != NULL &&
      lower_type(F->L, e->type, &out->leaf_type) == 0) {
    out->has_leaf_type = 1;
  }
  uint32_t rev[LIR_MAX_FIELD_PATH];
  size_t n = 0;
  int has_index = 0;
  int invalid = 0;
  const LangExpr *cur = e;
  while (cur != NULL &&
         (cur->kind == LANG_EXPR_FIELD || cur->kind == LANG_EXPR_INDEX)) {
    if (cur->kind == LANG_EXPR_INDEX) {
      has_index = 1;
      const LangExpr *base = cur->as.index.base;
      uint32_t atype = 0;
      uint32_t seg = 0;
      int konst = 0;
      if (!invalid && base != NULL && base->type != NULL &&
          lower_type(F->L, base->type, &atype) == 0 &&
          atype < F->L->irm->n_types &&
          F->L->irm->types[atype].kind == LIR_T_ARRAY &&
          cur->as.index.index != NULL &&
          cur->as.index.index->kind == LANG_EXPR_INT) {
        uint64_t v = cur->as.index.index->as.int_lit.value;
        if (F->L->irm->types[atype].len >= 0 &&
            v < (uint64_t)F->L->irm->types[atype].len) {
          seg = LIR_PATH_ARRAY_FLAG | (uint32_t)v;
          konst = 1;
        }
      }
      if (!konst || n >= LIR_MAX_FIELD_PATH) {
        invalid = 1;
        n = 0;
      } else {
        rev[n++] = seg;
      }
      cur = base;
      continue;
    }
    const LangExpr *base = cur->as.field.base;
    if (!invalid) {
      uint32_t stype = 0;
      if (base == NULL || base->type == NULL ||
          lower_type(F->L, base->type, &stype) != 0 ||
          stype >= F->L->irm->n_types ||
          F->L->irm->types[stype].kind != LIR_T_STRUCT ||
          n >= LIR_MAX_FIELD_PATH) {
        invalid = 1;
        n = 0;
      } else {
        int fi = ir_field_index(F->L->irm, stype, cur->as.field.field);
        if (fi < 0) {
          invalid = 1;
          n = 0;
        } else {
          rev[n++] = (uint32_t)fi;
        }
      }
    }
    cur = base;
  }
  if (cur == NULL || cur->kind != LANG_EXPR_IDENT) {
    return 0;
  }
  uint32_t slot = 0;
  if (!fn_find_local(F, cur->as.ident.name, &slot)) {
    return 0;
  }
  out->slot = slot;
  out->has_index = has_index;
  out->invalid_path = invalid;
  if (!invalid) {
    for (size_t i = 0; i < n; i++) {
      out->path[i] = rev[n - 1u - i];
    }
    out->n = n;
  }
  *out_found = 1;
  return 0;
}

static int fn_path_has_own_drop(FnLower *F, uint32_t root_type,
                                const uint32_t *path, size_t len) {
  if (find_drop_item_for_ir_type(F->L, root_type) != NULL) {
    return 1;
  }
  uint32_t cur = root_type;
  for (size_t i = 0; i < len; i++) {
    uint32_t seg = path[i];
    if (LIR_PATH_IS_ARRAY(seg)) {
      if (cur >= F->L->irm->n_types ||
          F->L->irm->types[cur].kind != LIR_T_ARRAY) {
        return 1;
      }
      cur = F->L->irm->types[cur].elem;
    } else {
      if (cur >= F->L->irm->n_types ||
          F->L->irm->types[cur].kind != LIR_T_STRUCT ||
          seg >= F->L->irm->types[cur].n_fields) {
        return 1;
      }
      cur = F->L->irm->types[cur].fields[seg].type;
    }
    if (i + 1u < len && find_drop_item_for_ir_type(F->L, cur) != NULL) {
      return 1;
    }
  }
  return 0;
}

static int fn_resolve_state_path(FnLower *F, const DropEntry *d,
                                 const uint32_t *path, size_t len,
                                 const DropFlagState **out_state,
                                 DropIndex *idxs, uint32_t *out_nidxs) {
  *out_state = NULL;
  if (out_nidxs != NULL) {
    *out_nidxs = 0;
  }
  if (d == NULL || d->state == NULL) {
    return 0;
  }
  const DropFlagState *st = d->state;
  uint32_t count = 0;
  for (size_t i = 0; i < len; i++) {
    uint32_t seg = path[i];
    if (st->type >= F->L->irm->n_types) {
      return 0;
    }
    const LangIrType *t = &F->L->irm->types[st->type];
    if (LIR_PATH_IS_ARRAY(seg)) {
      if (t->kind != LIR_T_ARRAY || st->elem == NULL ||
          count >= LIR_MAX_DROP_DIMS) {
        return 0;
      }
      idxs[count].is_const = 1;
      idxs[count].value = (uint64_t)LIR_PATH_ARRAY_INDEX(seg);
      idxs[count].slot = 0;
      idxs[count].type = LIR_T_U64;
      count++;
      st = st->elem;
    } else {
      if (t->kind != LIR_T_STRUCT) {
        return 0;
      }
      const DropFlagState *child = drop_state_field_child(st, seg);
      if (child == NULL) {
        return 0;
      }
      st = child;
    }
  }
  if (st->n_dims != count) {
    fn_issue(F, SIZE_MAX, "E0000", "drop flag path depth mismatch");
    return 1;
  }
  *out_state = st;
  if (out_nidxs != NULL) {
    *out_nidxs = count;
  }
  return 0;
}

static int fn_mark_moved_expr(FnLower *F, const LangExpr *e, LangSpan span) {
  if (e == NULL) {
    return 0;
  }
  FnFieldPathInfo pi;
  int found = 0;
  if (fn_collect_field_path(F, e, &pi, &found) != 0) {
    return 1;
  }
  if (!found) {
    if (e != NULL &&
        (e->kind == LANG_EXPR_FIELD || e->kind == LANG_EXPR_INDEX ||
         (e->kind == LANG_EXPR_UNARY && e->as.unary.op == LANG_UN_MOVE &&
          e->as.unary.operand != NULL &&
          (e->as.unary.operand->kind == LANG_EXPR_FIELD ||
           e->as.unary.operand->kind == LANG_EXPR_INDEX))) &&
        pi.has_leaf_type && fn_type_needs_drop(F, pi.leaf_type)) {
      fn_issue(F, SIZE_MAX, "E0200",
               "cannot partially move a drop-typed field from a temporary or "
               "non-local aggregate; bind it to a local first");
      return 1;
    }
    return 0;
  }
  DropEntry *d = fn_find_drop_for_slot(F, pi.slot);
  if (d == NULL) {
    return 0;
  }
  if (pi.invalid_path) {
    if (pi.has_leaf_type && fn_type_needs_drop(F, pi.leaf_type)) {
      if (pi.has_index) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "moving an array element with a non-constant index is not "
                 "supported; use a constant index");
      } else {
        fn_issue(F, SIZE_MAX, "E0200",
                 "unsupported partial move path on drop-typed value");
      }
      return 1;
    }
    return 0;
  }
  if (pi.n == 0) {
    return fn_mark_slot_moved(F, pi.slot, span);
  }
  if (fn_path_has_own_drop(F, d->type, pi.path, pi.n)) {
    fn_issue(F, SIZE_MAX, "E0200",
             "partial move from a drop-typed aggregate with its own drop "
             "body is not supported; move the whole value");
    return 1;
  }
  const DropFlagState *target = NULL;
  DropIndex idxs[LIR_MAX_DROP_DIMS];
  uint32_t n_idxs = 0;
  if (fn_resolve_state_path(F, d, pi.path, pi.n, &target, idxs,
                            &n_idxs) != 0) {
    return 1;
  }
  if (target == NULL) {
    if (pi.has_leaf_type && fn_type_needs_drop(F, pi.leaf_type)) {
      fn_issue(F, SIZE_MAX, "E0200",
               "missing drop flag for moved field");
      return 1;
    }
    return 0;
  }
  return emit_state_flag_set(F, target, idxs, 0, span);
}

typedef struct MovePlaceSeg {
  int is_index;
  uint32_t field;
  const LangExpr *idx_expr;
} MovePlaceSeg;

static int expr_has_dynamic_drop_index(FnLower *F, const LangExpr *raw,
                                       int *out_has_dyn) {
  *out_has_dyn = 0;
  if (raw == NULL) {
    return 0;
  }
  const LangExpr *e = raw;
  while (e != NULL && e->kind == LANG_EXPR_UNARY &&
         (e->as.unary.op == LANG_UN_MOVE ||
          e->as.unary.op == LANG_UN_MUT)) {
    e = e->as.unary.operand;
  }
  if (e == NULL || (e->kind != LANG_EXPR_FIELD &&
                    e->kind != LANG_EXPR_INDEX)) {
    return 0;
  }
  uint32_t t = 0;
  if (e->type == NULL || lower_type(F->L, e->type, &t) != 0 ||
      !fn_type_needs_drop(F, t)) {
    return 0;
  }
  const LangExpr *cur = e;
  int dyn = 0;
  while (cur != NULL && (cur->kind == LANG_EXPR_FIELD ||
                         cur->kind == LANG_EXPR_INDEX)) {
    if (cur->kind == LANG_EXPR_INDEX) {
      const LangExpr *ix = cur->as.index.index;
      if (ix == NULL || ix->kind != LANG_EXPR_INT) {
        dyn = 1;
      }
      cur = cur->as.index.base;
    } else {
      cur = cur->as.field.base;
    }
  }
  if (cur == NULL || cur->kind != LANG_EXPR_IDENT) {
    return 0;
  }
  uint32_t slot = 0;
  if (!fn_find_local(F, cur->as.ident.name, &slot)) {
    return 0;
  }
  *out_has_dyn = dyn;
  return 1;
}

static int fn_lower_dynamic_move(FnLower *F, const LangExpr *raw,
                                 LangSpan span) {
  const LangExpr *e = raw;
  while (e != NULL && e->kind == LANG_EXPR_UNARY &&
         (e->as.unary.op == LANG_UN_MOVE ||
          e->as.unary.op == LANG_UN_MUT)) {
    e = e->as.unary.operand;
  }
  if (e == NULL) {
    return 0;
  }
  MovePlaceSeg rev[LIR_MAX_FIELD_PATH];
  size_t nrev = 0;
  const LangExpr *cur = e;
  while (cur != NULL && (cur->kind == LANG_EXPR_FIELD ||
                         cur->kind == LANG_EXPR_INDEX)) {
    if (nrev >= LIR_MAX_FIELD_PATH) {
      fn_issue(F, SIZE_MAX, "E0200", "move place path too deep");
      return 1;
    }
    MovePlaceSeg *sg = &rev[nrev++];
    memset(sg, 0, sizeof(*sg));
    if (cur->kind == LANG_EXPR_INDEX) {
      sg->is_index = 1;
      sg->idx_expr = cur->as.index.index;
      cur = cur->as.index.base;
    } else {
      const LangExpr *base = cur->as.field.base;
      uint32_t stype = 0;
      if (base == NULL || base->type == NULL ||
          lower_type(F->L, base->type, &stype) != 0 ||
          stype >= F->L->irm->n_types ||
          F->L->irm->types[stype].kind != LIR_T_STRUCT) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "field access on non-struct value");
        return 1;
      }
      int fi = ir_field_index(F->L->irm, stype, cur->as.field.field);
      if (fi < 0) {
        fn_issue(F, SIZE_MAX, "E0100", "struct has no field '%s'",
                 cur->as.field.field);
        return 1;
      }
      sg->field = (uint32_t)fi;
      cur = base;
    }
  }
  if (cur == NULL || cur->kind != LANG_EXPR_IDENT) {
    fn_issue(F, SIZE_MAX, "E0200",
             "moving an array element requires a local aggregate root");
    return 1;
  }
  uint32_t slot = 0;
  if (!fn_find_local(F, cur->as.ident.name, &slot)) {
    fn_issue(F, SIZE_MAX, "E0200",
             "cannot partially move a drop-typed field from a temporary or "
             "non-local aggregate; bind it to a local first");
    return 1;
  }
  uint32_t cur_type = F->fn->locals[slot].type;
  DropEntry *d = fn_find_drop_for_slot(F, slot);
  const DropFlagState *st = d != NULL ? d->state : NULL;
  DropIndex idxs[LIR_MAX_DROP_DIMS];
  uint32_t n_idxs = 0;
  size_t li = fn_emit(F, LIR_LOAD_LOCAL, cur_type, span);
  if (li == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[li].a = slot;
  for (size_t i = nrev; i > 0; i--) {
    const MovePlaceSeg *sg = &rev[i - 1u];
    if (cur_type >= F->L->irm->n_types) {
      fn_issue(F, SIZE_MAX, "E0000", "invalid move place type");
      return 1;
    }
    const LangIrType *t = &F->L->irm->types[cur_type];
    if (sg->is_index) {
      if (t->kind != LIR_T_ARRAY) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "indexed element move requires an array");
        return 1;
      }
      if (sg->idx_expr == NULL) {
        fn_issue(F, SIZE_MAX, "E0000", "missing array index expression");
        return 1;
      }
      uint32_t it = 0;
      if (lower_expr_type(F, sg->idx_expr, &it) != 0 ||
          !lang_ir_type_is_integer(F->L->irm, it)) {
        fn_issue(F, SIZE_MAX, "E0200", "array index must be an integer");
        return 1;
      }
      char nm[32];
      (void)snprintf(nm, sizeof(nm), "$midx%zu", i);
      uint32_t idx_slot = 0;
      if (fn_add_local(F, nm, it, &idx_slot) != 0) {
        return 1;
      }
      if (lower_expr(F, sg->idx_expr) != 0) {
        return 1;
      }
      size_t sti = fn_emit(F, LIR_STORE_LOCAL, it, sg->idx_expr->span);
      if (sti == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[sti].a = idx_slot;
      size_t lj = fn_emit(F, LIR_LOAD_LOCAL, it, sg->idx_expr->span);
      if (lj == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lj].a = idx_slot;
      if (fn_emit(F, LIR_ARRAY_GET, cur_type, span) == SIZE_MAX) {
        return 1;
      }
      if (st != NULL) {
        const LangIrType *stt = &F->L->irm->types[st->type];
        if (stt->kind == LIR_T_ARRAY && st->elem != NULL &&
            n_idxs < LIR_MAX_DROP_DIMS) {
          idxs[n_idxs].is_const = 0;
          idxs[n_idxs].value = 0;
          idxs[n_idxs].slot = idx_slot;
          idxs[n_idxs].type = it;
          n_idxs++;
          st = st->elem;
        } else {
          st = NULL;
        }
      }
      cur_type = t->elem;
    } else {
      if (t->kind != LIR_T_STRUCT || sg->field >= t->n_fields) {
        fn_issue(F, SIZE_MAX, "E0200", "field access on non-struct value");
        return 1;
      }
      size_t gi = fn_emit(F, LIR_STRUCT_GET, cur_type, span);
      if (gi == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[gi].a = sg->field;
      if (st != NULL) {
        const LangIrType *stt = &F->L->irm->types[st->type];
        if (stt->kind == LIR_T_STRUCT) {
          st = drop_state_field_child(st, sg->field);
        } else {
          st = NULL;
        }
      }
      cur_type = t->fields[sg->field].type;
    }
  }
  if (fn_type_needs_drop(F, cur_type)) {
    if (st == NULL || st->n_dims != n_idxs) {
      fn_issue(F, SIZE_MAX, "E0200",
               "missing drop flag for moved array element");
      return 1;
    }
    if (emit_state_flag_set(F, st, idxs, 0, span) != 0) {
      return 1;
    }
  }
  return 0;
}

static int lower_expr_implicit_move(FnLower *F, const LangExpr *e) {
  if (e == NULL) {
    return lower_expr(F, e);
  }
  int has_dyn = 0;
  if ((e->kind == LANG_EXPR_FIELD || e->kind == LANG_EXPR_INDEX) &&
      expr_has_dynamic_drop_index(F, e, &has_dyn) && has_dyn) {
    return fn_lower_dynamic_move(F, e, e->span);
  }
  if (lower_expr(F, e) != 0) {
    return 1;
  }
  if (e->kind == LANG_EXPR_IDENT) {
    return fn_mark_moved_expr(F, e, e->span);
  }
  if (e->kind == LANG_EXPR_FIELD || e->kind == LANG_EXPR_INDEX) {
    uint32_t t = 0;
    if (e->type != NULL && lower_type(F->L, e->type, &t) == 0 &&
        fn_type_needs_drop(F, t)) {
      return fn_mark_moved_expr(F, e, e->span);
    }
  }
  return 0;
}

/* True when evaluating `e` produces an owned temporary value rather than a
 * place (local/field/index/dereference) or an assignment result. */
static int expr_is_temp_value(const LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  switch (e->kind) {
    case LANG_EXPR_IDENT:
    case LANG_EXPR_FIELD:
    case LANG_EXPR_INDEX:
    case LANG_EXPR_ASSIGN:
      return 0;
    case LANG_EXPR_UNARY:
      return e->as.unary.op == LANG_UN_DEREF ? 0 : 1;
    default:
      return 1;
  }
}

static int fn_emit_drops_from(FnLower *F, size_t lower_bound) {
  for (size_t i = F->n_drops; i > lower_bound; i--) {
    if (fn_emit_drop_one(F, &F->drops[i - 1u], F->drops[i - 1u].span) !=
        0) {
      return 1;
    }
  }
  return 0;
}

static int fn_emit_drops_exiting_depth(FnLower *F, size_t keep_depth) {
  for (size_t i = F->n_drops; i > 0; i--) {
    if (F->drops[i - 1u].scope_depth <= keep_depth) {
      continue;
    }
    if (fn_emit_drop_one(F, &F->drops[i - 1u], F->drops[i - 1u].span) !=
        0) {
      return 1;
    }
  }
  return 0;
}

static const LoopCtx *fn_find_loop(const FnLower *F, const char *label) {
  if (label == NULL) {
    return F->n_loops > 0 ? &F->loops[F->n_loops - 1u] : NULL;
  }
  for (size_t i = F->n_loops; i > 0; i--) {
    const LoopCtx *lc = &F->loops[i - 1u];
    if (lc->label != NULL && strcmp(lc->label, label) == 0) {
      return lc;
    }
  }
  return NULL;
}

static int fn_enter_loop(FnLower *F, uint32_t break_label,
                         uint32_t continue_label, const char *label,
                         LangSpan span) {
  if (F->n_loops >= sizeof(F->loops) / sizeof(F->loops[0])) {
    fn_issue(F, SIZE_MAX, "E0000", "loop nesting too deep");
    return 1;
  }
  if (label != NULL) {
    for (size_t i = F->n_loops; i > 0; i--) {
      const char *prev = F->loops[i - 1u].label;
      if (prev != NULL && strcmp(prev, label) == 0) {
        fn_issue(F, SIZE_MAX, "E0200", "duplicate loop label '%s'", label);
        return 1;
      }
    }
  }
  (void)span;
  F->loops[F->n_loops].break_label = break_label;
  F->loops[F->n_loops].continue_label = continue_label;
  F->loops[F->n_loops].label = label;
  F->loops[F->n_loops].scope_depth = F->scope_depth;
  F->n_loops++;
  return 0;
}

static int lower_expr_type(FnLower *F, const LangExpr *e, uint32_t *out) {
  return lower_type(F->L, e->type, out);
}

/* Clear a function's local-view liveness token before a return so any view
 * whose origin is this frame traps when used after the frame is gone. */
static int fn_emit_view_token_clear(FnLower *F, LangSpan span) {
  if (!F->has_view_token) {
    return 0;
  }
  size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, span);
  if (zi == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[zi].i64 = 0;
  size_t si = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, span);
  if (si == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[si].a = F->view_token_slot;
  return 0;
}

static int emit_int_push(FnLower *F, uint32_t ptype, uint64_t value,
                         LangSpan span) {
  size_t idx;
  switch (ptype) {
    case LIR_T_I32: {
      uint32_t u = (uint32_t)value;
      int32_t s = 0;
      memcpy(&s, &u, sizeof(s));
      idx = fn_emit(F, LIR_PUSH_I32, LIR_T_I32, span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].i64 = (int64_t)s;
      }
      break;
    }
    case LIR_T_I64: {
      int64_t s = 0;
      memcpy(&s, &value, sizeof(s));
      idx = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].i64 = s;
      }
      break;
    }
    case LIR_T_U32:
      idx = fn_emit(F, LIR_PUSH_U32, LIR_T_U32, span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].u64 = (uint64_t)(uint32_t)value;
      }
      break;
    case LIR_T_U64:
      idx = fn_emit(F, LIR_PUSH_U64, LIR_T_U64, span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].u64 = value;
      }
      break;
    default:
      fn_issue(F, SIZE_MAX, "E0200",
               "integer literal has unsupported type");
      return 1;
  }
  return idx == SIZE_MAX ? 1 : 0;
}

static int emit_zero_value(FnLower *F, uint32_t ptype, LangSpan span) {
  size_t idx = SIZE_MAX;
  switch (ptype) {
    case LIR_T_BOOL:
      idx = fn_emit(F, LIR_PUSH_BOOL, LIR_T_BOOL, span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].u64 = 0;
      }
      break;
    case LIR_T_I32:
    case LIR_T_I64:
    case LIR_T_U32:
    case LIR_T_U64:
      if (emit_int_push(F, ptype, 0, span) != 0) {
        return 1;
      }
      return 0;
    case LIR_T_F64:
      idx = fn_emit(F, LIR_PUSH_F64, LIR_T_F64, span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].f64 = 0.0;
      }
      break;
    case LIR_T_STR: {
      uint32_t sidx = add_string(F->L, "", 0);
      if (sidx == LANG_IR_NO_INDEX) {
        F->failed = 1;
        return 1;
      }
      idx = fn_emit(F, LIR_PUSH_STR, LIR_T_STR, span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].a = sidx;
      }
      break;
    }
    default: {
      if (ptype < F->L->irm->n_types) {
        const LangIrType *ti = &F->L->irm->types[ptype];
        if (ti->kind == LIR_T_STRUCT) {
          for (size_t fi = 0; fi < ti->n_fields; fi++) {
            if (emit_zero_value(F, ti->fields[fi].type, span) != 0) {
              return 1;
            }
          }
          idx = fn_emit(F, LIR_STRUCT_NEW, ptype, span);
          if (idx != SIZE_MAX) {
            F->fn->instrs[idx].a = (uint32_t)ti->n_fields;
          }
          return idx == SIZE_MAX ? 1 : 0;
        }
        if (ti->kind == LIR_T_ARRAY && ti->len >= 0) {
          for (int64_t ei = 0; ei < ti->len; ei++) {
            if (emit_zero_value(F, ti->elem, span) != 0) {
              return 1;
            }
          }
          idx = fn_emit(F, LIR_ARRAY_NEW, ptype, span);
          if (idx != SIZE_MAX) {
            F->fn->instrs[idx].a = (uint32_t)ti->len;
          }
          return idx == SIZE_MAX ? 1 : 0;
        }
        if (ti->kind == LIR_T_ENUM && ti->n_variants > 0) {
          const LangIrVariant *v = &ti->variants[0];
          for (size_t pi = 0; pi < v->n_payload; pi++) {
            if (emit_zero_value(F, v->payload_types[pi], span) != 0) {
              return 1;
            }
          }
          idx = fn_emit(F, LIR_ENUM_NEW, ptype, span);
          if (idx != SIZE_MAX) {
            F->fn->instrs[idx].a = 0;
            F->fn->instrs[idx].b = (uint32_t)v->n_payload;
          }
          return idx == SIZE_MAX ? 1 : 0;
        }
      }
      fn_issue(F, SIZE_MAX, "E0200",
               "cannot default-initialize this return type");
      return 1;
    }
  }
  return idx == SIZE_MAX ? 1 : 0;
}

static int fn_contract_has_kind(const FnLower *F, const char *kw) {
  const LangItem *it = F->contract_item;
  if (it == NULL || it->kind != LANG_ITEM_FN) {
    return 0;
  }
  for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
    const char *k = it->as.fn.contracts[i].keyword;
    if (k != NULL && strcmp(k, kw) == 0) {
      return 1;
    }
  }
  return 0;
}

/* Emit a contract assertion for the bool condition currently on top of the
 * stack. Lowers to the internal contract builtin (R0004 on failure). */
static int fn_emit_contract_check(FnLower *F, LangSpan span) {
  size_t ci = fn_emit(F, LIR_CALL_BUILTIN, LIR_T_VOID, span);
  if (ci == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ci].a = (uint32_t)LIR_B_CONTRACT;
  F->fn->instrs[ci].b = 1u;
  return 0;
}

static int fn_emit_contract_clause(FnLower *F,
                                   const LangContractClause *cl) {
  if (lower_expr(F, cl->expr) != 0) {
    return 1;
  }
  return fn_emit_contract_check(F, cl->span);
}

static int fn_emit_contract_entry(FnLower *F) {
  const LangItem *it = F->contract_item;
  if (it == NULL || it->kind != LANG_ITEM_FN ||
      it->as.fn.n_contracts == 0) {
    return 0;
  }
  for (size_t i = 0; i < it->as.fn.n_contracts; i++) {
    const LangContractClause *cl = &it->as.fn.contracts[i];
    const char *kw = cl->keyword != NULL ? cl->keyword : "requires";
    if (strcmp(kw, "requires") == 0 || strcmp(kw, "invariant") == 0) {
      if (fn_emit_contract_clause(F, cl) != 0) {
        return 1;
      }
    } else if (strcmp(kw, "decreases") == 0) {
      if (lower_expr(F, cl->expr) != 0) {
        return 1;
      }
      uint32_t pt = 0;
      if (lower_type(F->L, cl->expr->type, &pt) != 0) {
        return 1;
      }
      if (emit_zero_value(F, pt, cl->span) != 0) {
        return 1;
      }
      if (fn_emit(F, LIR_GE, pt, cl->span) == SIZE_MAX) {
        return 1;
      }
      if (fn_emit_contract_check(F, cl->span) != 0) {
        return 1;
      }
    }
  }
  return 0;
}

/* Emit exit contracts (ensures and invariant) just before a return. For a
 * non-void return the value is on top of the operand stack; it is preserved
 * across the checks by using a hidden `$result` local when ensures clauses
 * exist. */
static int fn_emit_contract_exit(FnLower *F, uint32_t rt, LangSpan span) {
  const LangItem *it = F->contract_item;
  if (it == NULL || it->kind != LANG_ITEM_FN ||
      it->as.fn.n_contracts == 0) {
    return 0;
  }
  int has_ensures = fn_contract_has_kind(F, "ensures");
  int has_invariant = fn_contract_has_kind(F, "invariant");
  if (!has_ensures && !has_invariant) {
    return 0;
  }
  int stored_result = 0;
  if (has_ensures && rt != LIR_T_VOID) {
    if (!F->has_result_slot) {
      uint32_t slot = 0;
      if (fn_add_local(F, "$result", rt, &slot) != 0) {
        return 1;
      }
      F->result_slot = slot;
      F->has_result_slot = 1;
    }
    size_t si = fn_emit(F, LIR_STORE_LOCAL, rt, span);
    if (si == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[si].a = F->result_slot;
    stored_result = 1;
  }
  /* Contract expressions see only parameters (+ `result` in ensures), never
   * body locals or temporaries. */
  size_t save_entries = F->n_entries;
  LocalEntry saved_entry;
  memset(&saved_entry, 0, sizeof(saved_entry));
  int have_saved = 0;
  int pushed_result = 0;
  F->n_entries = F->fn->n_params;
  int rc = 0;
  for (size_t pass = 0; pass < 2 && rc == 0; pass++) {
    if (pass == 1 && has_ensures && rt != LIR_T_VOID) {
      if (save_entries > F->fn->n_params) {
        saved_entry = F->entries[F->fn->n_params];
        have_saved = 1;
      }
      if (fn_push_entry(F, "result", F->result_slot) != 0) {
        F->n_entries = save_entries;
        return 1;
      }
      pushed_result = 1;
    }
    for (size_t i = 0; i < it->as.fn.n_contracts && rc == 0; i++) {
      const LangContractClause *cl = &it->as.fn.contracts[i];
      const char *kw = cl->keyword != NULL ? cl->keyword : "requires";
      if (pass == 0 && strcmp(kw, "invariant") == 0) {
        if (fn_emit_contract_clause(F, cl) != 0) {
          rc = 1;
        }
      } else if (pass == 1 && strcmp(kw, "ensures") == 0) {
        if (fn_emit_contract_clause(F, cl) != 0) {
          rc = 1;
        }
      }
    }
  }
  (void)pushed_result;
  F->n_entries = save_entries;
  if (have_saved) {
    F->entries[F->fn->n_params] = saved_entry;
  }
  if (rc != 0) {
    return rc;
  }
  if (stored_result) {
    size_t li = fn_emit(F, LIR_LOAD_LOCAL, rt, span);
    if (li == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[li].a = F->result_slot;
  }
  return 0;
}

static int lower_ident_load(FnLower *F, const char *name,
                            const LangType *value_type, LangSpan span) {
  uint32_t slot = 0;
  if (fn_find_local(F, name, &slot)) {
    uint32_t t = F->fn->locals[slot].type;
    size_t idx = fn_emit(F, LIR_LOAD_LOCAL, t, span);
    if (idx != SIZE_MAX) {
      F->fn->instrs[idx].a = slot;
    }
    return idx == SIZE_MAX ? 1 : 0;
  }
  uint32_t gidx = 0;
  if (fn_find_global(F->L, name, &gidx)) {
    uint32_t t = F->L->irm->globals[gidx].type;
    size_t idx = fn_emit(F, LIR_LOAD_GLOBAL, t, span);
    if (idx != SIZE_MAX) {
      F->fn->instrs[idx].a = gidx;
    }
    return idx == SIZE_MAX ? 1 : 0;
  }
  const LangItem *ci = mod_find_item(F->L->mod, LANG_ITEM_CONST, name);
  if (ci != NULL) {
    if (F->const_depth >= MAX_IR_DEPTH) {
      fn_issue(F, SIZE_MAX, "E0200", "constant expression nesting too deep");
      return 1;
    }
    F->const_depth++;
    F->skip_locals++;
    int rc = lower_expr(F, ci->as.const_decl.init);
    F->skip_locals--;
    F->const_depth--;
    return rc;
  }
  const LangItem *fi = mod_find_item(F->L->mod, LANG_ITEM_FN, name);
  if (fi != NULL) {
    if (fi->n_generics > 0) {
      fn_issue(F, SIZE_MAX, "E0200",
               "generic function '%s' cannot be used as a function value",
               name);
      return 1;
    }
    if (value_type == NULL || value_type->kind != LANG_TYPE_FN) {
      fn_issue(F, SIZE_MAX, "E0200",
               "function '%s' used as a value requires a function type",
               name);
      return 1;
    }
    uint32_t fidx = 0;
    if (!find_func_index(F->L, name, &fidx)) {
      fn_issue(F, SIZE_MAX, "E0100", "unresolved function '%s'", name);
      return 1;
    }
    uint32_t ftype = 0;
    if (lower_type(F->L, value_type, &ftype) != 0) {
      return 1;
    }
    size_t idx = fn_emit(F, LIR_FN_ADDR, ftype, span);
    if (idx != SIZE_MAX) {
      F->fn->instrs[idx].a = fidx;
    }
    return idx == SIZE_MAX ? 1 : 0;
  }
  const LangItem *ex = mod_find_item(F->L->mod, LANG_ITEM_EXTERN, name);
  if (ex != NULL) {
    fn_issue(F, SIZE_MAX, "E0200",
             "extern function '%s' cannot be used as a function value",
             name);
    return 1;
  }
  fn_issue(F, SIZE_MAX, "E0100", "unresolved name '%s'", name);
  return 1;
}

static int block_always_exits(const LangBlock *blk);

static int stmt_always_exits(const LangStmt *st) {
  if (st == NULL) {
    return 0;
  }
  switch (st->kind) {
    case LANG_STMT_RETURN:
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      return 1;
    case LANG_STMT_IF: {
      if (!block_always_exits(st->as.if_stmt.then_block)) {
        return 0;
      }
      if (st->as.if_stmt.else_if != NULL) {
        return stmt_always_exits(st->as.if_stmt.else_if);
      }
      return st->as.if_stmt.else_block != NULL &&
             block_always_exits(st->as.if_stmt.else_block);
    }
    case LANG_STMT_MATCH: {
      if (st->as.match_stmt.n_arms == 0) {
        return 0;
      }
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        if (arm->block == NULL || !block_always_exits(arm->block)) {
          return 0;
        }
      }
      return 1;
    }
    case LANG_STMT_UNCHECKED:
      return block_always_exits(st->as.unchecked_stmt.body);
    default:
      return 0;
  }
}

static int block_always_exits(const LangBlock *blk) {
  if (blk == NULL) {
    return 0;
  }
  for (size_t i = 0; i < blk->count; i++) {
    if (stmt_always_exits(blk->stmts[i])) {
      return 1;
    }
  }
  return 0;
}

static int lower_block(FnLower *F, const LangBlock *blk) {
  if (blk == NULL) {
    return 1;
  }
  size_t save_entries = F->n_entries;
  size_t save_defers = F->n_defers;
  size_t save_drops = F->n_drops;
  int exits = block_always_exits(blk);
  F->scope_depth++;
  int rc = 0;
  for (size_t i = 0; i < blk->count; i++) {
    if (lower_stmt(F, blk->stmts[i]) != 0) {
      rc = 1;
      break;
    }
  }
  /* Normal fallthrough exits this block: defers LIFO, then drops LIFO. */
  if (rc == 0 && !exits) {
    if (fn_emit_defers_from(F, save_defers) != 0 ||
        fn_emit_drops_from(F, save_drops) != 0) {
      rc = 1;
    }
  }
  F->scope_depth--;
  F->n_defers = save_defers;
  F->n_drops = save_drops;
  F->n_entries = save_entries;
  return rc;
}


/* ---------------------------------------------------------------------- */
/* Concurrency builtins and structured scope lowering                     */
/* ---------------------------------------------------------------------- */

static int ir_grow_funcs(Lower *L, FnLower *F, size_t extra) {
  LangIrModule *m = L->irm;
  if (m->n_funcs + extra <= m->cap_funcs) {
    return 0;
  }
  size_t nc = m->cap_funcs == 0 ? 16u : m->cap_funcs;
  while (nc < m->n_funcs + extra) {
    nc *= 2u;
  }
  LangIrFunction *grown =
      (LangIrFunction *)realloc(m->funcs, nc * sizeof(LangIrFunction));
  if (grown == NULL) {
    mod_issue(L, "E0000", "out of memory adding runtime extern");
    return 1;
  }
  m->funcs = grown;
  m->cap_funcs = nc;
  if (F != NULL && F->fn != NULL && F->fidx < m->n_funcs) {
    F->fn = &m->funcs[F->fidx];
  }
  return 0;
}

static int ir_ensure_extern(FnLower *F, const char *name, uint32_t ret,
                            const uint32_t *params, size_t n_params,
                            uint32_t *out_idx) {
  Lower *L = F->L;
  LangIrModule *m = L->irm;
  for (size_t i = 0; i < m->n_funcs; i++) {
    if (m->funcs[i].is_extern && m->funcs[i].name != NULL &&
        strcmp(m->funcs[i].name, name) == 0) {
      *out_idx = (uint32_t)i;
      return 0;
    }
  }
  if (m->n_funcs >= 4096u) {
    mod_issue(L, "E0000", "too many runtime externs");
    return 1;
  }
  if (ir_grow_funcs(L, F, 1u) != 0) {
    return 1;
  }
  LangIrFunction *fn = &m->funcs[m->n_funcs];
  memset(fn, 0, sizeof(*fn));
  fn->name = ir_strdup(name);
  if (fn->name == NULL) {
    mod_issue(L, "E0000", "out of memory adding runtime extern");
    return 1;
  }
  fn->is_extern = 1;
  fn->ret_type = ret;
  if (n_params > 0) {
    fn->param_types = (uint32_t *)calloc(n_params, sizeof(uint32_t));
    if (fn->param_types == NULL) {
      mod_issue(L, "E0000", "out of memory adding runtime extern params");
      return 1;
    }
    memcpy(fn->param_types, params, n_params * sizeof(uint32_t));
    fn->n_params = n_params;
  }
  *out_idx = (uint32_t)m->n_funcs;
  m->n_funcs++;
  return 0;
}

static int ir_call_extern(FnLower *F, const char *name, uint32_t ret,
                          const uint32_t *params, size_t n_params,
                          LangSpan span) {
  uint32_t idx = 0;
  if (ir_ensure_extern(F, name, ret, params, n_params, &idx) != 0) {
    F->failed = 1;
    return 1;
  }
  size_t ci = fn_emit(F, LIR_CALL, ret, span);
  if (ci == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ci].a = idx;
  F->fn->instrs[ci].b = (uint32_t)n_params;
  return 0;
}

static LangTypeKind ir_lang_kind_for_cast(const LangType *t) {
  if (t == NULL) {
    return LANG_TYPE_I64;
  }
  LangBuiltinGeneric bg = LANG_BG_NONE;
  if (lang_type_is_builtin_generic(t, &bg)) {
    return LANG_TYPE_I64;
  }
  switch (t->kind) {
    case LANG_TYPE_BOOL:
      return LANG_TYPE_BOOL;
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
      return t->kind;
    default:
      return LANG_TYPE_I64;
  }
}

static int ir_cast_top(FnLower *F, const LangType *src_lang, uint32_t want_ir,
                       LangTypeKind want_kind, LangSpan span) {
  uint32_t src_ir = 0;
  if (src_lang != NULL && !lang_type_is_builtin_generic(src_lang, NULL)) {
    if (lower_type(F->L, src_lang, &src_ir) != 0) {
      return 1;
    }
  } else {
    src_ir = LIR_T_I64;
  }
  if (src_ir == want_ir) {
    return 0;
  }
  size_t ci = fn_emit(F, LIR_CAST, want_ir, span);
  if (ci == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ci].a = (uint32_t)want_kind;
  F->fn->instrs[ci].b = (uint32_t)ir_lang_kind_for_cast(src_lang) |
                        (uint32_t)LANG_IR_CAST_UNCHECKED;
  return 0;
}

static int ir_cast_i64_to(FnLower *F, const LangType *target_t,
                         uint32_t target_ir, LangSpan span) {
  if (target_ir == LIR_T_I64) {
    return 0;
  }
  size_t ci = fn_emit(F, LIR_CAST, target_ir, span);
  if (ci == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ci].a = (uint32_t)ir_lang_kind_for_cast(target_t);
  F->fn->instrs[ci].b = (uint32_t)LANG_TYPE_I64 |
                        (uint32_t)LANG_IR_CAST_UNCHECKED;
  return 0;
}

static LangTypeKind ir_kind_for_ir(const LangIrModule *m, uint32_t ir) {
  if (m == NULL || ir >= m->n_types) {
    return LANG_TYPE_I64;
  }
  switch (m->types[ir].kind) {
    case LIR_T_BOOL:
      return LANG_TYPE_BOOL;
    case LIR_T_I32:
      return LANG_TYPE_I32;
    case LIR_T_I64:
      return LANG_TYPE_I64;
    case LIR_T_U32:
      return LANG_TYPE_U32;
    case LIR_T_U64:
      return LANG_TYPE_U64;
    case LIR_T_F64:
      return LANG_TYPE_F64;
    default:
      return LANG_TYPE_I64;
  }
}

static int ir_cast_ir(FnLower *F, uint32_t from_ir, uint32_t to_ir,
                      LangTypeKind from_kind, LangTypeKind to_kind,
                      LangSpan span) {
  if (from_ir == to_ir) {
    return 0;
  }
  size_t ci = fn_emit(F, LIR_CAST, to_ir, span);
  if (ci == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ci].a = (uint32_t)to_kind;
  F->fn->instrs[ci].b = (uint32_t)from_kind |
                        (uint32_t)LANG_IR_CAST_UNCHECKED;
  return 0;
}

static int ir_lower_arg_ir(FnLower *F, const LangExpr *e, uint32_t want_ir,
                           LangTypeKind want_kind) {
  if (lower_expr(F, e) != 0) {
    return 1;
  }
  return ir_cast_top(F, e->type, want_ir, want_kind, e->span);
}

static int ir_emit_status_bool(FnLower *F, LangSpan span) {
  /* status in I64 on stack -> bool (status == 0) */
  size_t z = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, span);
  if (z == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[z].i64 = 0;
  return fn_emit(F, LIR_EQ, LIR_T_I64, span) == SIZE_MAX ? 1 : 0;
}

static int ir_find_local_slot(FnLower *F, const char *name, uint32_t *out) {
  if (name == NULL) {
    return 0;
  }
  for (size_t i = F->n_entries; i > 0; i--) {
    if (F->entries[i - 1u].name != NULL &&
        strcmp(F->entries[i - 1u].name, name) == 0) {
      *out = F->entries[i - 1u].slot;
      return 1;
    }
  }
  return 0;
}

static int ir_lower_boxed_recv(FnLower *F, const LangExpr *e, int timed) {
  const LangExpr *ch = e->as.call.args[0];
  LangType *result_t = e->type; /* bool for these builtins */
  (void)result_t;
  size_t out_idx = timed ? 2u : 1u;
  const LangExpr *out = e->as.call.args[out_idx];
  if (out->kind != LANG_EXPR_IDENT) {
    fn_issue(F, SIZE_MAX, "E0200", "receive output must be a variable");
    return 1;
  }
  uint32_t target_slot = 0;
  if (!ir_find_local_slot(F, out->as.ident.name, &target_slot)) {
    fn_issue(F, SIZE_MAX, "E0200",
             "receive output variable '%s' is not a local",
             out->as.ident.name);
    return 1;
  }
  LangType *elem = out->type;
  uint32_t elem_ir = 0;
  if (elem == NULL || lower_type(F->L, elem, &elem_ir) != 0) {
    fn_issue(F, SIZE_MAX, "E0200", "receive destination has unknown type");
    return 1;
  }
  uint32_t box_slot = 0;
  uint32_t ok_slot = 0;
  if (fn_add_local(F, "$recv_box", LIR_T_I64, &box_slot) != 0 ||
      fn_add_local(F, "$recv_ok", LIR_T_BOOL, &ok_slot) != 0) {
    return 1;
  }
  if (ir_lower_arg_ir(F, ch, LIR_T_I64, LANG_TYPE_I64) != 0) {
    return 1;
  }
  if (timed) {
    if (ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64, LANG_TYPE_I64) != 0) {
      return 1;
    }
  }
  const char *boxfn = timed ? "__lang_chan_recv_timeout_box"
                            : "__lang_chan_try_recv_box";
  uint32_t params2[2] = {LIR_T_I64, LIR_T_I64};
  if (ir_call_extern(F, boxfn, LIR_T_I64, params2, timed ? 2u : 1u,
                     e->span) != 0) {
    return 1;
  }
  /* DUP; STORE box_slot (leaves box on stack) */
  if (fn_emit(F, LIR_DUP, LIR_T_I64, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t sb = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (sb == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sb].a = box_slot;
  /* box_ok(box) -> I64; cast to bool */
  uint32_t params1[1] = {LIR_T_I64};
  if (ir_call_extern(F, "__lang_chan_box_ok", LIR_T_I64, params1, 1u,
                     e->span) != 0) {
    return 1;
  }
  size_t bc = fn_emit(F, LIR_CAST, LIR_T_BOOL, e->span);
  if (bc == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[bc].a = LANG_TYPE_BOOL;
  F->fn->instrs[bc].b = LANG_TYPE_I64 | LANG_IR_CAST_UNCHECKED;
  if (fn_emit(F, LIR_DUP, LIR_T_BOOL, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t so = fn_emit(F, LIR_STORE_LOCAL, LIR_T_BOOL, e->span);
  if (so == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[so].a = ok_slot;
  uint32_t skip = fn_new_label(F);
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, e->span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = skip;
  /* true branch: load box, get value, cast, store target */
  size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lb == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lb].a = box_slot;
  if (ir_call_extern(F, "__lang_chan_box_value", LIR_T_I64, params1, 1u,
                     e->span) != 0) {
    return 1;
  }
  if (ir_cast_i64_to(F, elem, elem_ir, e->span) != 0) {
    return 1;
  }
  size_t st = fn_emit(F, LIR_STORE_LOCAL, elem_ir, e->span);
  if (st == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st].a = target_slot;
  size_t lsk = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (lsk == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lsk].a = skip;
  /* free box */
  size_t lb2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lb2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lb2].a = box_slot;
  if (ir_call_extern(F, "__lang_chan_box_free", LIR_T_VOID, params1, 1u,
                     e->span) != 0) {
    return 1;
  }
  /* load saved ok result */
  size_t lo = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_BOOL, e->span);
  if (lo == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lo].a = ok_slot;
  return 0;
}

/* Scan statements/expressions for spawn sites belonging to the current
 * lexical scope (do not descend into nested scope statement bodies). */
static int scan_collect_spawns_expr(const LangExpr *e, const LangExpr ***arr,
                                    size_t *n, size_t *cap);
static int scan_collect_spawns_block(const LangBlock *b, const LangExpr ***arr,
                                     size_t *n, size_t *cap);

static int scan_push_spawn(const LangExpr *e, const LangExpr ***arr, size_t *n,
                           size_t *cap) {
  if (*n == *cap) {
    size_t nc = *cap == 0 ? 8u : (*cap * 2u);
    const LangExpr **grown =
        (const LangExpr **)realloc(*arr, nc * sizeof(*grown));
    if (grown == NULL) {
      return 1;
    }
    *arr = grown;
    *cap = nc;
  }
  (*arr)[(*n)++] = e;
  return 0;
}

static int scan_collect_spawns_stmt(const LangStmt *st, const LangExpr ***arr,
                                    size_t *n, size_t *cap) {
  if (st == NULL) {
    return 0;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      return scan_collect_spawns_expr(st->as.local.init, arr, n, cap);
    case LANG_STMT_EXPR:
      return scan_collect_spawns_expr(st->as.expr_stmt.expr, arr, n, cap);
    case LANG_STMT_IF:
      if (scan_collect_spawns_expr(st->as.if_stmt.cond, arr, n, cap) != 0) {
        return 1;
      }
      if (scan_collect_spawns_block(st->as.if_stmt.then_block, arr, n, cap) !=
          0) {
        return 1;
      }
      if (scan_collect_spawns_stmt(st->as.if_stmt.else_if, arr, n, cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_block(st->as.if_stmt.else_block, arr, n, cap);
    case LANG_STMT_WHILE:
      if (scan_collect_spawns_expr(st->as.while_stmt.cond, arr, n, cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_block(st->as.while_stmt.body, arr, n, cap);
    case LANG_STMT_FOR:
      if (scan_collect_spawns_expr(st->as.for_stmt.iter, arr, n, cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_block(st->as.for_stmt.body, arr, n, cap);
    case LANG_STMT_LOOP:
      return scan_collect_spawns_block(st->as.loop_stmt.body, arr, n, cap);
    case LANG_STMT_RETURN:
      return scan_collect_spawns_expr(st->as.return_stmt.value, arr, n, cap);
    case LANG_STMT_MATCH: {
      if (scan_collect_spawns_expr(st->as.match_stmt.scrutinee, arr, n,
                                   cap) != 0) {
        return 1;
      }
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        if (scan_collect_spawns_expr(arm->guard, arr, n, cap) != 0 ||
            scan_collect_spawns_block(arm->block, arr, n, cap) != 0 ||
            scan_collect_spawns_expr(arm->expr, arr, n, cap) != 0) {
          return 1;
        }
      }
      return 0;
    }
    case LANG_STMT_UNCHECKED:
      if (scan_collect_spawns_expr(st->as.unchecked_stmt.requires, arr, n,
                                   cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_block(st->as.unchecked_stmt.body, arr, n, cap);
    case LANG_STMT_SCOPE:
    case LANG_STMT_DEFER:
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      return 0;
  }
  return 0;
}

static int scan_collect_spawns_block(const LangBlock *b, const LangExpr ***arr,
                                     size_t *n, size_t *cap) {
  if (b == NULL) {
    return 0;
  }
  for (size_t i = 0; i < b->count; i++) {
    if (scan_collect_spawns_stmt(b->stmts[i], arr, n, cap) != 0) {
      return 1;
    }
  }
  return 0;
}

static int scan_collect_spawns_expr(const LangExpr *e, const LangExpr ***arr,
                                    size_t *n, size_t *cap) {
  if (e == NULL) {
    return 0;
  }
  switch (e->kind) {
    case LANG_EXPR_SPAWN:
      if (scan_push_spawn(e, arr, n, cap) != 0) {
        return 1;
      }
      if (scan_collect_spawns_expr(e->as.spawn.delay, arr, n, cap) != 0) {
        return 1;
      }
      if (e->as.spawn.call != NULL) {
        return scan_collect_spawns_expr(e->as.spawn.call, arr, n, cap);
      }
      return 0;
    case LANG_EXPR_TIMER:
      if (scan_push_spawn(e, arr, n, cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_expr(e->as.timer.call, arr, n, cap);
    case LANG_EXPR_UNARY:
      return scan_collect_spawns_expr(e->as.unary.operand, arr, n, cap);
    case LANG_EXPR_BINARY:
      if (scan_collect_spawns_expr(e->as.binary.lhs, arr, n, cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_expr(e->as.binary.rhs, arr, n, cap);
    case LANG_EXPR_ASSIGN:
      if (scan_collect_spawns_expr(e->as.assign.target, arr, n, cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_expr(e->as.assign.value, arr, n, cap);
    case LANG_EXPR_CALL:
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        if (scan_collect_spawns_expr(e->as.call.args[i], arr, n, cap) != 0) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_INDEX:
      if (scan_collect_spawns_expr(e->as.index.base, arr, n, cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_expr(e->as.index.index, arr, n, cap);
    case LANG_EXPR_FIELD:
      return scan_collect_spawns_expr(e->as.field.base, arr, n, cap);
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (scan_collect_spawns_expr(e->as.array.elems[i], arr, n, cap) != 0) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        if (scan_collect_spawns_expr(e->as.tuple.elems[i], arr, n, cap) != 0) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_BLOCK:
      return scan_collect_spawns_block(e->as.block.block, arr, n, cap);
    case LANG_EXPR_CAST:
      return scan_collect_spawns_expr(e->as.cast.operand, arr, n, cap);
    case LANG_EXPR_TRY:
      return scan_collect_spawns_expr(e->as.try_expr.operand, arr, n, cap);
    case LANG_EXPR_COALESCE:
      if (scan_collect_spawns_expr(e->as.coalesce.lhs, arr, n, cap) != 0) {
        return 1;
      }
      return scan_collect_spawns_expr(e->as.coalesce.rhs, arr, n, cap);
    default:
      return 0;
  }
}

static int fn_emit_scope_joins(FnLower *F, ScopeCtx *sc) {
  uint32_t params[1] = {LIR_T_I64};
  for (size_t i = sc->n_sites; i > 0; i--) {
    ScopeSite *site = &sc->sites[i - 1u];
    uint32_t skip = fn_new_label(F);
    size_t ld = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, (LangSpan){0});
    if (ld == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ld].a = site->slot;
    size_t z = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, (LangSpan){0});
    if (z == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[z].i64 = 0;
    if (fn_emit(F, LIR_EQ, LIR_T_I64, (LangSpan){0}) == SIZE_MAX) {
      return 1;
    }
    size_t jz = fn_emit(F, LIR_JNZ, LIR_T_BOOL, (LangSpan){0});
    if (jz == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[jz].a = skip;
    size_t ld2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, (LangSpan){0});
    if (ld2 == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ld2].a = site->slot;
    if (site->kind == 1) {
      if (ir_call_extern(F, "__lang_timer_scope_close", LIR_T_I64, params,
                         1u, (LangSpan){0}) != 0) {
        return 1;
      }
    } else {
      uint32_t boxp[2] = {LIR_T_I64, LIR_T_I64};
      size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, (LangSpan){0});
      if (zi == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[zi].i64 = 0;
      if (ir_call_extern(F, "__lang_box_get", LIR_T_I64, boxp, 2u,
                         (LangSpan){0}) != 0) {
        return 1;
      }
      if (ir_call_extern(F, "lang_rt_task_join", LIR_T_I64, params, 1u,
                         (LangSpan){0}) != 0) {
        return 1;
      }
    }
    if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, (LangSpan){0}) == SIZE_MAX) {
      return 1;
    }
    size_t lsk = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, (LangSpan){0});
    if (lsk == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lsk].a = skip;
  }
  return 0;
}

static int fn_emit_scopes_exiting_depth(FnLower *F, size_t keep_depth) {
  for (size_t si = F->n_scopes; si > 0; si--) {
    ScopeCtx *sc = &F->scopes[si - 1u];
    if (sc->depth + 1u <= keep_depth) {
      continue;
    }
    if (fn_emit_scope_joins(F, sc) != 0) {
      return 1;
    }
  }
  return 0;
}

static int fn_has_active_scope(const FnLower *F) {
  return F->n_scopes > 0;
}

static int lower_scope_stmt(FnLower *F, const LangStmt *st) {
  if (F->n_scopes >= 64u) {
    fn_issue(F, SIZE_MAX, "E0000", "scope nesting too deep");
    return 1;
  }
  const LangExpr **spawns = NULL;
  size_t n_spawns = 0;
  size_t cap_spawns = 0;
  if (scan_collect_spawns_block(st->as.scope_stmt.body, &spawns, &n_spawns,
                                &cap_spawns) != 0) {
    free(spawns);
    fn_issue(F, SIZE_MAX, "E0000", "out of memory scanning scope");
    return 1;
  }
  ScopeCtx *sc = &F->scopes[F->n_scopes];
  memset(sc, 0, sizeof(*sc));
  sc->depth = F->scope_depth;
  if (n_spawns > 0) {
    sc->sites = (ScopeSite *)calloc(n_spawns, sizeof(ScopeSite));
    if (sc->sites == NULL) {
      free(spawns);
      fn_issue(F, SIZE_MAX, "E0000", "out of memory recording scope tasks");
      return 1;
    }
  }
  for (size_t i = 0; i < n_spawns; i++) {
    uint32_t slot = 0;
    uint32_t scratch = 0;
    if (fn_add_local(F, "$scope_task", LIR_T_I64, &slot) != 0 ||
        fn_add_local(F, "$scope_newtask", LIR_T_I64, &scratch) != 0) {
      free(spawns);
      return 1;
    }
    sc->sites[i].expr = spawns[i];
    sc->sites[i].kind = spawns[i]->kind == LANG_EXPR_TIMER ? 1 : 0;
    sc->sites[i].slot = slot;
    sc->sites[i].scratch = scratch;
    sc->n_sites = i + 1u;
    size_t z = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, st->span);
    if (z == SIZE_MAX) {
      free(spawns);
      return 1;
    }
    F->fn->instrs[z].i64 = 0;
    size_t sset = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, st->span);
    if (sset == SIZE_MAX) {
      free(spawns);
      return 1;
    }
    F->fn->instrs[sset].a = slot;
  }
  free(spawns);
  F->n_scopes++;
  int rc = lower_block(F, st->as.scope_stmt.body);
  if (rc == 0) {
    rc = fn_emit_scope_joins(F, sc);
  }
  F->n_scopes--;
  free(sc->sites);
  sc->sites = NULL;
  sc->n_sites = 0;
  sc->cap_sites = 0;
  return rc;
}

static int ir_task_result_transferable(const LangIrModule *m, uint32_t t) {
  if (m == NULL || t >= m->n_types) {
    return 0;
  }
  switch (m->types[t].kind) {
    case LIR_T_BOOL:
    case LIR_T_I32:
    case LIR_T_I64:
    case LIR_T_U32:
    case LIR_T_U64:
    case LIR_T_STR:
    case LIR_T_ARRAY:
    case LIR_T_STRUCT:
    case LIR_T_ENUM:
      return 1;
    default:
      return 0;
  }
}

static int spawn_ensure_externs(FnLower *F) {
  uint32_t p1[1] = {LIR_T_I64};
  uint32_t p2[2] = {LIR_T_I64, LIR_T_I64};
  uint32_t p3[3] = {LIR_T_I64, LIR_T_I64, LIR_T_I64};
  uint32_t u2[2] = {LIR_T_U64, LIR_T_U64};
  uint32_t idx = 0;
  if (ir_ensure_extern(F, "__lang_box_new", LIR_T_I64, p1, 1u, &idx) != 0 ||
      ir_ensure_extern(F, "__lang_box_get", LIR_T_I64, p2, 2u, &idx) != 0 ||
      ir_ensure_extern(F, "__lang_box_set", LIR_T_I64, p3, 3u, &idx) != 0 ||
      ir_ensure_extern(F, "__lang_chan_send_i64", LIR_T_I64, p2, 2u, &idx) !=
          0 ||
      ir_ensure_extern(F, "lang_rt_chan_create_typed", LIR_T_I64, u2, 2u,
                       &idx) != 0 ||
      ir_ensure_extern(F, "lang_rt_task_spawn", LIR_T_I64, u2, 2u, &idx) !=
          0 ||
      ir_ensure_extern(F, "lang_rt_task_join", LIR_T_I64, p1, 1u, &idx) !=
          0) {
    return 1;
  }
  return 0;
}

/* Build a synthetic thunk `void thunk(void *box)` that unpacks the boxed
 * spawn arguments (slots 2..2+n-1), calls the target, and transfers a scalar
 * result into the box's result channel (slot 1). */
static int make_spawn_thunk(FnLower *F, uint32_t target_idx, size_t nargs,
                            LangSpan span, uint32_t *out_idx) {
  LangIrModule *m = F->L->irm;
  uint32_t target_ret = m->funcs[target_idx].ret_type;
  if (ir_grow_funcs(F->L, F, 1u) != 0) {
    return 1;
  }
  uint32_t tidx = (uint32_t)m->n_funcs;
  char nm[64];
  (void)snprintf(nm, sizeof(nm), "__lang_spawn_thunk_%u", (unsigned)tidx);
  LangIrFunction *tf = &m->funcs[m->n_funcs];
  memset(tf, 0, sizeof(*tf));
  tf->name = ir_strdup(nm);
  if (tf->name == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "out of memory adding spawn thunk");
    return 1;
  }
  tf->is_extern = 0;
  tf->ret_type = LIR_T_VOID;
  tf->decl_line = span.line;
  tf->n_params = 1;
  tf->param_types = (uint32_t *)calloc(1, sizeof(uint32_t));
  tf->locals = (LangIrLocal *)calloc(1, sizeof(LangIrLocal));
  if (tf->param_types == NULL || tf->locals == NULL) {
    free(tf->name);
    free(tf->param_types);
    free(tf->locals);
    memset(tf, 0, sizeof(*tf));
    fn_issue(F, SIZE_MAX, "E0000", "out of memory adding spawn thunk");
    return 1;
  }
  tf->param_types[0] = LIR_T_I64;
  tf->locals[0].name = ir_strdup("$box");
  tf->locals[0].type = LIR_T_I64;
  tf->n_locals = 1;
  if (tf->locals[0].name == NULL) {
    free(tf->name);
    free(tf->param_types);
    free(tf->locals);
    memset(tf, 0, sizeof(*tf));
    fn_issue(F, SIZE_MAX, "E0000", "out of memory adding spawn thunk");
    return 1;
  }
  m->n_funcs++;
  *out_idx = tidx;
  FnLower T;
  memset(&T, 0, sizeof(T));
  T.L = F->L;
  T.fn = tf;
  T.fidx = tidx;
  uint32_t boxp[2] = {LIR_T_I64, LIR_T_I64};
  int transfer = ir_task_result_transferable(m, target_ret);
  if (transfer) {
    /* Push result channel handle; it stays below the target args. */
    size_t ld = fn_emit(&T, LIR_LOAD_LOCAL, LIR_T_I64, span);
    if (ld == SIZE_MAX) {
      return 1;
    }
    T.fn->instrs[ld].a = 0;
    size_t zi = fn_emit(&T, LIR_PUSH_I64, LIR_T_I64, span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    T.fn->instrs[zi].i64 = 1;
    if (ir_call_extern(&T, "__lang_box_get", LIR_T_I64, boxp, 2u, span) !=
        0) {
      return 1;
    }
  }
  for (size_t i = 0; i < nargs; i++) {
    size_t ld = fn_emit(&T, LIR_LOAD_LOCAL, LIR_T_I64, span);
    if (ld == SIZE_MAX) {
      return 1;
    }
    T.fn->instrs[ld].a = 0;
    size_t zi = fn_emit(&T, LIR_PUSH_I64, LIR_T_I64, span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    T.fn->instrs[zi].i64 = (int64_t)(2u + i);
    if (ir_call_extern(&T, "__lang_box_get", LIR_T_I64, boxp, 2u, span) !=
        0) {
      return 1;
    }
    uint32_t pt = m->funcs[target_idx].param_types[i];
    if (ir_cast_ir(&T, LIR_T_I64, pt, LANG_TYPE_I64,
                   ir_kind_for_ir(m, pt), span) != 0) {
      return 1;
    }
  }
  size_t ci = fn_emit(&T, LIR_CALL, target_ret, span);
  if (ci == SIZE_MAX) {
    return 1;
  }
  T.fn->instrs[ci].a = target_idx;
  T.fn->instrs[ci].b = (uint32_t)nargs;
  if (transfer) {
    if (ir_cast_ir(&T, target_ret, LIR_T_I64,
                   ir_kind_for_ir(m, target_ret), LANG_TYPE_I64, span) != 0) {
      return 1;
    }
    if (ir_call_extern(&T, "__lang_chan_send_i64", LIR_T_I64, boxp, 2u,
                       span) != 0) {
      return 1;
    }
    if (fn_emit(&T, LIR_POP, LANG_IR_NO_INDEX, span) == SIZE_MAX) {
      return 1;
    }
  } else if (target_ret != LIR_T_VOID) {
    if (fn_emit(&T, LIR_POP, LANG_IR_NO_INDEX, span) == SIZE_MAX) {
      return 1;
    }
  }
  if (fn_emit(&T, LIR_RET, LIR_T_VOID, span) == SIZE_MAX) {
    return 1;
  }
  return T.failed ? 1 : 0;
}

static int timer_ensure_externs(FnLower *F) {
  uint32_t p1[1] = {LIR_T_I64};
  uint32_t p2[2] = {LIR_T_I64, LIR_T_I64};
  uint32_t p3[3] = {LIR_T_I64, LIR_T_I64, LIR_T_I64};
  uint32_t t2[2] = {LIR_T_U64, LIR_T_U64};
  uint32_t idx = 0;
  if (ir_ensure_extern(F, "__lang_box_new", LIR_T_I64, p1, 1u, &idx) != 0 ||
      ir_ensure_extern(F, "__lang_box_get", LIR_T_I64, p2, 2u, &idx) != 0 ||
      ir_ensure_extern(F, "__lang_box_set", LIR_T_I64, p3, 3u, &idx) != 0 ||
      ir_ensure_extern(F, "__lang_timer_create", LIR_T_I64, t2, 2u, &idx) !=
          0) {
    return 1;
  }
  return 0;
}

/* Build a synthetic thunk `void thunk(void *box)` that unpacks boxed timer
 * callback arguments (slots 0..n-1), invokes the target, and returns. */
static int make_timer_thunk(FnLower *F, uint32_t target_idx, size_t nargs,
                            LangSpan span, uint32_t *out_idx) {
  LangIrModule *m = F->L->irm;
  uint32_t target_ret = m->funcs[target_idx].ret_type;
  if (ir_grow_funcs(F->L, F, 1u) != 0) {
    return 1;
  }
  uint32_t tidx = (uint32_t)m->n_funcs;
  char nm[64];
  (void)snprintf(nm, sizeof(nm), "__lang_timer_thunk_%u", (unsigned)tidx);
  LangIrFunction *tf = &m->funcs[m->n_funcs];
  memset(tf, 0, sizeof(*tf));
  tf->name = ir_strdup(nm);
  if (tf->name == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "out of memory adding timer thunk");
    return 1;
  }
  tf->is_extern = 0;
  tf->ret_type = LIR_T_VOID;
  tf->decl_line = span.line;
  tf->n_params = 1;
  tf->param_types = (uint32_t *)calloc(1, sizeof(uint32_t));
  tf->locals = (LangIrLocal *)calloc(1, sizeof(LangIrLocal));
  if (tf->param_types == NULL || tf->locals == NULL) {
    free(tf->name);
    free(tf->param_types);
    free(tf->locals);
    memset(tf, 0, sizeof(*tf));
    fn_issue(F, SIZE_MAX, "E0000", "out of memory adding timer thunk");
    return 1;
  }
  tf->param_types[0] = LIR_T_I64;
  tf->locals[0].name = ir_strdup("$box");
  tf->locals[0].type = LIR_T_I64;
  tf->n_locals = 1;
  if (tf->locals[0].name == NULL) {
    free(tf->name);
    free(tf->param_types);
    free(tf->locals);
    memset(tf, 0, sizeof(*tf));
    fn_issue(F, SIZE_MAX, "E0000", "out of memory adding timer thunk");
    return 1;
  }
  m->n_funcs++;
  *out_idx = tidx;
  FnLower T;
  memset(&T, 0, sizeof(T));
  T.L = F->L;
  T.fn = tf;
  T.fidx = tidx;
  uint32_t boxp[2] = {LIR_T_I64, LIR_T_I64};
  for (size_t i = 0; i < nargs; i++) {
    size_t ld = fn_emit(&T, LIR_LOAD_LOCAL, LIR_T_I64, span);
    if (ld == SIZE_MAX) {
      return 1;
    }
    T.fn->instrs[ld].a = 0;
    size_t zi = fn_emit(&T, LIR_PUSH_I64, LIR_T_I64, span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    T.fn->instrs[zi].i64 = (int64_t)i;
    if (ir_call_extern(&T, "__lang_box_get", LIR_T_I64, boxp, 2u, span) !=
        0) {
      return 1;
    }
    uint32_t pt = m->funcs[target_idx].param_types[i];
    if (ir_cast_ir(&T, LIR_T_I64, pt, LANG_TYPE_I64,
                   ir_kind_for_ir(m, pt), span) != 0) {
      return 1;
    }
  }
  size_t ci = fn_emit(&T, LIR_CALL, target_ret, span);
  if (ci == SIZE_MAX) {
    return 1;
  }
  T.fn->instrs[ci].a = target_idx;
  T.fn->instrs[ci].b = (uint32_t)nargs;
  if (target_ret != LIR_T_VOID) {
    if (fn_emit(&T, LIR_POP, LANG_IR_NO_INDEX, span) == SIZE_MAX) {
      return 1;
    }
  }
  if (fn_emit(&T, LIR_RET, LIR_T_VOID, span) == SIZE_MAX) {
    return 1;
  }
  return T.failed ? 1 : 0;
}

static int lower_timer_expr(FnLower *F, const LangExpr *e) {
  const LangExpr *call = e->as.timer.call;
  const char *fname = call->as.call.callee->as.ident.name;
  uint32_t fidx = 0;
  if (!find_func_index(F->L, fname, &fidx)) {
    fn_issue(F, SIZE_MAX, "E0100", "undefined timer target '%s'", fname);
    return 1;
  }
  if (F->L->irm->funcs[fidx].is_extern) {
    fn_issue(F, SIZE_MAX, "E0200", "timer target '%s' must have a body",
             fname);
    return 1;
  }
  size_t nargs = call->as.call.n_args;
  if (nargs > 6u) {
    fn_issue(F, SIZE_MAX, "E0201", "timer supports at most 6 arguments");
    return 1;
  }
  if (timer_ensure_externs(F) != 0) {
    return 1;
  }
  uint32_t thunk_idx = 0;
  if (make_timer_thunk(F, fidx, nargs, e->span, &thunk_idx) != 0) {
    return 1;
  }
  uint32_t box_slot = 0;
  if (fn_add_local(F, "$timer_box", LIR_T_I64, &box_slot) != 0) {
    return 1;
  }
  uint32_t p1[1] = {LIR_T_I64};
  uint32_t p3[3] = {LIR_T_I64, LIR_T_I64, LIR_T_I64};
  uint32_t t2[2] = {LIR_T_U64, LIR_T_U64};
  size_t zcnt = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
  if (zcnt == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[zcnt].i64 = (int64_t)nargs;
  if (ir_call_extern(F, "__lang_box_new", LIR_T_I64, p1, 1u, e->span) != 0) {
    return 1;
  }
  size_t stb = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (stb == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[stb].a = box_slot;
  for (size_t ai = 0; ai < nargs; ai++) {
    size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
    if (lb == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lb].a = box_slot;
    size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].i64 = (int64_t)ai;
    if (ir_lower_arg_ir(F, call->as.call.args[ai], LIR_T_I64,
                        LANG_TYPE_I64) != 0) {
      return 1;
    }
    if (ir_call_extern(F, "__lang_box_set", LIR_T_I64, p3, 3u, e->span) != 0) {
      return 1;
    }
    if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, e->span) == SIZE_MAX) {
      return 1;
    }
  }
  size_t fa = fn_emit(F, LIR_FN_ADDR, LIR_T_U64, e->span);
  if (fa == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[fa].a = thunk_idx;
  size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lb == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lb].a = box_slot;
  if (ir_cast_ir(F, LIR_T_I64, LIR_T_U64, LANG_TYPE_I64, LANG_TYPE_U64,
                 e->span) != 0) {
    return 1;
  }
  if (ir_call_extern(F, "__lang_timer_create", LIR_T_I64, t2, 2u, e->span) !=
      0) {
    return 1;
  }
  /* Structured scope ownership: remember the timer handle in the innermost
   * scope slot for this timer site, closing any previous timer from a
   * repeated execution of the same site before overwriting it. */
  if (F->n_scopes > 0) {
    ScopeCtx *sc = &F->scopes[F->n_scopes - 1u];
    ScopeSite *site = NULL;
    for (size_t i = 0; i < sc->n_sites; i++) {
      if (sc->sites[i].kind == 1 && sc->sites[i].expr == e) {
        site = &sc->sites[i];
        break;
      }
    }
    if (site != NULL) {
      uint32_t params1[1] = {LIR_T_I64};
      if (fn_emit(F, LIR_DUP, LIR_T_I64, e->span) == SIZE_MAX) {
        return 1;
      }
      size_t st = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
      if (st == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[st].a = site->scratch;
      uint32_t skip = fn_new_label(F);
      size_t lo = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
      if (lo == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lo].a = site->slot;
      size_t z0 = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
      if (z0 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[z0].i64 = 0;
      if (fn_emit(F, LIR_EQ, LIR_T_I64, e->span) == SIZE_MAX) {
        return 1;
      }
      size_t jz = fn_emit(F, LIR_JNZ, LIR_T_BOOL, e->span);
      if (jz == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jz].a = skip;
      size_t lo2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
      if (lo2 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lo2].a = site->slot;
      if (ir_call_extern(F, "__lang_timer_scope_close", LIR_T_I64, params1,
                         1u, e->span) != 0) {
        return 1;
      }
      if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, e->span) == SIZE_MAX) {
        return 1;
      }
      size_t lsk = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
      if (lsk == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lsk].a = skip;
      size_t ls = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
      if (ls == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ls].a = site->scratch;
      size_t ss = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
      if (ss == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ss].a = site->slot;
    }
  }
  return 0;
}

static int lower_spawn_expr(FnLower *F, const LangExpr *e) {
  const LangExpr *call = e->as.spawn.call;
  const char *fname = call->as.call.callee->as.ident.name;
  uint32_t fidx = 0;
  if (!find_func_index(F->L, fname, &fidx)) {
    fn_issue(F, SIZE_MAX, "E0100", "undefined spawn target '%s'", fname);
    return 1;
  }
  if (F->L->irm->funcs[fidx].is_extern) {
    fn_issue(F, SIZE_MAX, "E0200", "spawn target '%s' must have a body",
             fname);
    return 1;
  }
  size_t nargs = call->as.call.n_args;
  if (nargs > 6u) {
    fn_issue(F, SIZE_MAX, "E0201", "spawn supports at most 6 arguments");
    return 1;
  }
  if (spawn_ensure_externs(F) != 0) {
    return 1;
  }
  uint32_t thunk_idx = 0;
  if (make_spawn_thunk(F, fidx, nargs, e->span, &thunk_idx) != 0) {
    return 1;
  }
  LangIrModule *m = F->L->irm;
  uint32_t target_ret = m->funcs[fidx].ret_type;
  int transfer = ir_task_result_transferable(m, target_ret);
  uint32_t box_slot = 0;
  uint32_t h_slot = 0;
  uint32_t ch_slot = 0;
  uint32_t delay_slot = 0;
  int delayed = e->as.spawn.delay != NULL;
  if (fn_add_local(F, "$spawn_box", LIR_T_I64, &box_slot) != 0 ||
      fn_add_local(F, "$spawn_handle", LIR_T_I64, &h_slot) != 0) {
    return 1;
  }
  if (transfer && fn_add_local(F, "$spawn_chan", LIR_T_I64, &ch_slot) != 0) {
    return 1;
  }
  if (delayed) {
    if (fn_add_local(F, "$spawn_delay", LIR_T_I64, &delay_slot) != 0) {
      return 1;
    }
    if (ir_lower_arg_ir(F, e->as.spawn.delay, LIR_T_I64, LANG_TYPE_I64) != 0) {
      return 1;
    }
    size_t sd = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
    if (sd == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[sd].a = delay_slot;
  }
  uint32_t p1[1] = {LIR_T_I64};
  uint32_t p2[2] = {LIR_T_I64, LIR_T_I64};
  uint32_t p3[3] = {LIR_T_I64, LIR_T_I64, LIR_T_I64};
  uint32_t u2[2] = {LIR_T_U64, LIR_T_U64};
  /* Allocate box: slot 0 = task handle, slot 1 = result channel, args follow. */
  size_t zcnt = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
  if (zcnt == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[zcnt].i64 = (int64_t)(2u + nargs);
  if (ir_call_extern(F, "__lang_box_new", LIR_T_I64, p1, 1u, e->span) != 0) {
    return 1;
  }
  size_t stbox = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (stbox == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[stbox].a = box_slot;
  if (transfer) {
    size_t c1 = fn_emit(F, LIR_PUSH_U64, LIR_T_U64, e->span);
    if (c1 == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[c1].u64 = 1;
    size_t c2 = fn_emit(F, LIR_PUSH_U64, LIR_T_U64, e->span);
    if (c2 == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[c2].u64 = 8;
    if (ir_call_extern(F, "lang_rt_chan_create_typed", LIR_T_I64, u2, 2u,
                       e->span) != 0) {
      return 1;
    }
    size_t stc = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
    if (stc == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[stc].a = ch_slot;
    size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
    if (lb == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lb].a = box_slot;
    size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].i64 = 1;
    size_t lc = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
    if (lc == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lc].a = ch_slot;
    if (ir_call_extern(F, "__lang_box_set", LIR_T_I64, p3, 3u, e->span) != 0) {
      return 1;
    }
    if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, e->span) == SIZE_MAX) {
      return 1;
    }
  } else {
    size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
    if (lb == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lb].a = box_slot;
    size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].i64 = 1;
    size_t zv = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zv == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zv].i64 = 0;
    if (ir_call_extern(F, "__lang_box_set", LIR_T_I64, p3, 3u, e->span) != 0) {
      return 1;
    }
    if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, e->span) == SIZE_MAX) {
      return 1;
    }
  }
  for (size_t ai = 0; ai < nargs; ai++) {
    size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
    if (lb == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lb].a = box_slot;
    size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].i64 = (int64_t)(2u + ai);
    if (ir_lower_arg_ir(F, call->as.call.args[ai], LIR_T_I64,
                        LANG_TYPE_I64) != 0) {
      return 1;
    }
    if (ir_call_extern(F, "__lang_box_set", LIR_T_I64, p3, 3u, e->span) != 0) {
      return 1;
    }
    if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, e->span) == SIZE_MAX) {
      return 1;
    }
  }
  size_t fa = fn_emit(F, LIR_FN_ADDR, LIR_T_U64, e->span);
  if (fa == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[fa].a = thunk_idx;
  size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lb == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lb].a = box_slot;
  if (ir_cast_ir(F, LIR_T_I64, LIR_T_U64, LANG_TYPE_I64, LANG_TYPE_U64,
                 e->span) != 0) {
    return 1;
  }
  if (delayed) {
    uint32_t sdparams[3] = {LIR_T_U64, LIR_T_U64, LIR_T_I64};
    size_t ld = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
    if (ld == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ld].a = delay_slot;
    if (ir_call_extern(F, "__lang_task_spawn_delayed", LIR_T_I64, sdparams,
                       3u, e->span) != 0) {
      return 1;
    }
  } else if (ir_call_extern(F, "lang_rt_task_spawn", LIR_T_I64, u2, 2u,
                            e->span) != 0) {
    return 1;
  }
  size_t sth = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (sth == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sth].a = h_slot;
  /* Store runtime task handle into box slot 0. */
  size_t lb2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lb2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lb2].a = box_slot;
  size_t zi2 = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
  if (zi2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[zi2].i64 = 0;
  size_t lh = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lh == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lh].a = h_slot;
  if (ir_call_extern(F, "__lang_box_set", LIR_T_I64, p3, 3u, e->span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, e->span) == SIZE_MAX) {
    return 1;
  }
  /* Leave task box pointer as the expression value. */
  size_t lres = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lres == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lres].a = box_slot;
  /* Structured scope auto-join: remember the box in the innermost scope slot
   * for this spawn site (joining any previous task from a repeated execution
   * of the same site before overwriting it). */
  if (F->n_scopes > 0) {
    ScopeCtx *sc = &F->scopes[F->n_scopes - 1u];
    ScopeSite *site = NULL;
    for (size_t i = 0; i < sc->n_sites; i++) {
      if (sc->sites[i].kind == 0 && sc->sites[i].expr == e) {
        site = &sc->sites[i];
        break;
      }
    }
    if (site != NULL) {
      uint32_t params1[1] = {LIR_T_I64};
      if (fn_emit(F, LIR_DUP, LIR_T_I64, e->span) == SIZE_MAX) {
        return 1;
      }
      size_t st = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
      if (st == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[st].a = site->scratch;
      uint32_t skip = fn_new_label(F);
      size_t lo = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
      if (lo == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lo].a = site->slot;
      size_t z0 = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
      if (z0 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[z0].i64 = 0;
      if (fn_emit(F, LIR_EQ, LIR_T_I64, e->span) == SIZE_MAX) {
        return 1;
      }
      size_t jz = fn_emit(F, LIR_JNZ, LIR_T_BOOL, e->span);
      if (jz == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jz].a = skip;
      size_t lo2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
      if (lo2 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lo2].a = site->slot;
      size_t zidx = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
      if (zidx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[zidx].i64 = 0;
      if (ir_call_extern(F, "__lang_box_get", LIR_T_I64, p2, 2u, e->span) !=
          0) {
        return 1;
      }
      if (ir_call_extern(F, "lang_rt_task_join", LIR_T_I64, params1, 1u,
                         e->span) != 0) {
        return 1;
      }
      if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, e->span) == SIZE_MAX) {
        return 1;
      }
      size_t lsk = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
      if (lsk == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lsk].a = skip;
      size_t ls = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
      if (ls == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ls].a = site->scratch;
      size_t ss = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
      if (ss == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ss].a = site->slot;
    }
  }
  return 0;
}

static int ir_lower_task_join_value(FnLower *F, const LangExpr *e,
                                    int timed) {
  const LangExpr *out = e->as.call.args[timed ? 2u : 1u];
  if (out->kind != LANG_EXPR_IDENT) {
    fn_issue(F, SIZE_MAX, "E0200", "join output must be a variable");
    return 1;
  }
  uint32_t target_slot = 0;
  if (!ir_find_local_slot(F, out->as.ident.name, &target_slot)) {
    fn_issue(F, SIZE_MAX, "E0200", "join output variable '%s' is not a local",
             out->as.ident.name);
    return 1;
  }
  const LangType *elem = out->type;
  uint32_t elem_ir = 0;
  if (elem == NULL || lower_type(F->L, elem, &elem_ir) != 0) {
    fn_issue(F, SIZE_MAX, "E0200", "join destination has unknown type");
    return 1;
  }
  uint32_t box_slot = 0;
  uint32_t ok_slot = 0;
  uint32_t ch_slot = 0;
  if (fn_add_local(F, "$join_box", LIR_T_I64, &box_slot) != 0 ||
      fn_add_local(F, "$join_ok", LIR_T_BOOL, &ok_slot) != 0 ||
      fn_add_local(F, "$join_chan", LIR_T_I64, &ch_slot) != 0) {
    return 1;
  }
  uint32_t p1[1] = {LIR_T_I64};
  uint32_t p2[2] = {LIR_T_I64, LIR_T_I64};
  if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) != 0) {
    return 1;
  }
  size_t sb = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (sb == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sb].a = box_slot;
  /* handle = box[0] */
  size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lb == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lb].a = box_slot;
  size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
  if (zi == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[zi].i64 = 0;
  if (ir_call_extern(F, "__lang_box_get", LIR_T_I64, p2, 2u, e->span) != 0) {
    return 1;
  }
  if (timed) {
    if (ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
  }
  const char *joinfn = timed ? "lang_rt_task_join_timeout"
                             : "lang_rt_task_join";
  if (ir_call_extern(F, joinfn, LIR_T_I64, p1, timed ? 2u : 1u, e->span) !=
      0) {
    return 1;
  }
  if (ir_emit_status_bool(F, e->span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_DUP, LIR_T_BOOL, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t so = fn_emit(F, LIR_STORE_LOCAL, LIR_T_BOOL, e->span);
  if (so == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[so].a = ok_slot;
  uint32_t skip = fn_new_label(F);
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, e->span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = skip;
  /* chan = box[1]; value = chan_recv_i64(chan); cast; store. */
  size_t lb2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lb2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lb2].a = box_slot;
  size_t zi2 = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
  if (zi2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[zi2].i64 = 1;
  if (ir_call_extern(F, "__lang_box_get", LIR_T_I64, p2, 2u, e->span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_DUP, LIR_T_I64, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t sc = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (sc == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sc].a = ch_slot;
  if (ir_call_extern(F, "__lang_chan_recv_i64", LIR_T_I64, p1, 1u,
                     e->span) != 0) {
    return 1;
  }
  if (ir_cast_i64_to(F, elem, elem_ir, e->span) != 0) {
    return 1;
  }
  size_t st = fn_emit(F, LIR_STORE_LOCAL, elem_ir, e->span);
  if (st == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st].a = target_slot;
  /* Destroy the one-shot result channel after draining it. */
  size_t lc = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lc == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lc].a = ch_slot;
  if (ir_call_extern(F, "lang_rt_chan_destroy", LIR_T_I64, p1, 1u, e->span) !=
      0) {
    return 1;
  }
  if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t lsk = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (lsk == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lsk].a = skip;
  size_t lo = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_BOOL, e->span);
  if (lo == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lo].a = ok_slot;
  return 0;
}

static int ir_lower_lock_new(FnLower *F, const LangExpr *e,
                             const char *sym) {
  uint32_t p2[2] = {LIR_T_U64, LIR_T_I64};
  uint32_t init_slot = 0;
  if (e->as.call.n_args == 1) {
    if (fn_add_local(F, "$lock_init", LIR_T_I64, &init_slot) != 0) {
      return 1;
    }
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    size_t st = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
    if (st == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[st].a = init_slot;
  }
  size_t sz = fn_emit(F, LIR_PUSH_U64, LIR_T_U64, e->span);
  if (sz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sz].u64 = 8;
  if (e->as.call.n_args == 1) {
    size_t ad = fn_emit(F, LIR_LADDR_LOCAL, LIR_T_I64, e->span);
    if (ad == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ad].a = init_slot;
  } else {
    size_t z = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (z == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[z].i64 = 0;
  }
  return ir_call_extern(F, sym, LIR_T_I64, p2, 2u, e->span);
}

static int ir_lower_lock_get(FnLower *F, const LangExpr *e,
                             const char *sym, int guard) {
  const LangExpr *out = e->as.call.args[1];
  if (out->kind != LANG_EXPR_IDENT) {
    fn_issue(F, SIZE_MAX, "E0200", "lock output must be a variable");
    return 1;
  }
  uint32_t target_slot = 0;
  if (!ir_find_local_slot(F, out->as.ident.name, &target_slot)) {
    fn_issue(F, SIZE_MAX, "E0200", "lock output variable '%s' is not a local",
             out->as.ident.name);
    return 1;
  }
  LangType *elem = out->type;
  uint32_t elem_ir = 0;
  if (elem == NULL || lower_type(F->L, elem, &elem_ir) != 0) {
    fn_issue(F, SIZE_MAX, "E0200", "lock output has unknown type");
    return 1;
  }
  uint32_t val_slot = 0;
  uint32_t ok_slot = 0;
  if (fn_add_local(F, "$lock_value", LIR_T_I64, &val_slot) != 0 ||
      fn_add_local(F, "$lock_ok", LIR_T_BOOL, &ok_slot) != 0) {
    return 1;
  }
  uint32_t handle_slot = 0;
  if (fn_add_local(F, "$lock_handle", LIR_T_I64, &handle_slot) != 0) {
    return 1;
  }
  if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) != 0) {
    return 1;
  }
  size_t sh = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (sh == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sh].a = handle_slot;
  size_t z = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
  if (z == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[z].i64 = 0;
  size_t sv = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (sv == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sv].a = val_slot;
  size_t lh = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lh == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lh].a = handle_slot;
  size_t av = fn_emit(F, LIR_LADDR_LOCAL, LIR_T_I64, e->span);
  if (av == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[av].a = val_slot;
  if (guard) {
    uint32_t p2[2] = {LIR_T_I64, LIR_T_I64};
    if (ir_call_extern(F, sym, LIR_T_I64, p2, 2u, e->span) != 0) {
      return 1;
    }
  } else {
    size_t sz = fn_emit(F, LIR_PUSH_U64, LIR_T_U64, e->span);
    if (sz == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[sz].u64 = 8;
    uint32_t p3[3] = {LIR_T_I64, LIR_T_I64, LIR_T_U64};
    if (ir_call_extern(F, sym, LIR_T_I64, p3, 3u, e->span) != 0) {
      return 1;
    }
  }
  if (ir_emit_status_bool(F, e->span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_DUP, LIR_T_BOOL, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t so = fn_emit(F, LIR_STORE_LOCAL, LIR_T_BOOL, e->span);
  if (so == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[so].a = ok_slot;
  uint32_t skip = fn_new_label(F);
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, e->span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = skip;
  size_t lv = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lv == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lv].a = val_slot;
  if (ir_cast_i64_to(F, elem, elem_ir, e->span) != 0) {
    return 1;
  }
  size_t st = fn_emit(F, LIR_STORE_LOCAL, elem_ir, e->span);
  if (st == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st].a = target_slot;
  size_t lsk = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (lsk == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lsk].a = skip;
  size_t lo = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_BOOL, e->span);
  if (lo == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lo].a = ok_slot;
  return 0;
}

static int ir_lower_lock_set(FnLower *F, const LangExpr *e,
                             const char *sym, int guard) {
  uint32_t handle_slot = 0;
  uint32_t val_slot = 0;
  if (fn_add_local(F, "$lock_handle", LIR_T_I64, &handle_slot) != 0 ||
      fn_add_local(F, "$lock_value", LIR_T_I64, &val_slot) != 0) {
    return 1;
  }
  if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) != 0) {
    return 1;
  }
  size_t sh = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (sh == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sh].a = handle_slot;
  if (ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64, LANG_TYPE_I64) != 0) {
    return 1;
  }
  size_t sv = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, e->span);
  if (sv == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sv].a = val_slot;
  size_t lh = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, e->span);
  if (lh == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lh].a = handle_slot;
  size_t av = fn_emit(F, LIR_LADDR_LOCAL, LIR_T_I64, e->span);
  if (av == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[av].a = val_slot;
  if (guard) {
    uint32_t p2[2] = {LIR_T_I64, LIR_T_I64};
    if (ir_call_extern(F, sym, LIR_T_I64, p2, 2u, e->span) != 0) {
      return 1;
    }
  } else {
    size_t sz = fn_emit(F, LIR_PUSH_U64, LIR_T_U64, e->span);
    if (sz == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[sz].u64 = 8;
    uint32_t p3[3] = {LIR_T_I64, LIR_T_I64, LIR_T_U64};
    if (ir_call_extern(F, sym, LIR_T_I64, p3, 3u, e->span) != 0) {
      return 1;
    }
  }
  return ir_emit_status_bool(F, e->span);
}

static int lower_concurrency_call(FnLower *F, const LangExpr *e,
                                  const char *name) {
  size_t n = e->as.call.n_args;
  uint32_t i64p[4] = {LIR_T_I64, LIR_T_I64, LIR_T_I64, LIR_T_I64};
  uint32_t u64p[3] = {LIR_T_U64, LIR_T_U64, LIR_T_U64};
  (void)n;
  if (strcmp(name, "chan_new") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_U64,
                        LANG_TYPE_U64) != 0) {
      return 1;
    }
    size_t es = fn_emit(F, LIR_PUSH_U64, LIR_T_U64, e->span);
    if (es == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[es].u64 = 8;
    return ir_call_extern(F, "lang_rt_chan_create_typed", LIR_T_I64, u64p, 2u,
                          e->span);
  }
  if (strcmp(name, "chan_send") == 0 || strcmp(name, "chan_try_send") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
            0 ||
        ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64, LANG_TYPE_I64) !=
            0) {
      return 1;
    }
    const char *sym = strcmp(name, "chan_send") == 0
                          ? "__lang_chan_send_i64"
                          : "__lang_chan_try_send_i64";
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, 2u, e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "chan_send_timeout") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
            0 ||
        ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64, LANG_TYPE_I64) !=
            0 ||
        ir_lower_arg_ir(F, e->as.call.args[2], LIR_T_I64, LANG_TYPE_I64) !=
            0) {
      return 1;
    }
    if (ir_call_extern(F, "__lang_chan_send_timeout_i64", LIR_T_I64, i64p, 3u,
                       e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "chan_recv") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    if (ir_call_extern(F, "__lang_chan_recv_i64", LIR_T_I64, i64p, 1u,
                       e->span) != 0) {
      return 1;
    }
    uint32_t want_ir = 0;
    if (lower_type(F->L, e->type, &want_ir) != 0) {
      return 1;
    }
    return ir_cast_i64_to(F, e->type, want_ir, e->span);
  }
  if (strcmp(name, "chan_try_recv") == 0 ||
      strcmp(name, "chan_recv_timeout") == 0) {
    return ir_lower_boxed_recv(F, e, strcmp(name, "chan_recv_timeout") == 0);
  }
  if (strcmp(name, "chan_close") == 0 || strcmp(name, "chan_destroy") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    const char *sym = strcmp(name, "chan_close") == 0
                          ? "lang_rt_chan_close"
                          : "lang_rt_chan_destroy";
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, 1u, e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "mutex_guard_lock") == 0 ||
      strcmp(name, "rwlock_read_guard") == 0 ||
      strcmp(name, "rwlock_write_guard") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    const char *sym = strcmp(name, "mutex_guard_lock") == 0
                          ? "__lang_mutex_guard_lock"
                      : strcmp(name, "rwlock_read_guard") == 0
                          ? "__lang_rwlock_read_guard"
                          : "__lang_rwlock_write_guard";
    return ir_call_extern(F, sym, LIR_T_I64, i64p, 1u, e->span);
  }
  if (strcmp(name, "mutex_guard_get") == 0) {
    return ir_lower_lock_get(F, e, "__lang_mutex_guard_get", 1);
  }
  if (strcmp(name, "mutex_guard_set") == 0) {
    return ir_lower_lock_set(F, e, "__lang_mutex_guard_set", 1);
  }
  if (strcmp(name, "rwlock_guard_get") == 0) {
    return ir_lower_lock_get(F, e, "__lang_rwlock_guard_get", 1);
  }
  if (strcmp(name, "rwlock_guard_set") == 0) {
    return ir_lower_lock_set(F, e, "__lang_rwlock_guard_set", 1);
  }
  if (strcmp(name, "mutex_guard_unlock") == 0 ||
      strcmp(name, "rwlock_guard_unlock") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    const char *sym = strcmp(name, "mutex_guard_unlock") == 0
                          ? "__lang_mutex_guard_unlock"
                          : "__lang_rwlock_guard_unlock";
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, 1u, e->span) != 0) {
      return 1;
    }
    if (fn_mark_moved_expr(F, e->as.call.args[0], e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "mutex_new") == 0) {
    return ir_lower_lock_new(F, e, "lang_rt_mutex_create_typed");
  }
  if (strcmp(name, "mutex_get") == 0) {
    return ir_lower_lock_get(F, e, "lang_rt_mutex_get", 0);
  }
  if (strcmp(name, "mutex_set") == 0) {
    return ir_lower_lock_set(F, e, "lang_rt_mutex_set", 0);
  }
  if (strcmp(name, "mutex_lock") == 0 || strcmp(name, "mutex_trylock") == 0 ||
      strcmp(name, "mutex_unlock") == 0 ||
      strcmp(name, "mutex_destroy") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    const char *sym = strcmp(name, "mutex_lock") == 0
                          ? "lang_rt_mutex_lock"
                      : strcmp(name, "mutex_trylock") == 0
                          ? "lang_rt_mutex_trylock"
                      : strcmp(name, "mutex_unlock") == 0
                          ? "lang_rt_mutex_unlock"
                          : "lang_rt_mutex_destroy";
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, 1u, e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "mutex_lock_timeout") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
            0 ||
        ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64, LANG_TYPE_I64) !=
            0) {
      return 1;
    }
    if (ir_call_extern(F, "lang_rt_mutex_lock_timeout", LIR_T_I64, i64p, 2u,
                       e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "rwlock_new") == 0) {
    return ir_lower_lock_new(F, e, "lang_rt_rwlock_create_typed");
  }
  if (strcmp(name, "rwlock_get") == 0) {
    return ir_lower_lock_get(F, e, "lang_rt_rwlock_get", 0);
  }
  if (strcmp(name, "rwlock_set") == 0) {
    return ir_lower_lock_set(F, e, "lang_rt_rwlock_set", 0);
  }
  if (strncmp(name, "rwlock_", 7) == 0) {
    const char *tail = name + 7;
    char sym[96];
    (void)snprintf(sym, sizeof(sym), "lang_rt_rwlock_%s", tail);
    int timed = strstr(tail, "_timeout") != NULL;
    size_t argc = timed ? 2u : 1u;
    for (size_t i = 0; i < argc; i++) {
      if (ir_lower_arg_ir(F, e->as.call.args[i], LIR_T_I64,
                          LANG_TYPE_I64) != 0) {
        return 1;
      }
    }
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, argc, e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "atomic_new") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    return ir_call_extern(F, "__lang_atomic_new_i64", LIR_T_I64, i64p, 1u,
                          e->span);
  }
  if (strcmp(name, "atomic_load") == 0 || strcmp(name, "atomic_store") == 0 ||
      strcmp(name, "atomic_swap") == 0 ||
      strcmp(name, "atomic_fetch_add") == 0 ||
      strcmp(name, "atomic_fetch_sub") == 0 ||
      strcmp(name, "atomic_fetch_and") == 0 ||
      strcmp(name, "atomic_fetch_or") == 0 ||
      strcmp(name, "atomic_fetch_xor") == 0 ||
      strcmp(name, "atomic_cas") == 0) {
    const char *sym = "lang_rt_atomic_load_i64";
    size_t argc = 2;
    if (strcmp(name, "atomic_store") == 0) {
      sym = "lang_rt_atomic_store_i64";
      argc = 3;
    } else if (strcmp(name, "atomic_swap") == 0) {
      sym = "lang_rt_atomic_swap_i64";
      argc = 3;
    } else if (strcmp(name, "atomic_fetch_add") == 0) {
      sym = "lang_rt_atomic_fetch_add_i64";
      argc = 3;
    } else if (strcmp(name, "atomic_fetch_sub") == 0) {
      sym = "lang_rt_atomic_fetch_sub_i64";
      argc = 3;
    } else if (strcmp(name, "atomic_fetch_and") == 0) {
      sym = "lang_rt_atomic_fetch_and_i64";
      argc = 3;
    } else if (strcmp(name, "atomic_fetch_or") == 0) {
      sym = "lang_rt_atomic_fetch_or_i64";
      argc = 3;
    } else if (strcmp(name, "atomic_fetch_xor") == 0) {
      sym = "lang_rt_atomic_fetch_xor_i64";
      argc = 3;
    } else if (strcmp(name, "atomic_cas") == 0) {
      sym = "lang_rt_atomic_cas_i64";
      argc = 4;
    }
    for (size_t i = 0; i < argc; i++) {
      if (ir_lower_arg_ir(F, e->as.call.args[i], LIR_T_I64,
                          LANG_TYPE_I64) != 0) {
        return 1;
      }
    }
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, argc, e->span) != 0) {
      return 1;
    }
    if (strcmp(name, "atomic_store") == 0) {
      return ir_emit_status_bool(F, e->span);
    }
    uint32_t want_ir = 0;
    if (lower_type(F->L, e->type, &want_ir) != 0) {
      return 1;
    }
    return ir_cast_i64_to(F, e->type, want_ir, e->span);
  }
  if (strcmp(name, "join") == 0 || strcmp(name, "cancel") == 0) {
    uint32_t boxp[2] = {LIR_T_I64, LIR_T_I64};
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].i64 = 0;
    if (ir_call_extern(F, "__lang_box_get", LIR_T_I64, boxp, 2u, e->span) !=
        0) {
      return 1;
    }
    const char *sym = strcmp(name, "join") == 0 ? "lang_rt_task_join"
                                                : "lang_rt_task_cancel";
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, 1u, e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "join_timeout") == 0) {
    uint32_t boxp[2] = {LIR_T_I64, LIR_T_I64};
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].i64 = 0;
    if (ir_call_extern(F, "__lang_box_get", LIR_T_I64, boxp, 2u, e->span) !=
        0) {
      return 1;
    }
    if (ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    if (ir_call_extern(F, "lang_rt_task_join_timeout", LIR_T_I64, i64p, 2u,
                       e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "join_value") == 0) {
    return ir_lower_task_join_value(F, e, 0);
  }
  if (strcmp(name, "join_timeout_value") == 0) {
    return ir_lower_task_join_value(F, e, 1);
  }
  if (strcmp(name, "timer_join") == 0 ||
      strcmp(name, "timer_join_timeout") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    if (strcmp(name, "timer_join_timeout") == 0) {
      if (ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64,
                          LANG_TYPE_I64) != 0) {
        return 1;
      }
      if (ir_call_extern(F, "__lang_timer_join_timeout", LIR_T_I64, i64p,
                         2u, e->span) != 0) {
        return 1;
      }
    } else if (ir_call_extern(F, "lang_rt_timer_join", LIR_T_I64, i64p, 1u,
                              e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "timer_arm") == 0 || strcmp(name, "timer_cancel") == 0 ||
      strcmp(name, "timer_destroy") == 0) {
    if (strcmp(name, "timer_arm") == 0) {
      if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
              0 ||
          ir_lower_arg_ir(F, e->as.call.args[1], LIR_T_I64,
                          LANG_TYPE_I64) != 0) {
        return 1;
      }
      if (ir_call_extern(F, "__lang_timer_arm", LIR_T_I64, i64p, 2u,
                         e->span) != 0) {
        return 1;
      }
      return ir_emit_status_bool(F, e->span);
    }
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    const char *sym = strcmp(name, "timer_cancel") == 0
                          ? "lang_rt_timer_cancel"
                          : "lang_rt_timer_destroy";
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, 1u, e->span) != 0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "task_cancelled") == 0 ||
      strcmp(name, "task_yield") == 0) {
    const char *sym = strcmp(name, "task_cancelled") == 0
                          ? "lang_rt_task_cancelled"
                          : "lang_rt_task_yield";
    if (ir_call_extern(F, sym, LIR_T_I64, i64p, 0u, e->span) != 0) {
      return 1;
    }
    if (strcmp(name, "task_cancelled") == 0) {
      size_t ci = fn_emit(F, LIR_CAST, LIR_T_BOOL, e->span);
      if (ci == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ci].a = LANG_TYPE_BOOL;
      F->fn->instrs[ci].b = LANG_TYPE_I64 | LANG_IR_CAST_UNCHECKED;
      return 0;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "sleep_ns") == 0) {
    if (ir_lower_arg_ir(F, e->as.call.args[0], LIR_T_I64, LANG_TYPE_I64) !=
        0) {
      return 1;
    }
    if (ir_call_extern(F, "lang_rt_sleep_ns", LIR_T_I64, i64p, 1u, e->span) !=
        0) {
      return 1;
    }
    return ir_emit_status_bool(F, e->span);
  }
  if (strcmp(name, "monotonic_ns") == 0) {
    return ir_call_extern(F, "lang_rt_monotonic_ns", LIR_T_I64, i64p, 0u,
                          e->span);
  }
  return 0;
}

static int is_concurrency_builtin_name(const char *name) {
  static const char *const names[] = {
      "chan_new", "chan_send", "chan_try_send", "chan_send_timeout",
      "chan_recv", "chan_try_recv", "chan_recv_timeout", "chan_close",
      "chan_destroy", "mutex_new", "mutex_get", "mutex_set", "mutex_lock",
      "mutex_guard_lock", "mutex_guard_get", "mutex_guard_set",
      "mutex_guard_unlock", "rwlock_read_guard", "rwlock_write_guard",
      "rwlock_guard_get", "rwlock_guard_set", "rwlock_guard_unlock",
      "mutex_trylock", "mutex_unlock", "mutex_destroy",
      "mutex_lock_timeout", "rwlock_new", "rwlock_get", "rwlock_set",
      "atomic_new", "atomic_load", "atomic_store", "atomic_swap",
      "atomic_fetch_add", "atomic_fetch_sub", "atomic_fetch_and",
      "atomic_fetch_or", "atomic_fetch_xor", "atomic_cas", "join",
      "join_timeout", "join_value", "join_timeout_value", "cancel",
      "task_cancelled", "task_yield", "sleep_ns", "monotonic_ns",
      "timer_arm", "timer_cancel", "timer_destroy", "timer_join",
      "timer_join_timeout"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (strcmp(name, names[i]) == 0) {
      return 1;
    }
  }
  if (strncmp(name, "rwlock_", 7) == 0) {
    return 1;
  }
  return 0;
}

static int lower_call_args_and_indirect(FnLower *F, const LangExpr *e,
                                        const LangType *ft) {
  if (ft == NULL || ft->kind != LANG_TYPE_FN) {
    fn_issue(F, SIZE_MAX, "E0200", "indirect call has no function type");
    return 1;
  }
  if (e->as.call.n_args != ft->n_param_types) {
    fn_issue(F, SIZE_MAX, "E0201",
             "function value expects %zu argument(s), got %zu",
             ft->n_param_types, e->as.call.n_args);
    return 1;
  }
  uint32_t ftype = 0;
  if (lower_type(F->L, ft, &ftype) != 0) {
    return 1;
  }
  uint32_t ret = LIR_T_VOID;
  if (ft->return_type != NULL && ft->return_type->kind != LANG_TYPE_VOID &&
      lower_type(F->L, ft->return_type, &ret) != 0) {
    return 1;
  }
  for (size_t i = 0; i < e->as.call.n_args; i++) {
    if (lower_expr(F, e->as.call.args[i]) != 0) {
      return 1;
    }
  }
  size_t idx = fn_emit(F, LIR_CALL_INDIRECT, ret, e->span);
  if (idx != SIZE_MAX) {
    F->fn->instrs[idx].a = ftype;
    F->fn->instrs[idx].b = (uint32_t)e->as.call.n_args;
  }
  return idx == SIZE_MAX ? 1 : 0;
}

static int lower_call(FnLower *F, const LangExpr *e) {
  const LangExpr *callee = e->as.call.callee;
  if (callee == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "malformed call expression");
    return 1;
  }
  if (callee->kind == LANG_EXPR_FIELD) {
    if (callee->type != NULL && callee->type->kind == LANG_TYPE_FN) {
      if (callee->as.field.base == NULL || callee->as.field.field == NULL ||
          callee->as.field.base->type == NULL) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "malformed field function-value call");
        return 1;
      }
      if (lower_expr(F, callee) != 0) {
        return 1;
      }
      return lower_call_args_and_indirect(F, e, callee->type);
    }
    const LangExpr *recv = callee->as.field.base;
    const char *mname = callee->as.field.field;
    if (recv == NULL || mname == NULL || recv->type == NULL) {
      fn_issue(F, SIZE_MAX, "E0200", "malformed method call expression");
      return 1;
    }
    uint32_t midx = 0;
    const LangItem *mitem = NULL;
    int mres = find_impl_method_ir(F->L, recv->type, mname, &midx,
                                   &mitem);
    if (mres < 0) {
      char tb[128];
      lang_type_format(recv->type, tb, sizeof(tb));
      fn_issue(F, SIZE_MAX, "E0200",
               "ambiguous method '%s' for type '%s'", mname, tb);
      return 1;
    }
    if (mres == 0) {
      char tb[128];
      lang_type_format(recv->type, tb, sizeof(tb));
      fn_issue(F, SIZE_MAX, "E0100", "no method '%s' for type '%s'", mname,
               tb);
      return 1;
    }
    const LangIrFunction *mfn = &F->L->irm->funcs[midx];
    if (mfn->n_params == 0 || e->as.call.n_args != mfn->n_params - 1u) {
      fn_issue(F, SIZE_MAX, "E0201",
               "method '%s' expects %zu argument(s), got %zu", mname,
               mfn->n_params > 0 ? mfn->n_params - 1u : (size_t)0,
               e->as.call.n_args);
      return 1;
    }
    if (lower_expr(F, recv) != 0) {
      return 1;
    }
    for (size_t i = 0; i < e->as.call.n_args; i++) {
      const LangExpr *arg = e->as.call.args[i];
      int pmove = mitem != NULL && i + 1u < mitem->as.fn.n_params &&
                  mitem->as.fn.params[i + 1u].is_move;
      int explicit_move =
          arg != NULL && arg->kind == LANG_EXPR_UNARY &&
          arg->as.unary.op == LANG_UN_MOVE;
      int has_dyn = 0;
      if (pmove && !explicit_move && arg != NULL &&
          (arg->kind == LANG_EXPR_FIELD || arg->kind == LANG_EXPR_INDEX) &&
          expr_has_dynamic_drop_index(F, arg, &has_dyn) && has_dyn) {
        if (fn_lower_dynamic_move(F, arg, arg->span) != 0) {
          return 1;
        }
        continue;
      }
      if (lower_expr(F, arg) != 0) {
        return 1;
      }
      if (pmove && !explicit_move &&
          fn_mark_moved_expr(F, arg, arg->span) != 0) {
        return 1;
      }
    }
    size_t idx = fn_emit(F, LIR_CALL, mfn->ret_type, e->span);
    if (idx != SIZE_MAX) {
      F->fn->instrs[idx].a = midx;
      F->fn->instrs[idx].b = (uint32_t)(e->as.call.n_args + 1u);
    }
    return idx == SIZE_MAX ? 1 : 0;
  }
  if (callee->kind == LANG_EXPR_PATH) {
    if (callee->type != NULL && callee->type->kind == LANG_TYPE_FN) {
      if (lower_expr(F, callee) != 0) {
        return 1;
      }
      return lower_call_args_and_indirect(F, e, callee->type);
    }
    const LangNamePath *p = &callee->as.path.path;
    if (p->count < 2 || p->parts == NULL) {
      fn_issue(F, SIZE_MAX, "E0200", "malformed enum variant path");
      return 1;
    }
    const char *ename = p->parts[p->count - 2u];
    const char *vname = p->parts[p->count - 1u];
    const LangItem *en = mod_find_item(F->L->mod, LANG_ITEM_ENUM, ename);
    if (en == NULL) {
      fn_issue(F, SIZE_MAX, "E0100", "undefined enum '%s'", ename);
      return 1;
    }
    int vidx = enum_variant_index(en, vname);
    if (vidx < 0) {
      fn_issue(F, SIZE_MAX, "E0100", "enum '%s' has no variant '%s'", ename,
               vname);
      return 1;
    }
    const LangVariant *var = &en->as.enum_decl.variants[(size_t)vidx];
    if (e->as.call.n_args != var->n_payload) {
      fn_issue(F, SIZE_MAX, "E0201",
               "enum variant '%s::%s' expects %zu payload value(s), got %zu",
               ename, vname, var->n_payload, e->as.call.n_args);
      return 1;
    }
    uint32_t etype = 0;
    if (lower_expr_type(F, e, &etype) != 0) {
      return 1;
    }
    for (size_t i = 0; i < e->as.call.n_args; i++) {
      if (lower_expr(F, e->as.call.args[i]) != 0) {
        return 1;
      }
    }
    size_t idx = fn_emit(F, LIR_ENUM_NEW, etype, e->span);
    if (idx != SIZE_MAX) {
      F->fn->instrs[idx].a = (uint32_t)vidx;
      F->fn->instrs[idx].b = (uint32_t)e->as.call.n_args;
    }
    return idx == SIZE_MAX ? 1 : 0;
  }
  if (callee->kind != LANG_EXPR_IDENT) {
    if (callee->type != NULL && callee->type->kind == LANG_TYPE_FN) {
      if (lower_expr(F, callee) != 0) {
        return 1;
      }
      return lower_call_args_and_indirect(F, e, callee->type);
    }
    fn_issue(F, SIZE_MAX, "E0200",
             "only direct calls to named functions and function values are "
             "supported");
    return 1;
  }
  if (callee->type != NULL && callee->type->kind == LANG_TYPE_FN) {
    if (lower_expr(F, callee) != 0) {
      return 1;
    }
    return lower_call_args_and_indirect(F, e, callee->type);
  }
  const char *name = callee->as.ident.name;
  int box_user_fn = mod_find_item(F->L->mod, LANG_ITEM_FN, name) != NULL;
  if (!box_user_fn && strcmp(name, "ptr_null") == 0) {
    if (e->as.call.n_args != 0) {
      fn_issue(F, SIZE_MAX, "E0201", "'ptr_null' expects 0 arguments");
      return 1;
    }
    size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].i64 = 0;
    return 0;
  }
  if (!box_user_fn && strcmp(name, "box") == 0) {
    if (e->as.call.n_args != 1 || e->as.call.args[0] == NULL) {
      fn_issue(F, SIZE_MAX, "E0201", "'box' expects 1 argument");
      return 1;
    }
    uint32_t et = 0;
    if (lower_type(F->L, e->as.call.args[0]->type, &et) != 0) {
      return 1;
    }
    if (lower_expr(F, e->as.call.args[0]) != 0) {
      return 1;
    }
    return fn_emit(F, LIR_BOX_NEW, et, e->span) == SIZE_MAX ? 1 : 0;
  }
  if (!box_user_fn && strcmp(name, "box_free") == 0) {
    if (e->as.call.n_args != 1 || e->as.call.args[0] == NULL) {
      fn_issue(F, SIZE_MAX, "E0201", "'box_free' expects 1 argument");
      return 1;
    }
    if (lower_expr(F, e->as.call.args[0]) != 0) {
      return 1;
    }
    return fn_emit(F, LIR_BOX_FREE, LIR_T_I64, e->span) == SIZE_MAX ? 1 : 0;
  }
  if (is_concurrency_builtin_name(name)) {
    if (e->as.call.n_args > 4) {
      fn_issue(F, SIZE_MAX, "E0201", "too many arguments to '%s'", name);
      return 1;
    }
    return lower_concurrency_call(F, e, name);
  }
  if (e->as.call.n_type_args > 0) {
    fn_issue(F, SIZE_MAX, "E0200",
             "generic function calls are not supported by the native backend");
    return 1;
  }
  if (strncmp(name, LANG_STR_OP_PREFIX, strlen(LANG_STR_OP_PREFIX)) == 0) {
    LangIrOp sop = LIR_NOP;
    if (strcmp(name, LANG_STR_OP_PREFIX "lt") == 0) {
      sop = LIR_LT;
    } else if (strcmp(name, LANG_STR_OP_PREFIX "le") == 0) {
      sop = LIR_LE;
    } else if (strcmp(name, LANG_STR_OP_PREFIX "gt") == 0) {
      sop = LIR_GT;
    } else if (strcmp(name, LANG_STR_OP_PREFIX "ge") == 0) {
      sop = LIR_GE;
    }
    if (sop != LIR_NOP) {
      if (e->as.call.n_args != 2) {
        fn_issue(F, SIZE_MAX, "E0201",
                 "string comparison expects 2 arguments, got %zu",
                 e->as.call.n_args);
        return 1;
      }
      for (size_t i = 0; i < 2; i++) {
        if (lower_expr(F, e->as.call.args[i]) != 0) {
          return 1;
        }
      }
      return fn_emit(F, sop, LIR_T_STR, e->span) == SIZE_MAX ? 1 : 0;
    }
  }
  const char *struct_name = name;
  int is_ctor = strncmp(name, LANG_CTOR_PREFIX, strlen(LANG_CTOR_PREFIX)) == 0;
  if (is_ctor) {
    struct_name = name + strlen(LANG_CTOR_PREFIX);
  }
  const LangItem *stdecl =
      mod_find_item(F->L->mod, LANG_ITEM_STRUCT, struct_name);
  const LangItem *fndecl =
      is_ctor ? NULL : mod_find_item(F->L->mod, LANG_ITEM_FN, name);
  if (stdecl != NULL && fndecl == NULL) {
    if (e->as.call.n_args != stdecl->as.struct_decl.n_fields) {
      fn_issue(F, SIZE_MAX, "E0201",
               "struct '%s' expects %zu field value(s), got %zu", struct_name,
               stdecl->as.struct_decl.n_fields, e->as.call.n_args);
      return 1;
    }
    uint32_t stype = 0;
    if (lower_expr_type(F, e, &stype) != 0) {
      return 1;
    }
    if (stype >= F->L->irm->n_types ||
        F->L->irm->types[stype].kind != LIR_T_STRUCT) {
      fn_issue(F, SIZE_MAX, "E0200",
               "struct constructor has non-struct result type");
      return 1;
    }
    for (size_t i = 0; i < e->as.call.n_args; i++) {
      if (lower_expr(F, e->as.call.args[i]) != 0) {
        return 1;
      }
    }
    size_t idx = fn_emit(F, LIR_STRUCT_NEW, stype, e->span);
    if (idx != SIZE_MAX) {
      F->fn->instrs[idx].a = (uint32_t)e->as.call.n_args;
    }
    return idx == SIZE_MAX ? 1 : 0;
  }
  uint32_t fidx = 0;
  int has_fn = find_func_index(F->L, name, &fidx);
  int bidx = lang_ir_builtin_lookup(name);
  if (!has_fn && bidx >= 0) {
    unsigned b = (unsigned)bidx;
    if ((int)e->as.call.n_args != lang_ir_builtin_arity(b)) {
      fn_issue(F, SIZE_MAX, "E0201",
               "builtin '%s' expects %d argument(s), got %zu", name,
               lang_ir_builtin_arity(b), e->as.call.n_args);
      return 1;
    }
    for (size_t i = 0; i < e->as.call.n_args; i++) {
      uint32_t at = 0;
      if (lower_expr_type(F, e->as.call.args[i], &at) != 0) {
        return 1;
      }
      uint32_t want = lang_ir_builtin_arg_type(b, (unsigned)i);
      if (at != want) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "argument type mismatch calling builtin '%s'", name);
        return 1;
      }
      if (lower_expr(F, e->as.call.args[i]) != 0) {
        return 1;
      }
    }
    uint32_t rtype = lang_ir_builtin_ret_type(b);
    size_t idx = fn_emit(F, LIR_CALL_BUILTIN, rtype, e->span);
    if (idx != SIZE_MAX) {
      F->fn->instrs[idx].a = b;
      F->fn->instrs[idx].b = (uint32_t)e->as.call.n_args;
    }
    return idx == SIZE_MAX ? 1 : 0;
  }
  if (!has_fn) {
    const LangItem *gi = mod_find_item(F->L->mod, LANG_ITEM_FN, name);
    if (gi != NULL && gi->n_generics > 0) {
      fn_issue(F, SIZE_MAX, "E0200",
               "generic function '%s' is not supported by the native backend",
               name);
    } else {
      fn_issue(F, SIZE_MAX, "E0100", "undefined function '%s'", name);
    }
    return 1;
  }
  const LangIrFunction *callee_fn = &F->L->irm->funcs[fidx];
  if (e->as.call.n_args != callee_fn->n_params) {
    fn_issue(F, SIZE_MAX, "E0201",
             "function '%s' expects %zu argument(s), got %zu", name,
             callee_fn->n_params, e->as.call.n_args);
    return 1;
  }
  for (size_t i = 0; i < e->as.call.n_args; i++) {
    const LangExpr *arg = e->as.call.args[i];
    int pmove = fndecl != NULL && i < fndecl->as.fn.n_params &&
                fndecl->as.fn.params[i].is_move;
    int explicit_move =
        arg != NULL && arg->kind == LANG_EXPR_UNARY &&
        arg->as.unary.op == LANG_UN_MOVE;
    int has_dyn = 0;
    if (pmove && !explicit_move && arg != NULL &&
        (arg->kind == LANG_EXPR_FIELD || arg->kind == LANG_EXPR_INDEX) &&
        expr_has_dynamic_drop_index(F, arg, &has_dyn) && has_dyn) {
      if (fn_lower_dynamic_move(F, arg, arg->span) != 0) {
        return 1;
      }
      continue;
    }
    if (lower_expr(F, arg) != 0) {
      return 1;
    }
    if (pmove && !explicit_move &&
        fn_mark_moved_expr(F, arg, arg->span) != 0) {
      return 1;
    }
  }
  size_t idx = fn_emit(F, LIR_CALL, callee_fn->ret_type, e->span);
  if (idx != SIZE_MAX) {
    F->fn->instrs[idx].a = fidx;
    F->fn->instrs[idx].b = (uint32_t)e->as.call.n_args;
  }
  return idx == SIZE_MAX ? 1 : 0;
}

static int ir_field_index(const LangIrModule *m, uint32_t stype,
                          const char *name) {
  if (m == NULL || stype >= m->n_types ||
      m->types[stype].kind != LIR_T_STRUCT || name == NULL) {
    return -1;
  }
  const LangIrType *t = &m->types[stype];
  for (uint32_t i = 0; i < t->n_fields; i++) {
    if (t->fields[i].name != NULL && strcmp(t->fields[i].name, name) == 0) {
      return (int)i;
    }
  }
  return -1;
}

#define LIR_MAX_ASSIGN_PATH 64u

typedef struct AssignSeg {
  int is_index;
  const LangExpr *index_expr;
  LangSpan span;
  uint32_t container_type;
  uint32_t value_type;
  uint32_t field_index;
  uint32_t idx_type;
  uint32_t idx_slot;
} AssignSeg;

/* Decompose an assignable lvalue into its root local/global name and a
 * root-to-leaf path of field/index segments. */
static int collect_assign_path(FnLower *F, const LangExpr *e,
                               const char **out_root, uint32_t *out_root_type,
                               AssignSeg *segs, size_t *out_nsegs) {
  if (e == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "missing assignment target");
    return 1;
  }
  if (e->kind == LANG_EXPR_IDENT) {
    const char *name = e->as.ident.name;
    uint32_t slot = 0;
    if (fn_find_local(F, name, &slot)) {
      *out_root = name;
      *out_root_type = F->fn->locals[slot].type;
      return 0;
    }
    uint32_t gidx = 0;
    if (fn_find_global(F->L, name, &gidx)) {
      *out_root = name;
      *out_root_type = F->L->irm->globals[gidx].type;
      return 0;
    }
    fn_issue(F, SIZE_MAX, "E0200",
             "cannot assign to '%s' in lowerer", name);
    return 1;
  }
  if (e->kind == LANG_EXPR_FIELD) {
    if (collect_assign_path(F, e->as.field.base, out_root, out_root_type,
                            segs, out_nsegs) != 0) {
      return 1;
    }
    uint32_t stype = 0;
    if (lower_expr_type(F, e->as.field.base, &stype) != 0) {
      return 1;
    }
    if (stype >= F->L->irm->n_types ||
        F->L->irm->types[stype].kind != LIR_T_STRUCT) {
      fn_issue(F, SIZE_MAX, "E0200", "field assignment on non-struct value");
      return 1;
    }
    int fi = ir_field_index(F->L->irm, stype, e->as.field.field);
    if (fi < 0) {
      fn_issue(F, SIZE_MAX, "E0100", "struct has no field '%s'",
               e->as.field.field);
      return 1;
    }
    uint32_t ftype = 0;
    if (lower_expr_type(F, e, &ftype) != 0) {
      return 1;
    }
    if (*out_nsegs >= LIR_MAX_ASSIGN_PATH) {
      fn_issue(F, SIZE_MAX, "E0200", "assignment target path too deep");
      return 1;
    }
    AssignSeg *sg = &segs[*out_nsegs];
    memset(sg, 0, sizeof(*sg));
    sg->is_index = 0;
    sg->span = e->span;
    sg->container_type = stype;
    sg->value_type = ftype;
    sg->field_index = (uint32_t)fi;
    (*out_nsegs)++;
    return 0;
  }
  if (e->kind == LANG_EXPR_INDEX) {
    if (collect_assign_path(F, e->as.index.base, out_root, out_root_type,
                            segs, out_nsegs) != 0) {
      return 1;
    }
    uint32_t atype = 0;
    if (lower_expr_type(F, e->as.index.base, &atype) != 0) {
      return 1;
    }
    if (atype >= F->L->irm->n_types ||
        F->L->irm->types[atype].kind != LIR_T_ARRAY) {
      fn_issue(F, SIZE_MAX, "E0200",
               "indexed assignment requires an array");
      return 1;
    }
    uint32_t etype = 0;
    if (lower_expr_type(F, e, &etype) != 0) {
      return 1;
    }
    if (*out_nsegs >= LIR_MAX_ASSIGN_PATH) {
      fn_issue(F, SIZE_MAX, "E0200", "assignment target path too deep");
      return 1;
    }
    AssignSeg *sg = &segs[*out_nsegs];
    memset(sg, 0, sizeof(*sg));
    sg->is_index = 1;
    sg->index_expr = e->as.index.index;
    sg->span = e->span;
    sg->container_type = atype;
    sg->value_type = etype;
    (*out_nsegs)++;
    return 0;
  }
  fn_issue(F, SIZE_MAX, "E0200",
           "expression is not a storable local/field/index lvalue");
  return 1;
}


/* Lower the underlying (non-view) IR type of a Lang view type. */
static int lower_view_underlying_ir(FnLower *F, const LangType *view_t,
                                    uint32_t *out) {
  if (view_t == NULL || !view_t->is_view) {
    fn_issue(F, SIZE_MAX, "E0000", "expected view type in lowering");
    return 1;
  }
  LangType copy = *view_t;
  copy.is_view = 0;
  copy.view_mut = 0;
  return lower_type(F->L, &copy, out);
}

static int lvalue_uses_view(const LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  if (e->kind == LANG_EXPR_UNARY && e->as.unary.op == LANG_UN_DEREF) {
    const LangType *ot = e->as.unary.operand != NULL
                             ? e->as.unary.operand->type
                             : NULL;
    if (ot != NULL && (ot->is_view || ot->is_ptr)) {
      return 1;
    }
    return lvalue_uses_view(e->as.unary.operand);
  }
  if (e->kind == LANG_EXPR_FIELD) {
    return lvalue_uses_view(e->as.field.base);
  }
  if (e->kind == LANG_EXPR_INDEX) {
    if (e->as.index.base != NULL && e->as.index.base->type != NULL &&
        e->as.index.base->type->is_view) {
      return 1;
    }
    return lvalue_uses_view(e->as.index.base);
  }
  if (e->kind == LANG_EXPR_UNARY &&
      (e->as.unary.op == LANG_UN_MUT || e->as.unary.op == LANG_UN_MOVE)) {
    return lvalue_uses_view(e->as.unary.operand);
  }
  return 0;
}

/* Push the I64 storage address of lvalue `e` according to the native value
 * layout (x64/arm64 holes store handles, LLVM backends translate their own
 * aggregate layouts through the same IR ops). */
static int lower_lvalue_addr(FnLower *F, const LangExpr *e, int write_access) {
  if (e == NULL || F->failed) {
    return 1;
  }
  if (e->kind == LANG_EXPR_IDENT) {
    uint32_t slot = 0;
    uint32_t gidx = 0;
    if (fn_find_local(F, e->as.ident.name, &slot)) {
      size_t idx = fn_emit(F, LIR_LADDR_LOCAL, LIR_T_I64, e->span);
      if (idx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[idx].a = slot;
      return 0;
    }
    if (fn_find_global(F->L, e->as.ident.name, &gidx)) {
      size_t idx = fn_emit(F, LIR_LADDR_GLOBAL, LIR_T_I64, e->span);
      if (idx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[idx].a = gidx;
      return 0;
    }
    fn_issue(F, SIZE_MAX, "E0100", "unresolved name '%s'",
             e->as.ident.name);
    return 1;
  }
  if (e->kind == LANG_EXPR_UNARY &&
      (e->as.unary.op == LANG_UN_MUT || e->as.unary.op == LANG_UN_MOVE)) {
    return lower_lvalue_addr(F, e->as.unary.operand, write_access);
  }
  if (e->kind == LANG_EXPR_UNARY && e->as.unary.op == LANG_UN_DEREF) {
    const LangType *ot = e->as.unary.operand != NULL
                             ? e->as.unary.operand->type
                             : NULL;
    if (ot != NULL && ot->is_ptr) {
      /* `*p` lvalue uses the raw address stored in `p` directly. */
      return lower_expr(F, e->as.unary.operand);
    }
    if (ot != NULL && lang_type_is_box(ot, NULL)) {
      /* Box handles are pointers to the boxed payload in native IR. */
      return lower_expr(F, e->as.unary.operand);
    }
    if (ot == NULL || !ot->is_view) {
      fn_issue(F, SIZE_MAX, "E0200",
               "dereference lvalue requires a view in the native backend");
      return 1;
    }
    uint32_t ut = 0;
    if (ot->kind == LANG_TYPE_ARRAY && ot->array_len < 0) {
      ut = LIR_T_I64;
    } else if (lower_view_underlying_ir(F, ot, &ut) != 0) {
      return 1;
    }
    if (lower_expr(F, e->as.unary.operand) != 0) {
      return 1;
    }
    size_t ti = fn_emit(F, LIR_VIEW_TARGET, ut, e->span);
    if (ti == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ti].a = write_access ? 1u : 0u;
    return 0;
  }
  if (e->kind == LANG_EXPR_FIELD) {
    const LangExpr *base = e->as.field.base;
    const LangType *bt = base != NULL ? base->type : NULL;
    if (bt == NULL || bt->kind != LANG_TYPE_NAMED) {
      fn_issue(F, SIZE_MAX, "E0200", "field address on non-struct value");
      return 1;
    }
    LangType stcopy = *bt;
    stcopy.is_view = 0;
    stcopy.view_mut = 0;
    uint32_t stype = 0;
    if (lower_type(F->L, &stcopy, &stype) != 0) {
      return 1;
    }
    if (stype >= F->L->irm->n_types ||
        F->L->irm->types[stype].kind != LIR_T_STRUCT) {
      fn_issue(F, SIZE_MAX, "E0200", "field address on non-struct value");
      return 1;
    }
    int fi = ir_field_index(F->L->irm, stype, e->as.field.field);
    if (fi < 0) {
      fn_issue(F, SIZE_MAX, "E0100", "struct has no field '%s'",
               e->as.field.field);
      return 1;
    }
    if (bt->is_view) {
      /* `view_struct.field`: obtain the target storage of the view. */
      uint32_t ut = 0;
      if (lower_view_underlying_ir(F, bt, &ut) != 0) {
        return 1;
      }
      if (lower_expr(F, base) != 0) {
        return 1;
      }
      size_t ti = fn_emit(F, LIR_VIEW_TARGET, ut, base->span);
      if (ti == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ti].a = write_access ? 1u : 0u;
    } else if (lower_lvalue_addr(F, base, write_access) != 0) {
      return 1;
    }
    size_t idx = fn_emit(F, LIR_LFIELD_ADDR, stype, e->span);
    if (idx == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[idx].a = (uint32_t)fi;
    return 0;
  }
  if (e->kind == LANG_EXPR_INDEX) {
    const LangExpr *base = e->as.index.base;
    const LangType *bt = base != NULL ? base->type : NULL;
    if (bt == NULL || bt->kind != LANG_TYPE_ARRAY) {
      fn_issue(F, SIZE_MAX, "E0200", "index address on non-array value");
      return 1;
    }
    uint32_t elem = 0;
    if (lower_type(F->L, bt->elem, &elem) != 0) {
      return 1;
    }
    if (bt->is_view) {
      if (lower_expr(F, base) != 0 ||
          lower_expr(F, e->as.index.index) != 0) {
        return 1;
      }
      size_t ia = fn_emit(F, LIR_VIEW_INDEX_ADDR, elem, e->span);
      if (ia == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ia].a = write_access ? 1u : 0u;
      return 0;
    }
    uint32_t atype = 0;
    if (lower_type(F->L, bt, &atype) != 0) {
      return 1;
    }
    if (lower_lvalue_addr(F, base, write_access) != 0 ||
        lower_expr(F, e->as.index.index) != 0) {
      return 1;
    }
    return fn_emit(F, LIR_LARRAY_ADDR, atype, e->span) == SIZE_MAX ? 1 : 0;
  }
  fn_issue(F, SIZE_MAX, "E0200",
           "expression is not an addressable lvalue");
  return 1;
}

/* Classify the storage owner of a borrowed lvalue for runtime lifetime
 * checks.  Returns owner kind 0=static/unknown, 1=current stack frame,
 * 2=Box heap cell, 3=reborrow inheriting from an existing view. */
static int view_owner_plan(FnLower *F, const LangExpr *e,
                           const LangExpr **out_owner, int *out_kind) {
  *out_owner = NULL;
  *out_kind = 0;
  if (e == NULL) {
    return 0;
  }
  if (e->kind == LANG_EXPR_UNARY &&
      (e->as.unary.op == LANG_UN_MUT || e->as.unary.op == LANG_UN_MOVE)) {
    return view_owner_plan(F, e->as.unary.operand, out_owner, out_kind);
  }
  if (e->kind == LANG_EXPR_UNARY && e->as.unary.op == LANG_UN_DEREF) {
    const LangExpr *op = e->as.unary.operand;
    const LangType *ot = op != NULL ? op->type : NULL;
    if (ot != NULL && ot->is_view) {
      *out_owner = op;
      *out_kind = 3;
      return 0;
    }
    if (ot != NULL && lang_type_is_box(ot, NULL)) {
      *out_owner = op;
      *out_kind = 2;
      return 0;
    }
    return 0;
  }
  if (e->kind == LANG_EXPR_FIELD) {
    const LangExpr *base = e->as.field.base;
    const LangType *bt = base != NULL ? base->type : NULL;
    if (bt != NULL && bt->is_view) {
      if (base->kind == LANG_EXPR_UNARY &&
          base->as.unary.op == LANG_UN_DEREF) {
        *out_owner = base->as.unary.operand;
      } else {
        *out_owner = base;
      }
      *out_kind = 3;
      return 0;
    }
    if (view_owner_plan(F, base, out_owner, out_kind) != 0) {
      return 1;
    }
    if (*out_kind == 1) {
      *out_kind = 0;
    }
    return 0;
  }
  if (e->kind == LANG_EXPR_INDEX) {
    const LangExpr *base = e->as.index.base;
    const LangType *bt = base != NULL ? base->type : NULL;
    if (bt != NULL && bt->is_view) {
      if (base->kind == LANG_EXPR_UNARY &&
          base->as.unary.op == LANG_UN_DEREF) {
        *out_owner = base->as.unary.operand;
      } else {
        *out_owner = base;
      }
      *out_kind = 3;
      return 0;
    }
    if (view_owner_plan(F, base, out_owner, out_kind) != 0) {
      return 1;
    }
    if (*out_kind == 1) {
      *out_kind = 0;
    }
    return 0;
  }
  if (e->kind == LANG_EXPR_IDENT) {
    uint32_t slot = 0;
    if (fn_find_local(F, e->as.ident.name, &slot)) {
      *out_kind = 1;
    } else {
      *out_kind = 0;
    }
    return 0;
  }
  return 0;
}

static int expr_has_side_effects(const LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
    case LANG_EXPR_PATH:
      return 0;
    case LANG_EXPR_FIELD:
      return expr_has_side_effects(e->as.field.base);
    case LANG_EXPR_INDEX:
      return expr_has_side_effects(e->as.index.base) ||
             expr_has_side_effects(e->as.index.index);
    case LANG_EXPR_UNARY:
      return expr_has_side_effects(e->as.unary.operand);
    default:
      return 1;
  }
}

/* Lower `&place` / `&mut place` into a freshly allocated view descriptor. */
static int lower_view_new(FnLower *F, const LangExpr *e) {
  const LangExpr *operand = e->as.unary.operand;
  const LangType *ot = operand != NULL ? operand->type : NULL;
  if (ot == NULL) {
    fn_issue(F, SIZE_MAX, "E0200", "missing address operand type");
    return 1;
  }
  uint32_t mut = e->as.unary.op == LANG_UN_ADDR_MUT ? 1u : 0u;
  if (ot->is_view) {
    /* Reborrowing an existing view aliases the same handle. */
    return lower_expr(F, operand);
  }
  uint32_t vt = 0;
  uint32_t len = 0;
  if (ot->kind == LANG_TYPE_ARRAY) {
    if (lower_type(F->L, ot, &vt) != 0) {
      return 1;
    }
    len = ot->array_len >= 0 ? (uint32_t)ot->array_len : 0u;
  } else {
    if (lower_view_underlying_ir(F, e->type, &vt) != 0) {
      return 1;
    }
  }
  const LangExpr *owner = NULL;
  int kind = 0;
  if (view_owner_plan(F, operand, &owner, &kind) != 0) {
    return 1;
  }
  if ((kind == 2 || kind == 3) && owner != NULL) {
    if (expr_has_side_effects(owner)) {
      fn_issue(F, SIZE_MAX, "E0200",
               "borrowing through a temporary Box or view expression is not "
               "supported");
      return 1;
    }
    if (lower_expr(F, owner) != 0) {
      return 1;
    }
  } else if (kind == 1 && F->has_view_token) {
    size_t ti = fn_emit(F, LIR_LADDR_LOCAL, LIR_T_I64, e->span);
    if (ti == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ti].a = F->view_token_slot;
  } else {
    size_t zi = fn_emit(F, LIR_PUSH_I64, LIR_T_I64, e->span);
    if (zi == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[zi].i64 = 0;
  }
  if (lower_lvalue_addr(F, operand, mut ? 1 : 0) != 0) {
    return 1;
  }
  size_t idx = fn_emit(F, LIR_VIEW_NEW, vt, e->span);
  if (idx == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[idx].a = len;
  F->fn->instrs[idx].b = mut;
  F->fn->instrs[idx].u64 = (uint64_t)kind;
  return 0;
}

/* Push the value of the lvalue rooted at `root` after applying the first
 * `count` segments (all index operands are read from saved temp slots). */
static int lower_path_load_prefix(FnLower *F, const char *root,
                                  const AssignSeg *segs, size_t count) {
  if (lower_ident_load(F, root, NULL, (LangSpan){0}) != 0) {
    return 1;
  }
  for (size_t i = 0; i < count; i++) {
    const AssignSeg *sg = &segs[i];
    if (sg->is_index) {
      size_t li = fn_emit(F, LIR_LOAD_LOCAL, sg->idx_type, sg->span);
      if (li == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[li].a = sg->idx_slot;
      if (fn_emit(F, LIR_ARRAY_GET, sg->container_type, sg->span) ==
          SIZE_MAX) {
        return 1;
      }
    } else {
      size_t gi = fn_emit(F, LIR_STRUCT_GET, sg->container_type, sg->span);
      if (gi == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[gi].a = sg->field_index;
    }
  }
  return 0;
}

/* Consume a value for segment `k` from the stack and write it through the
 * root. Produces no stack result. */
static int lower_path_store(FnLower *F, const char *root, uint32_t root_type,
                            const AssignSeg *segs, size_t k) {
  const AssignSeg *sg = &segs[k];
  uint32_t tmp = 0;
  char nm[32];
  (void)snprintf(nm, sizeof(nm), "$wv%zu", k);
  if (fn_add_local(F, nm, sg->value_type, &tmp) != 0) {
    return 1;
  }
  size_t st = fn_emit(F, LIR_STORE_LOCAL, sg->value_type, sg->span);
  if (st == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st].a = tmp;
  if (lower_path_load_prefix(F, root, segs, k) != 0) {
    return 1;
  }
  if (sg->is_index) {
    size_t li = fn_emit(F, LIR_LOAD_LOCAL, sg->idx_type, sg->span);
    if (li == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[li].a = sg->idx_slot;
  }
  size_t ld = fn_emit(F, LIR_LOAD_LOCAL, sg->value_type, sg->span);
  if (ld == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ld].a = tmp;
  if (sg->is_index) {
    if (fn_emit(F, LIR_ARRAY_SET, sg->container_type, sg->span) ==
        SIZE_MAX) {
      return 1;
    }
  } else {
    size_t si = fn_emit(F, LIR_STRUCT_SET, sg->container_type, sg->span);
    if (si == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[si].a = sg->field_index;
  }
  if (k == 0) {
    uint32_t slot = 0;
    uint32_t gidx = 0;
    if (fn_find_local(F, root, &slot)) {
      if (F->fn->locals[slot].type != root_type) {
        fn_issue(F, SIZE_MAX, "E0000", "local store type mismatch");
        return 1;
      }
      size_t si = fn_emit(F, LIR_STORE_LOCAL, root_type, sg->span);
      if (si == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[si].a = slot;
      return 0;
    }
    if (fn_find_global(F->L, root, &gidx)) {
      if (F->L->irm->globals[gidx].type != root_type) {
        fn_issue(F, SIZE_MAX, "E0000", "global store type mismatch");
        return 1;
      }
      size_t si = fn_emit(F, LIR_STORE_GLOBAL, root_type, sg->span);
      if (si == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[si].a = gidx;
      return 0;
    }
    fn_issue(F, SIZE_MAX, "E0100", "unresolved name '%s'", root);
    return 1;
  }
  return lower_path_store(F, root, root_type, segs, k - 1u);
}

/* Collect an assignment path of the form `(*box).field[i]...` rooted at a
 * Box[T] dereference. Returns 1 when the target is rooted at `*box`, 0 when
 * it is not (so the ordinary local/field/index path handles it), -1 on error.
 * Segments are returned root-to-leaf in `segs`. */
static int collect_box_assign_path(FnLower *F, const LangExpr *target,
                                   const LangExpr **out_box, uint32_t *out_elem_ir,
                                   AssignSeg *segs, size_t *out_nsegs) {
  const LangExpr *cur = target;
  AssignSeg tmp[LIR_MAX_ASSIGN_PATH];
  size_t ntmp = 0;
  while (cur != NULL && (cur->kind == LANG_EXPR_FIELD ||
                         cur->kind == LANG_EXPR_INDEX)) {
    const LangExpr *base = cur->kind == LANG_EXPR_FIELD
                               ? cur->as.field.base
                               : cur->as.index.base;
    AssignSeg sg;
    memset(&sg, 0, sizeof(sg));
    if (cur->kind == LANG_EXPR_FIELD) {
      if (base != NULL && base->type != NULL && base->type->is_view) {
        return 0;
      }
      uint32_t stype = 0;
      if (lower_expr_type(F, base, &stype) != 0) {
        return -1;
      }
      if (stype >= F->L->irm->n_types ||
          F->L->irm->types[stype].kind != LIR_T_STRUCT) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "field assignment on non-struct value");
        return -1;
      }
      int fi = ir_field_index(F->L->irm, stype, cur->as.field.field);
      if (fi < 0) {
        fn_issue(F, SIZE_MAX, "E0100", "struct has no field '%s'",
                 cur->as.field.field);
        return -1;
      }
      uint32_t ftype = 0;
      if (lower_expr_type(F, cur, &ftype) != 0) {
        return -1;
      }
      sg.is_index = 0;
      sg.span = cur->span;
      sg.container_type = stype;
      sg.value_type = ftype;
      sg.field_index = (uint32_t)fi;
    } else {
      if (base != NULL && base->type != NULL && base->type->is_view) {
        return 0;
      }
      uint32_t atype = 0;
      if (lower_expr_type(F, base, &atype) != 0) {
        return -1;
      }
      if (atype >= F->L->irm->n_types ||
          F->L->irm->types[atype].kind != LIR_T_ARRAY) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "indexed assignment requires an array");
        return -1;
      }
      uint32_t etype = 0;
      if (lower_expr_type(F, cur, &etype) != 0) {
        return -1;
      }
      sg.is_index = 1;
      sg.index_expr = cur->as.index.index;
      sg.span = cur->span;
      sg.container_type = atype;
      sg.value_type = etype;
    }
    if (ntmp >= LIR_MAX_ASSIGN_PATH) {
      fn_issue(F, SIZE_MAX, "E0200", "assignment target path too deep");
      return -1;
    }
    tmp[ntmp++] = sg;
    cur = base;
  }
  if (cur == NULL || cur->kind != LANG_EXPR_UNARY ||
      cur->as.unary.op != LANG_UN_DEREF) {
    return 0;
  }
  const LangExpr *box = cur->as.unary.operand;
  const LangType *bt = box != NULL ? box->type : NULL;
  if (bt == NULL || !lang_type_is_box(bt, NULL)) {
    return 0;
  }
  uint32_t elem_ir = 0;
  if (lower_type(F->L, bt->generic_args[0], &elem_ir) != 0) {
    return -1;
  }
  for (size_t i = 0; i < ntmp; i++) {
    segs[i] = tmp[ntmp - 1u - i];
  }
  *out_nsegs = ntmp;
  *out_box = box;
  *out_elem_ir = elem_ir;
  return 1;
}

/* Load the box element through `count` root-to-leaf segments. */
static int lower_box_load_prefix(FnLower *F, uint32_t box_slot,
                                 uint32_t elem_type, const AssignSeg *segs,
                                 size_t count) {
  size_t ld = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, (LangSpan){0});
  if (ld == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ld].a = box_slot;
  if (fn_emit(F, LIR_BOX_GET, elem_type, (LangSpan){0}) == SIZE_MAX) {
    return 1;
  }
  for (size_t i = 0; i < count; i++) {
    const AssignSeg *sg = &segs[i];
    if (sg->is_index) {
      size_t li = fn_emit(F, LIR_LOAD_LOCAL, sg->idx_type, sg->span);
      if (li == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[li].a = sg->idx_slot;
      if (fn_emit(F, LIR_ARRAY_GET, sg->container_type, sg->span) ==
          SIZE_MAX) {
        return 1;
      }
    } else {
      size_t gi = fn_emit(F, LIR_STRUCT_GET, sg->container_type, sg->span);
      if (gi == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[gi].a = sg->field_index;
    }
  }
  return 0;
}

/* Consume a value for segment `k` from the stack and write it back through
 * the box root. Produces no stack result. */
static int lower_box_path_store(FnLower *F, uint32_t box_slot,
                                uint32_t elem_type, const AssignSeg *segs,
                                size_t k) {
  const AssignSeg *sg = &segs[k];
  uint32_t tmp = 0;
  char nm[32];
  (void)snprintf(nm, sizeof(nm), "$bwv%zu", k);
  if (fn_add_local(F, nm, sg->value_type, &tmp) != 0) {
    return 1;
  }
  size_t st = fn_emit(F, LIR_STORE_LOCAL, sg->value_type, sg->span);
  if (st == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st].a = tmp;
  if (lower_box_load_prefix(F, box_slot, elem_type, segs, k) != 0) {
    return 1;
  }
  if (sg->is_index) {
    size_t li = fn_emit(F, LIR_LOAD_LOCAL, sg->idx_type, sg->span);
    if (li == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[li].a = sg->idx_slot;
  }
  size_t ld = fn_emit(F, LIR_LOAD_LOCAL, sg->value_type, sg->span);
  if (ld == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ld].a = tmp;
  if (sg->is_index) {
    if (fn_emit(F, LIR_ARRAY_SET, sg->container_type, sg->span) ==
        SIZE_MAX) {
      return 1;
    }
  } else {
    size_t si = fn_emit(F, LIR_STRUCT_SET, sg->container_type, sg->span);
    if (si == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[si].a = sg->field_index;
  }
  if (k == 0) {
    uint32_t new_slot = 0;
    if (fn_add_local(F, "$bnew", elem_type, &new_slot) != 0) {
      return 1;
    }
    size_t sn = fn_emit(F, LIR_STORE_LOCAL, elem_type, sg->span);
    if (sn == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[sn].a = new_slot;
    size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, sg->span);
    if (lb == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lb].a = box_slot;
    size_t lv = fn_emit(F, LIR_LOAD_LOCAL, elem_type, sg->span);
    if (lv == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lv].a = new_slot;
    if (fn_emit(F, LIR_BOX_SET, elem_type, sg->span) == SIZE_MAX) {
      return 1;
    }
    if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, sg->span) == SIZE_MAX) {
      return 1;
    }
    return 0;
  }
  return lower_box_path_store(F, box_slot, elem_type, segs, k - 1u);
}

static int lower_assign(FnLower *F, const LangExpr *e) {
  const LangExpr *target = e->as.assign.target;
  const LangExpr *value = e->as.assign.value;
  if (target == NULL || value == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "malformed assignment");
    return 1;
  }
  if (target->kind != LANG_EXPR_IDENT && target->type != NULL &&
      ir_lang_type_needs_drop_rec(F->L, target->type, 0u)) {
    FnFieldPathInfo tpi;
    int tfound = 0;
    (void)fn_collect_field_path(F, target, &tpi, &tfound);
    if (!tfound || lvalue_uses_view(target)) {
      fn_issue(F, SIZE_MAX, "E0200",
               "overwrite of a drop-typed place through a view, Box, or "
               "non-local root is not supported");
      return 1;
    }
  }
  if (target->kind == LANG_EXPR_IDENT) {
    const char *name = target->as.ident.name;
    uint32_t slot = 0;
    uint32_t gidx = 0;
    int is_local = fn_find_local(F, name, &slot);
    int is_global = !is_local && fn_find_global(F->L, name, &gidx);
    if (!is_local && !is_global) {
      fn_issue(F, SIZE_MAX, "E0200",
               "cannot assign to '%s' in lowerer", name);
      return 1;
    }
    uint32_t ttype = is_local ? F->fn->locals[slot].type
                              : F->L->irm->globals[gidx].type;
    DropEntry *tdrop =
        is_local ? fn_find_drop_for_slot(F, slot) : NULL;
    if (tdrop != NULL) {
      uint32_t tmp_result = 0;
      if (fn_add_local(F, "$assign_drop", ttype, &tmp_result) != 0) {
        return 1;
      }
      if (lower_expr_implicit_move(F, value) != 0) {
        return 1;
      }
      size_t str = fn_emit(F, LIR_STORE_LOCAL, ttype, value->span);
      if (str == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[str].a = tmp_result;
      tdrop = fn_find_drop_for_slot(F, slot);
      if (tdrop == NULL || fn_emit_drop_one(F, tdrop, target->span) != 0) {
        return 1;
      }
      size_t ld = fn_emit(F, LIR_LOAD_LOCAL, ttype, e->span);
      if (ld == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ld].a = tmp_result;
      size_t didx = fn_emit(F, LIR_DUP, LANG_IR_NO_INDEX, e->span);
      if (didx == SIZE_MAX) {
        return 1;
      }
      size_t sidx = fn_emit(F, LIR_STORE_LOCAL, ttype, target->span);
      if (sidx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[sidx].a = slot;
      return fn_set_entry_flags(F, tdrop, 1, e->span);
    }
    if (lower_expr_implicit_move(F, value) != 0) {
      return 1;
    }
    size_t didx = fn_emit(F, LIR_DUP, LANG_IR_NO_INDEX, e->span);
    if (didx == SIZE_MAX) {
      return 1;
    }
    size_t sidx = fn_emit(F,
                          is_local ? LIR_STORE_LOCAL : LIR_STORE_GLOBAL,
                          ttype, target->span);
    if (sidx == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[sidx].a = is_local ? slot : gidx;
    return 0;
  }
  const LangExpr *box_expr = NULL;
  uint32_t box_elem_type = 0;
  AssignSeg box_segs[LIR_MAX_ASSIGN_PATH];
  size_t nboxsegs = 0;
  int box_path = collect_box_assign_path(F, target, &box_expr,
                                         &box_elem_type, box_segs,
                                         &nboxsegs);
  if (box_path < 0) {
    return 1;
  }
  if (box_path == 1) {
    uint32_t target_type = 0;
    if (lower_expr_type(F, target, &target_type) != 0) {
      return 1;
    }
    uint32_t tmp_result = 0;
    uint32_t tmp_box = 0;
    if (fn_add_local(F, "$boxres", target_type, &tmp_result) != 0 ||
        fn_add_local(F, "$box", LIR_T_I64, &tmp_box) != 0) {
      return 1;
    }
    /* Evaluate the RHS first, matching the VM's assignment order. */
    if (lower_expr_implicit_move(F, value) != 0) {
      return 1;
    }
    size_t str = fn_emit(F, LIR_STORE_LOCAL, target_type, value->span);
    if (str == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[str].a = tmp_result;
    if (lower_expr(F, box_expr) != 0) {
      return 1;
    }
    size_t stb = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I64, box_expr->span);
    if (stb == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[stb].a = tmp_box;
    for (size_t i = 0; i < nboxsegs; i++) {
      AssignSeg *sg = &box_segs[i];
      if (!sg->is_index) {
        continue;
      }
      if (sg->index_expr == NULL ||
          lower_expr_type(F, sg->index_expr, &sg->idx_type) != 0) {
        return 1;
      }
      if (!lang_ir_type_is_integer(F->L->irm, sg->idx_type)) {
        fn_issue(F, SIZE_MAX, "E0200", "array index must be an integer");
        return 1;
      }
      char nm[32];
      (void)snprintf(nm, sizeof(nm), "$bidx%zu", i);
      if (fn_add_local(F, nm, sg->idx_type, &sg->idx_slot) != 0) {
        return 1;
      }
      if (lower_expr(F, sg->index_expr) != 0) {
        return 1;
      }
      size_t sti = fn_emit(F, LIR_STORE_LOCAL, sg->idx_type,
                           sg->index_expr->span);
      if (sti == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[sti].a = sg->idx_slot;
    }
    if (nboxsegs == 0) {
      size_t lb = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I64, target->span);
      if (lb == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lb].a = tmp_box;
      size_t lv = fn_emit(F, LIR_LOAD_LOCAL, target_type, target->span);
      if (lv == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lv].a = tmp_result;
      if (fn_emit(F, LIR_BOX_SET, box_elem_type, target->span) == SIZE_MAX) {
        return 1;
      }
      if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, target->span) == SIZE_MAX) {
        return 1;
      }
    } else {
      if (box_segs[nboxsegs - 1u].value_type != target_type) {
        fn_issue(F, SIZE_MAX, "E0000", "assignment path type mismatch");
        return 1;
      }
      size_t lv = fn_emit(F, LIR_LOAD_LOCAL, target_type, target->span);
      if (lv == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lv].a = tmp_result;
      if (lower_box_path_store(F, tmp_box, box_elem_type, box_segs,
                               nboxsegs - 1u) != 0) {
        return 1;
      }
    }
    size_t lres = fn_emit(F, LIR_LOAD_LOCAL, target_type, e->span);
    if (lres == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lres].a = tmp_result;
    return 0;
  }
  if (lvalue_uses_view(target)) {
    uint32_t target_type = 0;
    if (lower_expr_type(F, target, &target_type) != 0) {
      return 1;
    }
    uint32_t tmp_result = 0;
    if (fn_add_local(F, "$vassign_result", target_type, &tmp_result) != 0) {
      return 1;
    }
    /* Evaluate the RHS first, matching the VM's assignment order. */
    if (lower_expr_implicit_move(F, value) != 0) {
      return 1;
    }
    size_t str = fn_emit(F, LIR_STORE_LOCAL, target_type, value->span);
    if (str == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[str].a = tmp_result;
    if (lower_lvalue_addr(F, target, 1) != 0) {
      return 1;
    }
    size_t ld = fn_emit(F, LIR_LOAD_LOCAL, target_type, target->span);
    if (ld == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ld].a = tmp_result;
    if (fn_emit(F, LIR_PTR_STORE, target_type, e->span) == SIZE_MAX) {
      return 1;
    }
    return 0;
  }
  const char *root = NULL;
  uint32_t root_type = 0;
  AssignSeg segs[LIR_MAX_ASSIGN_PATH];
  size_t nsegs = 0;
  if (collect_assign_path(F, target, &root, &root_type, segs, &nsegs) != 0) {
    return 1;
  }
  uint32_t target_type = 0;
  if (lower_expr_type(F, target, &target_type) != 0) {
    return 1;
  }
  uint32_t tmp_result = 0;
  if (fn_add_local(F, "$assign_result", target_type, &tmp_result) != 0) {
    return 1;
  }
  /* Evaluate the RHS first, matching the VM's assignment order. */
  if (lower_expr_implicit_move(F, value) != 0) {
    return 1;
  }
  size_t str = fn_emit(F, LIR_STORE_LOCAL, target_type, value->span);
  if (str == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[str].a = tmp_result;
  /* Evaluate index operands root-to-leaf once and keep them in temporaries
   * so nested updates never re-execute index expressions. */
  for (size_t i = 0; i < nsegs; i++) {
    AssignSeg *sg = &segs[i];
    if (!sg->is_index) {
      continue;
    }
    if (sg->index_expr == NULL ||
        lower_expr_type(F, sg->index_expr, &sg->idx_type) != 0) {
      return 1;
    }
    if (!lang_ir_type_is_integer(F->L->irm, sg->idx_type)) {
      fn_issue(F, SIZE_MAX, "E0200", "array index must be an integer");
      return 1;
    }
    char nm[32];
    (void)snprintf(nm, sizeof(nm), "$idx%zu", i);
    if (fn_add_local(F, nm, sg->idx_type, &sg->idx_slot) != 0) {
      return 1;
    }
    if (lower_expr(F, sg->index_expr) != 0) {
      return 1;
    }
    size_t sti = fn_emit(F, LIR_STORE_LOCAL, sg->idx_type,
                         sg->index_expr->span);
    if (sti == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[sti].a = sg->idx_slot;
  }
  const DropFlagState *assign_state = NULL;
  DropIndex assign_idxs[LIR_MAX_DROP_DIMS];
  uint32_t assign_nidxs = 0;
  if (nsegs > 0 && target_type != 0 &&
      ir_type_needs_drop_rec(F->L, target_type, 0u)) {
    uint32_t rslot = 0;
    if (!fn_find_local(F, root, &rslot)) {
      fn_issue(F, SIZE_MAX, "E0200",
               "overwrite of a drop-typed place through a view, Box, or "
               "non-local root is not supported");
      return 1;
    }
    DropEntry *tdrop = fn_find_drop_for_slot(F, rslot);
    if (tdrop == NULL || tdrop->state == NULL) {
      fn_issue(F, SIZE_MAX, "E0200",
               "missing drop flag for overwritten aggregate field");
      return 1;
    }
    const DropFlagState *st = tdrop->state;
    for (size_t si = 0; si < nsegs; si++) {
      const AssignSeg *sg = &segs[si];
      if (st->type >= F->L->irm->n_types) {
        fn_issue(F, SIZE_MAX, "E0000", "invalid drop state type");
        return 1;
      }
      const LangIrType *stt = &F->L->irm->types[st->type];
      if (sg->is_index) {
        if (stt->kind != LIR_T_ARRAY || st->elem == NULL ||
            assign_nidxs >= LIR_MAX_DROP_DIMS) {
          fn_issue(F, SIZE_MAX, "E0200",
                   "missing drop flag for overwritten array element");
          return 1;
        }
        assign_idxs[assign_nidxs].is_const = 0;
        assign_idxs[assign_nidxs].value = 0;
        assign_idxs[assign_nidxs].slot = sg->idx_slot;
        assign_idxs[assign_nidxs].type = sg->idx_type;
        assign_nidxs++;
        st = st->elem;
      } else {
        if (stt->kind != LIR_T_STRUCT) {
          fn_issue(F, SIZE_MAX, "E0200",
                   "missing drop flag for overwritten aggregate field");
          return 1;
        }
        const DropFlagState *child =
            drop_state_field_child(st, sg->field_index);
        if (child == NULL) {
          fn_issue(F, SIZE_MAX, "E0200",
                   "missing drop flag for overwritten aggregate field");
          return 1;
        }
        st = child;
      }
    }
    if (st->n_dims != assign_nidxs) {
      fn_issue(F, SIZE_MAX, "E0000", "drop flag assignment depth mismatch");
      return 1;
    }
    assign_state = st;
    uint32_t old_slot = 0;
    if (fn_add_local(F, "$old_target", target_type, &old_slot) != 0) {
      return 1;
    }
    if (lower_path_load_prefix(F, root, segs, nsegs) != 0) {
      return 1;
    }
    size_t old_st = fn_emit(F, LIR_STORE_LOCAL, target_type, target->span);
    if (old_st == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[old_st].a = old_slot;
    uint32_t skip_drop = fn_new_label(F);
    if (emit_state_flag_read(F, assign_state, assign_idxs, target->span) !=
        0) {
      return 1;
    }
    size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, target->span);
    if (jz == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[jz].a = skip_drop;
    if (fn_emit_destroy_state(F, old_slot, target_type, assign_state,
                              assign_idxs, assign_nidxs, target->span,
                              0u) != 0) {
      return 1;
    }
    size_t lskip = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, target->span);
    if (lskip == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lskip].a = skip_drop;
  }
  if (nsegs == 0) {
    size_t ld = fn_emit(F, LIR_LOAD_LOCAL, root_type, target->span);
    if (ld == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ld].a = tmp_result;
    uint32_t slot = 0;
    uint32_t gidx = 0;
    if (fn_find_local(F, root, &slot)) {
      size_t si = fn_emit(F, LIR_STORE_LOCAL, root_type, target->span);
      if (si == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[si].a = slot;
    } else if (fn_find_global(F->L, root, &gidx)) {
      size_t si = fn_emit(F, LIR_STORE_GLOBAL, root_type, target->span);
      if (si == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[si].a = gidx;
    } else {
      fn_issue(F, SIZE_MAX, "E0100", "unresolved name '%s'", root);
      return 1;
    }
  } else {
    if (segs[nsegs - 1u].value_type != target_type) {
      fn_issue(F, SIZE_MAX, "E0000", "assignment path type mismatch");
      return 1;
    }
    size_t ld = fn_emit(F, LIR_LOAD_LOCAL, target_type, target->span);
    if (ld == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ld].a = tmp_result;
    if (lower_path_store(F, root, root_type, segs, nsegs - 1u) != 0) {
      return 1;
    }
    if (assign_state != NULL &&
        emit_state_reset_subtree(F, assign_state, assign_idxs, assign_nidxs,
                                 1, target->span) != 0) {
      return 1;
    }
  }
  /* The assignment expression evaluates to the assigned value. */
  size_t lres = fn_emit(F, LIR_LOAD_LOCAL, target_type, e->span);
  if (lres == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lres].a = tmp_result;
  return 0;
}

static int lower_for_str(FnLower *F, const LangStmt *st) {
  const LangExpr *iter = st->as.for_stmt.iter;
  uint32_t tmp_str = 0;
  uint32_t tmp_idx = 0;
  uint32_t tmp_len = 0;
  uint32_t var_slot = 0;
  if (fn_add_local(F, "$str", LIR_T_STR, &tmp_str) != 0 ||
      fn_add_local(F, "$index", LIR_T_U32, &tmp_idx) != 0 ||
      fn_add_local(F, "$len", LIR_T_U32, &tmp_len) != 0 ||
      fn_add_local(F, st->as.for_stmt.var, LIR_T_U32, &var_slot) != 0) {
    return 1;
  }
  if (lower_expr(F, iter) != 0) {
    return 1;
  }
  size_t st_str = fn_emit(F, LIR_STORE_LOCAL, LIR_T_STR, iter->span);
  if (st_str == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_str].a = tmp_str;
  size_t l_str = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_STR, iter->span);
  if (l_str == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_str].a = tmp_str;
  if (fn_emit(F, LIR_STR_LEN, LIR_T_U32, iter->span) == SIZE_MAX) {
    return 1;
  }
  size_t st_len = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U32, iter->span);
  if (st_len == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_len].a = tmp_len;
  size_t zero = fn_emit(F, LIR_PUSH_U32, LIR_T_U32, iter->span);
  if (zero == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[zero].u64 = 0;
  size_t st_idx = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U32, iter->span);
  if (st_idx == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_idx].a = tmp_idx;

  uint32_t lbl_hdr = fn_new_label(F);
  uint32_t lbl_inc = fn_new_label(F);
  uint32_t lbl_end = fn_new_label(F);
  size_t i1 = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
  if (i1 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[i1].a = lbl_hdr;
  size_t l_idx = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U32, st->span);
  if (l_idx == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_idx].a = tmp_idx;
  size_t l_len = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U32, st->span);
  if (l_len == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_len].a = tmp_len;
  if (fn_emit(F, LIR_LT, LIR_T_U32, st->span) == SIZE_MAX) {
    return 1;
  }
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, st->span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = lbl_end;
  size_t l_str2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_STR, st->span);
  if (l_str2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_str2].a = tmp_str;
  size_t l_idx2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U32, st->span);
  if (l_idx2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_idx2].a = tmp_idx;
  if (fn_emit(F, LIR_STR_GET, LIR_T_U32, st->span) == SIZE_MAX) {
    return 1;
  }
  size_t st_var = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U32, st->span);
  if (st_var == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_var].a = var_slot;
  size_t save_entries = F->n_entries;
  if (fn_push_entry(F, st->as.for_stmt.var, var_slot) != 0) {
    return 1;
  }
  if (fn_enter_loop(F, lbl_end, lbl_inc, st->as.for_stmt.label,
                    st->span) != 0) {
    F->n_entries = save_entries;
    return 1;
  }
  int rc = lower_block(F, st->as.for_stmt.body);
  F->n_loops--;
  F->n_entries = save_entries;
  if (rc != 0) {
    return 1;
  }
  size_t i_inc = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
  if (i_inc == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[i_inc].a = lbl_inc;
  size_t l_idx3 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U32, st->span);
  if (l_idx3 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_idx3].a = tmp_idx;
  size_t one = fn_emit(F, LIR_PUSH_U32, LIR_T_U32, st->span);
  if (one == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[one].u64 = 1;
  if (fn_emit(F, LIR_ADD, LIR_T_U32, st->span) == SIZE_MAX) {
    return 1;
  }
  size_t st_idx2 = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U32, st->span);
  if (st_idx2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_idx2].a = tmp_idx;
  size_t jmp = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, st->span);
  if (jmp == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jmp].a = lbl_hdr;
  size_t i_end = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
  if (i_end == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[i_end].a = lbl_end;
  return 0;
}

static int lower_for(FnLower *F, const LangStmt *st) {
  const LangExpr *iter = st->as.for_stmt.iter;
  if (iter != NULL && iter->type != NULL &&
      iter->type->kind == LANG_TYPE_STR) {
    return lower_for_str(F, st);
  }
  if (iter == NULL || iter->type == NULL ||
      iter->type->kind != LANG_TYPE_ARRAY) {
    fn_issue(F, SIZE_MAX, "E0200",
             "for loops over non-array/str iterables are not supported");
    return 1;
  }
  uint32_t arr_type = 0;
  if (lower_expr_type(F, iter, &arr_type) != 0) {
    return 1;
  }
  uint32_t elem_type = F->L->irm->types[arr_type].elem;
  int64_t arr_len = F->L->irm->types[arr_type].len;
  uint32_t tmp_arr = 0;
  uint32_t tmp_idx = 0;
  uint32_t tmp_len = 0;
  uint32_t var_slot = 0;
  if (fn_add_local(F, "$iter", arr_type, &tmp_arr) != 0 ||
      fn_add_local(F, "$index", LIR_T_U32, &tmp_idx) != 0 ||
      fn_add_local(F, "$len", LIR_T_U32, &tmp_len) != 0 ||
      fn_add_local(F, st->as.for_stmt.var, elem_type, &var_slot) != 0) {
    return 1;
  }
  if (lower_expr(F, iter) != 0) {
    return 1;
  }
  size_t st_arr = fn_emit(F, LIR_STORE_LOCAL, arr_type, iter->span);
  if (st_arr == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_arr].a = tmp_arr;
  size_t idx_len = fn_emit(F, LIR_PUSH_U32, LIR_T_U32, iter->span);
  if (idx_len == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[idx_len].u64 = (uint64_t)(arr_len < 0 ? 0 : arr_len);
  size_t st_len = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U32, iter->span);
  if (st_len == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_len].a = tmp_len;
  size_t idx_zero = fn_emit(F, LIR_PUSH_U32, LIR_T_U32, iter->span);
  if (idx_zero == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[idx_zero].u64 = 0;
  size_t st_idx = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U32, iter->span);
  if (st_idx == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_idx].a = tmp_idx;

  uint32_t lbl_hdr = fn_new_label(F);
  uint32_t lbl_inc = fn_new_label(F);
  uint32_t lbl_end = fn_new_label(F);
  size_t i1 = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
  if (i1 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[i1].a = lbl_hdr;
  size_t l_idx = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U32, st->span);
  if (l_idx == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_idx].a = tmp_idx;
  size_t l_len = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U32, st->span);
  if (l_len == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_len].a = tmp_len;
  size_t cmp = fn_emit(F, LIR_LT, LIR_T_U32, st->span);
  if (cmp == SIZE_MAX) {
    return 1;
  }
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, st->span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = lbl_end;
  /* loop variable = iter[index] */
  size_t l_iter = fn_emit(F, LIR_LOAD_LOCAL, arr_type, st->span);
  if (l_iter == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_iter].a = tmp_arr;
  size_t l_idx2 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U32, st->span);
  if (l_idx2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_idx2].a = tmp_idx;
  size_t get = fn_emit(F, LIR_ARRAY_GET, arr_type, st->span);
  if (get == SIZE_MAX) {
    return 1;
  }
  size_t st_var = fn_emit(F, LIR_STORE_LOCAL, elem_type, st->span);
  if (st_var == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_var].a = var_slot;

  size_t save_entries = F->n_entries;
  if (fn_push_entry(F, st->as.for_stmt.var, var_slot) != 0) {
    return 1;
  }
  if (fn_enter_loop(F, lbl_end, lbl_inc, st->as.for_stmt.label,
                    st->span) != 0) {
    F->n_entries = save_entries;
    return 1;
  }
  int rc = lower_block(F, st->as.for_stmt.body);
  F->n_loops--;
  F->n_entries = save_entries;
  if (rc != 0) {
    return 1;
  }
  size_t i_inc = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
  if (i_inc == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[i_inc].a = lbl_inc;
  size_t l_idx3 = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_U32, st->span);
  if (l_idx3 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l_idx3].a = tmp_idx;
  size_t one = fn_emit(F, LIR_PUSH_U32, LIR_T_U32, st->span);
  if (one == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[one].u64 = 1;
  if (fn_emit(F, LIR_ADD, LIR_T_U32, st->span) == SIZE_MAX) {
    return 1;
  }
  size_t st_idx2 = fn_emit(F, LIR_STORE_LOCAL, LIR_T_U32, st->span);
  if (st_idx2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st_idx2].a = tmp_idx;
  size_t jmp = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, st->span);
  if (jmp == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jmp].a = lbl_hdr;
  size_t i_end = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
  if (i_end == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[i_end].a = lbl_end;
  return 0;
}

/* Lower `expr ?? default`: evaluate the default only on the empty/error
 * branch. Uses an enum temporary plus tag test so every backend inherits the
 * same lowering through existing IR operations. */
static int lower_coalesce(FnLower *F, const LangExpr *e) {
  const LangExpr *lhs = e->as.coalesce.lhs;
  const LangExpr *rhs = e->as.coalesce.rhs;
  uint32_t ltype = 0;
  if (lower_expr_type(F, lhs, &ltype) != 0) {
    return 1;
  }
  const LangIrType *lt = &F->L->irm->types[ltype];
  LangTryShape lshape;
  if (lir_try_shape(lt, &lshape) == LANG_TRY_ENUM_NONE) {
    fn_issue(F, SIZE_MAX, "E0200",
             "operator ?? requires a Result or Option enum");
    return 1;
  }
  uint32_t tmp = 0;
  if (fn_add_local(F, "$coalesce", ltype, &tmp) != 0) {
    return 1;
  }
  if (lower_expr(F, lhs) != 0) {
    return 1;
  }
  size_t st = fn_emit(F, LIR_STORE_LOCAL, ltype, e->span);
  if (st == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st].a = tmp;
  uint32_t lbl_default = fn_new_label(F);
  uint32_t lbl_end = fn_new_label(F);
  size_t ld = fn_emit(F, LIR_LOAD_LOCAL, ltype, e->span);
  if (ld == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ld].a = tmp;
  if (fn_emit(F, LIR_ENUM_TAG, ltype, e->span) == SIZE_MAX) {
    return 1;
  }
  if (emit_int_push(F, LIR_T_I32, (uint64_t)lshape.ok_variant, e->span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_EQ, LIR_T_I32, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, e->span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = lbl_default;
  size_t ld2 = fn_emit(F, LIR_LOAD_LOCAL, ltype, e->span);
  if (ld2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ld2].a = tmp;
  size_t pl = fn_emit(F, LIR_ENUM_PAYLOAD, ltype, e->span);
  if (pl == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[pl].a = (uint32_t)lshape.ok_variant;
  F->fn->instrs[pl].b = 0;
  size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, e->span);
  if (jm == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jm].a = lbl_end;
  size_t ldef = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (ldef == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ldef].a = lbl_default;
  if (lower_expr(F, rhs) != 0) {
    return 1;
  }
  size_t lend = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (lend == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lend].a = lbl_end;
  return 0;
}

/* Lower postfix `?`: success yields the Ok/Some payload; failure builds the
 * enclosing function's Err/None return value, runs error-path cleanup (all
 * defer/errdefer blocks in LIFO order), and returns early. */
static int lower_try(FnLower *F, const LangExpr *e) {
  const LangExpr *operand = e->as.try_expr.operand;
  uint32_t otype = 0;
  if (lower_expr_type(F, operand, &otype) != 0) {
    return 1;
  }
  const LangIrType *ot = &F->L->irm->types[otype];
  LangTryShape oshape;
  if (lir_try_shape(ot, &oshape) == LANG_TRY_ENUM_NONE) {
    fn_issue(F, SIZE_MAX, "E0200",
             "operator '?' requires a Result or Option enum");
    return 1;
  }
  uint32_t rtype = F->fn->ret_type;
  if (rtype == LIR_T_VOID || rtype >= F->L->irm->n_types) {
    fn_issue(F, SIZE_MAX, "E0200",
             "cannot use '?' in a function without a compatible return type");
    return 1;
  }
  const LangIrType *rt = &F->L->irm->types[rtype];
  LangTryShape rshape;
  if (lir_try_shape(rt, &rshape) == LANG_TRY_ENUM_NONE ||
      rshape.kind != oshape.kind) {
    fn_issue(F, SIZE_MAX, "E0200",
             "cannot use '?' in a function without a compatible return type");
    return 1;
  }
  uint32_t opayload = ot->variants[(size_t)oshape.ok_variant].payload_types[0];
  uint32_t rpayload = rt->variants[(size_t)rshape.ok_variant].payload_types[0];
  if (opayload != rpayload) {
    fn_issue(F, SIZE_MAX, "E0200",
             "error propagation payload type mismatch");
    return 1;
  }
  uint32_t conv_fidx = LANG_IR_NO_INDEX;
  uint32_t target_err_ir = LANG_IR_NO_INDEX;
  if (oshape.kind == LANG_TRY_ENUM_RESULT) {
    uint32_t oerr = ot->variants[(size_t)oshape.err_variant].payload_types[0];
    uint32_t rerr = rt->variants[(size_t)rshape.err_variant].payload_types[0];
    target_err_ir = rerr;
    if (oerr != rerr) {
      const LangItem *fn_item = ir_find_module_fn(F->L->mod, F->fn->name);
      const LangType *oerr_lang =
          enum_error_payload_type(F->L->mod, operand->type);
      const LangType *rerr_lang =
          fn_item != NULL
              ? enum_error_payload_type(F->L->mod,
                                        fn_item->as.fn.return_type)
              : NULL;
      if (oerr_lang == NULL || rerr_lang == NULL ||
          !find_from_conversion(F->L, oerr_lang, rerr_lang, &conv_fidx)) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "no From conversion between these error types");
        return 1;
      }
    }
  }
  uint32_t tmp = 0;
  if (fn_add_local(F, "$try", otype, &tmp) != 0) {
    return 1;
  }
  if (lower_expr(F, operand) != 0) {
    return 1;
  }
  size_t st = fn_emit(F, LIR_STORE_LOCAL, otype, e->span);
  if (st == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[st].a = tmp;
  uint32_t lbl_err = fn_new_label(F);
  uint32_t lbl_end = fn_new_label(F);
  size_t ld = fn_emit(F, LIR_LOAD_LOCAL, otype, e->span);
  if (ld == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ld].a = tmp;
  if (fn_emit(F, LIR_ENUM_TAG, otype, e->span) == SIZE_MAX) {
    return 1;
  }
  if (emit_int_push(F, LIR_T_I32, (uint64_t)oshape.ok_variant, e->span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_EQ, LIR_T_I32, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, e->span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = lbl_err;
  /* Success path: extract Ok/Some payload. */
  size_t ld2 = fn_emit(F, LIR_LOAD_LOCAL, otype, e->span);
  if (ld2 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ld2].a = tmp;
  size_t pl = fn_emit(F, LIR_ENUM_PAYLOAD, otype, e->span);
  if (pl == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[pl].a = (uint32_t)oshape.ok_variant;
  F->fn->instrs[pl].b = 0;
  size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, e->span);
  if (jm == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jm].a = lbl_end;
  /* Error path: construct the function's Err/None value and return. */
  size_t lerr = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (lerr == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lerr].a = lbl_err;
  if (oshape.kind == LANG_TRY_ENUM_RESULT) {
    size_t lde = fn_emit(F, LIR_LOAD_LOCAL, otype, e->span);
    if (lde == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lde].a = tmp;
    size_t pe = fn_emit(F, LIR_ENUM_PAYLOAD, otype, e->span);
    if (pe == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[pe].a = (uint32_t)oshape.err_variant;
    F->fn->instrs[pe].b = 0;
    if (conv_fidx != LANG_IR_NO_INDEX) {
      size_t ci = fn_emit(F, LIR_CALL, target_err_ir, e->span);
      if (ci == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ci].a = conv_fidx;
      F->fn->instrs[ci].b = 1;
    }
  }
  size_t en = fn_emit(F, LIR_ENUM_NEW, rtype, e->span);
  if (en == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[en].a = (uint32_t)rshape.err_variant;
  F->fn->instrs[en].b =
      oshape.kind == LANG_TRY_ENUM_RESULT ? 1u : 0u;
  if (fn_has_any_defer(F) || fn_has_any_drop(F)) {
    uint32_t rettmp = 0;
    if (fn_add_local(F, "$tryret", rtype, &rettmp) != 0) {
      return 1;
    }
    size_t sret = fn_emit(F, LIR_STORE_LOCAL, rtype, e->span);
    if (sret == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[sret].a = rettmp;
    if (fn_emit_defers_exiting_depth(F, 0, 1) != 0 ||
        fn_emit_scopes_exiting_depth(F, 0) != 0 ||
        fn_emit_drops_exiting_depth(F, 0) != 0) {
      return 1;
    }
    size_t lret = fn_emit(F, LIR_LOAD_LOCAL, rtype, e->span);
    if (lret == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[lret].a = rettmp;
  }
  if (fn_emit_contract_exit(F, rtype, e->span) != 0) {
    return 1;
  }
  if (fn_emit_view_token_clear(F, e->span) != 0) {
    return 1;
  }
  if (fn_emit(F, LIR_RET, rtype, e->span) == SIZE_MAX) {
    return 1;
  }
  size_t lend = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (lend == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lend].a = lbl_end;
  return 0;
}

static int ir_emit_value_eq(FnLower *F, uint32_t ty, uint32_t lslot,
                            uint32_t rslot, uint32_t false_label,
                            unsigned depth, LangSpan span) {
  if (F == NULL || F->L == NULL || F->L->irm == NULL ||
      ty >= F->L->irm->n_types) {
    fn_issue(F, SIZE_MAX, "E0200",
             "structural equality type is not available");
    return 1;
  }
  if (depth > 64u) {
    fn_issue(F, SIZE_MAX, "E0200",
             "structural equality nesting exceeds depth bound");
    return 1;
  }
  const LangIrModule *irm = F->L->irm;
  const LangIrType *t = &irm->types[ty];
  if (t->kind == LIR_T_STRUCT) {
    for (uint32_t f = 0; f < t->n_fields; f++) {
      uint32_t ftype = t->fields[f].type;
      uint32_t lf = 0;
      uint32_t rf = 0;
      if (fn_add_local(F, "$eqlf", ftype, &lf) != 0 ||
          fn_add_local(F, "$eqrf", ftype, &rf) != 0) {
        return 1;
      }
      size_t ll = fn_emit(F, LIR_LOAD_LOCAL, ty, span);
      if (ll == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ll].a = lslot;
      size_t lg = fn_emit(F, LIR_STRUCT_GET, ty, span);
      if (lg == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lg].a = f;
      size_t ls = fn_emit(F, LIR_STORE_LOCAL, ftype, span);
      if (ls == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ls].a = lf;
      size_t rl = fn_emit(F, LIR_LOAD_LOCAL, ty, span);
      if (rl == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[rl].a = rslot;
      size_t rg = fn_emit(F, LIR_STRUCT_GET, ty, span);
      if (rg == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[rg].a = f;
      size_t rs = fn_emit(F, LIR_STORE_LOCAL, ftype, span);
      if (rs == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[rs].a = rf;
      if (ir_emit_value_eq(F, ftype, lf, rf, false_label, depth + 1u,
                           span) != 0) {
        return 1;
      }
    }
    return 0;
  }
  if (t->kind == LIR_T_ENUM) {
    uint32_t ltag = 0;
    uint32_t rtag = 0;
    if (fn_add_local(F, "$eqltag", LIR_T_I32, &ltag) != 0 ||
        fn_add_local(F, "$eqrtag", LIR_T_I32, &rtag) != 0) {
      return 1;
    }
    for (int side = 0; side < 2; side++) {
      size_t ld = fn_emit(F, LIR_LOAD_LOCAL, ty, span);
      if (ld == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ld].a = side == 0 ? lslot : rslot;
      if (fn_emit(F, LIR_ENUM_TAG, ty, span) == SIZE_MAX) {
        return 1;
      }
      size_t st = fn_emit(F, LIR_STORE_LOCAL, LIR_T_I32, span);
      if (st == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[st].a = side == 0 ? ltag : rtag;
    }
    size_t ll = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I32, span);
    if (ll == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[ll].a = ltag;
    size_t rl = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I32, span);
    if (rl == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[rl].a = rtag;
    if (fn_emit(F, LIR_EQ, LIR_T_I32, span) == SIZE_MAX) {
      return 1;
    }
    size_t tagjz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
    if (tagjz == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[tagjz].a = false_label;
    for (uint32_t v = 0; v < t->n_variants; v++) {
      const LangIrVariant *var = &t->variants[v];
      if (var->n_payload == 0) {
        continue;
      }
      uint32_t skip_label = fn_new_label(F);
      size_t gl = fn_emit(F, LIR_LOAD_LOCAL, LIR_T_I32, span);
      if (gl == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[gl].a = ltag;
      if (emit_int_push(F, LIR_T_I32, (uint64_t)v, span) != 0) {
        return 1;
      }
      if (fn_emit(F, LIR_EQ, LIR_T_I32, span) == SIZE_MAX) {
        return 1;
      }
      size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
      if (jz == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jz].a = skip_label;
      for (uint32_t p = 0; p < var->n_payload; p++) {
        uint32_t ptype = var->payload_types[p];
        uint32_t lp = 0;
        uint32_t rp = 0;
        if (fn_add_local(F, "$eqlp", ptype, &lp) != 0 ||
            fn_add_local(F, "$eqrp", ptype, &rp) != 0) {
          return 1;
        }
        for (int side = 0; side < 2; side++) {
          size_t ld = fn_emit(F, LIR_LOAD_LOCAL, ty, span);
          if (ld == SIZE_MAX) {
            return 1;
          }
          F->fn->instrs[ld].a = side == 0 ? lslot : rslot;
          size_t pe = fn_emit(F, LIR_ENUM_PAYLOAD, ty, span);
          if (pe == SIZE_MAX) {
            return 1;
          }
          F->fn->instrs[pe].a = v;
          F->fn->instrs[pe].b = p;
          size_t st = fn_emit(F, LIR_STORE_LOCAL, ptype, span);
          if (st == SIZE_MAX) {
            return 1;
          }
          F->fn->instrs[st].a = side == 0 ? lp : rp;
        }
        if (ir_emit_value_eq(F, ptype, lp, rp, false_label, depth + 1u,
                             span) != 0) {
          return 1;
        }
      }
      size_t sk = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, span);
      if (sk == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[sk].a = skip_label;
    }
    return 0;
  }
  if (!lang_ir_type_is_numeric(irm, ty) && ty != LIR_T_BOOL &&
      ty != LIR_T_STR) {
    fn_issue(F, SIZE_MAX, "E0200",
             "structural equality is not supported for this field type");
    return 1;
  }
  size_t ll = fn_emit(F, LIR_LOAD_LOCAL, ty, span);
  if (ll == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[ll].a = lslot;
  size_t rl = fn_emit(F, LIR_LOAD_LOCAL, ty, span);
  if (rl == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[rl].a = rslot;
  if (fn_emit(F, LIR_EQ, ty, span) == SIZE_MAX) {
    return 1;
  }
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = false_label;
  return 0;
}

static int lower_structural_equality(FnLower *F, const LangExpr *e,
                                     LangBinaryOp op) {
  const LangType *tt = e->as.binary.lhs != NULL ? e->as.binary.lhs->type
                                                : NULL;
  uint32_t ttype = 0;
  if (tt == NULL || lower_type(F->L, tt, &ttype) != 0) {
    return 1;
  }
  if (lower_expr(F, e->as.binary.lhs) != 0) {
    return 1;
  }
  uint32_t lslot = 0;
  if (fn_add_local(F, "$eqlhs", ttype, &lslot) != 0) {
    return 1;
  }
  size_t sl = fn_emit(F, LIR_STORE_LOCAL, ttype, e->span);
  if (sl == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sl].a = lslot;
  if (lower_expr(F, e->as.binary.rhs) != 0) {
    return 1;
  }
  uint32_t rslot = 0;
  if (fn_add_local(F, "$eqrhs", ttype, &rslot) != 0) {
    return 1;
  }
  size_t sr = fn_emit(F, LIR_STORE_LOCAL, ttype, e->span);
  if (sr == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[sr].a = rslot;
  uint32_t false_label = fn_new_label(F);
  uint32_t end_label = fn_new_label(F);
  if (ir_emit_value_eq(F, ttype, lslot, rslot, false_label, 0u,
                       e->span) != 0) {
    return 1;
  }
  size_t pt = fn_emit(F, LIR_PUSH_BOOL, LIR_T_BOOL, e->span);
  if (pt == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[pt].u64 = 1u;
  size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, e->span);
  if (jm == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jm].a = end_label;
  size_t lf = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (lf == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[lf].a = false_label;
  size_t pf = fn_emit(F, LIR_PUSH_BOOL, LIR_T_BOOL, e->span);
  if (pf == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[pf].u64 = 0u;
  size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
  if (le == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[le].a = end_label;
  if (op == LANG_BIN_NE) {
    return fn_emit(F, LIR_NOT, LIR_T_BOOL, e->span) == SIZE_MAX ? 1 : 0;
  }
  return 0;
}

static int lower_expr(FnLower *F, const LangExpr *e) {
  if (F->failed || e == NULL) {
    return 1;
  }
  switch (e->kind) {
    case LANG_EXPR_INT: {
      uint32_t pt = 0;
      if (lower_type(F->L, e->type, &pt) != 0) {
        return 1;
      }
      if (pt != LIR_T_I32 && pt != LIR_T_I64 && pt != LIR_T_U32 &&
          pt != LIR_T_U64) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "integer literal with unsupported type");
        return 1;
      }
      return emit_int_push(F, pt, e->as.int_lit.value, e->span);
    }
    case LANG_EXPR_FLOAT: {
      uint32_t pt = 0;
      if (lower_type(F->L, e->type, &pt) != 0) {
        return 1;
      }
      if (pt != LIR_T_F64) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "only f64 floating-point literals are supported");
        return 1;
      }
      double v = e->as.float_lit.value;
      size_t idx = fn_emit(F, LIR_PUSH_F64, LIR_T_F64, e->span);
      if (idx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[idx].f64 = v;
      return 0;
    }
    case LANG_EXPR_BOOL: {
      size_t idx = fn_emit(F, LIR_PUSH_BOOL, LIR_T_BOOL, e->span);
      if (idx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[idx].u64 = e->as.bool_lit.value != 0 ? 1u : 0u;
      return 0;
    }
    case LANG_EXPR_STRING: {
      uint32_t sidx = add_string(F->L, e->as.string_lit.data,
                                 e->as.string_lit.length);
      if (sidx == LANG_IR_NO_INDEX) {
        F->failed = 1;
        return 1;
      }
      size_t idx = fn_emit(F, LIR_PUSH_STR, LIR_T_STR, e->span);
      if (idx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[idx].a = sidx;
      return 0;
    }
    case LANG_EXPR_IDENT:
      return lower_ident_load(F, e->as.ident.name, e->type, e->span);
    case LANG_EXPR_PATH: {
      const LangNamePath *p = &e->as.path.path;
      if (p->count < 2 || p->parts == NULL) {
        fn_issue(F, SIZE_MAX, "E0200", "malformed enum variant path");
        return 1;
      }
      if (e->type != NULL && e->type->kind == LANG_TYPE_FN) {
        const char *tname = p->parts[p->count - 2u];
        const char *mname = p->parts[p->count - 1u];
        uint32_t fidx = 0;
        int mr = find_method_path_ir(F->L, tname, mname, &fidx, NULL);
        if (mr < 0) {
          fn_issue(F, SIZE_MAX, "E0200",
                   "ambiguous method path '%s::%s'", tname, mname);
          return 1;
        }
        if (mr == 0) {
          fn_issue(F, SIZE_MAX, "E0100",
                   "unresolved method path '%s::%s'", tname, mname);
          return 1;
        }
        uint32_t ftype = 0;
        if (lower_type(F->L, e->type, &ftype) != 0) {
          return 1;
        }
        size_t idx = fn_emit(F, LIR_FN_ADDR, ftype, e->span);
        if (idx != SIZE_MAX) {
          F->fn->instrs[idx].a = fidx;
        }
        return idx == SIZE_MAX ? 1 : 0;
      }
      const char *ename = p->parts[p->count - 2u];
      const char *vname = p->parts[p->count - 1u];
      const LangItem *en = mod_find_item(F->L->mod, LANG_ITEM_ENUM, ename);
      if (en == NULL) {
        fn_issue(F, SIZE_MAX, "E0100", "undefined enum '%s'", ename);
        return 1;
      }
      int vidx = enum_variant_index(en, vname);
      if (vidx < 0) {
        fn_issue(F, SIZE_MAX, "E0100", "enum '%s' has no variant '%s'",
                 ename, vname);
        return 1;
      }
      if (en->as.enum_decl.variants[(size_t)vidx].n_payload != 0) {
        fn_issue(F, SIZE_MAX, "E0201",
                 "enum variant '%s::%s' requires payload values", ename,
                 vname);
        return 1;
      }
      uint32_t etype = 0;
      if (lower_expr_type(F, e, &etype) != 0) {
        return 1;
      }
      size_t idx = fn_emit(F, LIR_ENUM_NEW, etype, e->span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].a = (uint32_t)vidx;
        F->fn->instrs[idx].b = 0;
      }
      return idx == SIZE_MAX ? 1 : 0;
    }
    case LANG_EXPR_UNARY: {
      LangUnaryOp op = e->as.unary.op;
      if (op == LANG_UN_DEREF) {
        const LangType *ot = e->as.unary.operand != NULL
                                 ? e->as.unary.operand->type
                                 : NULL;
        if (ot != NULL && lang_type_is_box(ot, NULL)) {
          uint32_t et = 0;
          if (lower_type(F->L, ot->generic_args[0], &et) != 0) {
            return 1;
          }
          if (lower_expr(F, e->as.unary.operand) != 0) {
            return 1;
          }
          return fn_emit(F, LIR_BOX_GET, et, e->span) == SIZE_MAX ? 1 : 0;
        }
        if (ot != NULL && ot->is_ptr) {
          const LangType *elem = ot->generic_args[0];
          uint32_t et = 0;
          if (lower_type(F->L, elem, &et) != 0) {
            return 1;
          }
          if (lower_expr(F, e->as.unary.operand) != 0) {
            return 1;
          }
          return fn_emit(F, LIR_PTR_LOAD, et, e->span) == SIZE_MAX ? 1 : 0;
        }
        if (ot != NULL && ot->is_view) {
          uint32_t et = 0;
          if (ot->kind == LANG_TYPE_ARRAY && ot->array_len < 0) {
            et = LIR_T_I64;
          } else if (lower_view_underlying_ir(F, ot, &et) != 0) {
            return 1;
          }
          if (lower_expr(F, e->as.unary.operand) != 0) {
            return 1;
          }
          return fn_emit(F, LIR_VIEW_GET, et, e->span) == SIZE_MAX ? 1 : 0;
        }
        fn_issue(F, SIZE_MAX, "E0200",
                 "dereference requires a view or Box handler operand");
        return 1;
      }
      if (op == LANG_UN_ADDR || op == LANG_UN_ADDR_MUT) {
        if (e->type != NULL && e->type->is_ptr) {
          return lower_lvalue_addr(F, e->as.unary.operand,
                                   e->as.unary.op == LANG_UN_ADDR_MUT ? 1 : 0);
        }
        return lower_view_new(F, e);
      }
      if (op == LANG_UN_MUT) {
        return lower_expr(F, e->as.unary.operand);
      }
      if (op == LANG_UN_MOVE) {
        const LangExpr *operand = e->as.unary.operand;
        int has_dyn = 0;
        if (operand != NULL &&
            (operand->kind == LANG_EXPR_FIELD ||
             operand->kind == LANG_EXPR_INDEX) &&
            expr_has_dynamic_drop_index(F, operand, &has_dyn) && has_dyn) {
          return fn_lower_dynamic_move(F, operand, e->span);
        }
        if (lower_expr(F, operand) != 0) {
          return 1;
        }
        return fn_mark_moved_expr(F, operand, e->span);
      }
      uint32_t pt = 0;
      if (lower_expr_type(F, e->as.unary.operand, &pt) != 0) {
        return 1;
      }
      if (lower_expr(F, e->as.unary.operand) != 0) {
        return 1;
      }
      if (op == LANG_UN_NOT) {
        return fn_emit(F, LIR_NOT, LIR_T_BOOL, e->span) == SIZE_MAX ? 1 : 0;
      }
      if (op == LANG_UN_NEG) {
        return fn_emit(F, LIR_NEG, pt, e->span) == SIZE_MAX ? 1 : 0;
      }
      if (op == LANG_UN_BITNOT) {
        return fn_emit(F, LIR_BITNOT, pt, e->span) == SIZE_MAX ? 1 : 0;
      }
      fn_issue(F, SIZE_MAX, "E0200",
               "unary operator is not supported by the native backend");
      return 1;
    }
    case LANG_EXPR_BINARY: {
      LangBinaryOp op = e->as.binary.op;
      if (op == LANG_BIN_AND || op == LANG_BIN_OR) {
        if (lower_expr(F, e->as.binary.lhs) != 0) {
          return 1;
        }
        uint32_t short_label = fn_new_label(F);
        uint32_t end_label = fn_new_label(F);
        size_t j = fn_emit(F, op == LANG_BIN_AND ? LIR_JZ : LIR_JNZ,
                           LIR_T_BOOL, e->span);
        if (j == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[j].a = short_label;
        if (lower_expr(F, e->as.binary.rhs) != 0) {
          return 1;
        }
        size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, e->span);
        if (jm == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[jm].a = end_label;
        size_t lab1 = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
        if (lab1 == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[lab1].a = short_label;
        size_t pb = fn_emit(F, LIR_PUSH_BOOL, LIR_T_BOOL, e->span);
        if (pb == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[pb].u64 = op == LANG_BIN_AND ? 0u : 1u;
        size_t lab2 = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, e->span);
        if (lab2 == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[lab2].a = end_label;
        return 0;
      }
      const LangType *blt = e->as.binary.lhs != NULL
                               ? e->as.binary.lhs->type
                               : NULL;
      const LangType *brt = e->as.binary.rhs != NULL
                               ? e->as.binary.rhs->type
                               : NULL;
      if ((op == LANG_BIN_ADD || op == LANG_BIN_SUB) &&
          ((blt != NULL && blt->is_ptr && lang_type_is_integer(brt)) ||
           (op == LANG_BIN_ADD && brt != NULL && brt->is_ptr &&
            lang_type_is_integer(blt)))) {
        const LangExpr *ptr_e = (blt != NULL && blt->is_ptr)
                                    ? e->as.binary.lhs
                                    : e->as.binary.rhs;
        const LangExpr *idx_e = ptr_e == e->as.binary.lhs
                                   ? e->as.binary.rhs
                                   : e->as.binary.lhs;
        if (lower_expr(F, ptr_e) != 0) {
          return 1;
        }
        uint32_t it = 0;
        if (lower_expr_type(F, idx_e, &it) != 0) {
          return 1;
        }
        if (lower_expr(F, idx_e) != 0) {
          return 1;
        }
        if (it != LIR_T_I64) {
          size_t ci = fn_emit(F, LIR_CAST, LIR_T_I64, idx_e->span);
          if (ci == SIZE_MAX) {
            return 1;
          }
          F->fn->instrs[ci].a = (uint32_t)LANG_TYPE_I64;
          F->fn->instrs[ci].b = (uint32_t)idx_e->type->kind;
        }
        uint32_t elem_ir = 0;
        if (ptr_e->type == NULL || ptr_e->type->n_generic_args != 1 ||
            lower_type(F->L, ptr_e->type->generic_args[0], &elem_ir) != 0) {
          fn_issue(F, SIZE_MAX, "E0200", "invalid pointer arithmetic type");
          return 1;
        }
        size_t ai = fn_emit(F, op == LANG_BIN_ADD ? LIR_ADD : LIR_SUB,
                            LIR_T_I64, e->span);
        if (ai == SIZE_MAX) {
          return 1;
        }
        /* Pointer arithmetic marker: a=1 tells backends to scale the index
         * by the element stride (b = element IR type) instead of trapping
         * signed overflow. */
        F->fn->instrs[ai].a = 1u;
        F->fn->instrs[ai].b = elem_ir;
        return 0;
      }
      if ((op == LANG_BIN_EQ || op == LANG_BIN_NE) && blt != NULL) {
        int is_agg = lang_tuple_type_arity(blt) > 0;
        if (!is_agg && blt->kind == LANG_TYPE_NAMED && !blt->is_ptr &&
            !blt->is_box && !blt->is_view && !blt->is_dyn) {
          LangBuiltinGeneric bg = LANG_BG_NONE;
          if (!lang_type_is_builtin_generic(blt, &bg)) {
            uint32_t probe = 0;
            if (lower_type(F->L, blt, &probe) != 0) {
              return 1;
            }
            if (probe < F->L->irm->n_types &&
                (F->L->irm->types[probe].kind == LIR_T_STRUCT ||
                 F->L->irm->types[probe].kind == LIR_T_ENUM)) {
              is_agg = 1;
            }
          }
        }
        if (is_agg) {
          return lower_structural_equality(F, e, op);
        }
      }
      uint32_t pt = 0;
      if (lower_expr_type(F, e->as.binary.lhs, &pt) != 0) {
        return 1;
      }
      if (lower_expr(F, e->as.binary.lhs) != 0) {
        return 1;
      }
      if (lower_expr(F, e->as.binary.rhs) != 0) {
        return 1;
      }
      LangIrOp iop = LIR_NOP;
      switch (op) {
        case LANG_BIN_ADD:
          iop = LIR_ADD;
          break;
        case LANG_BIN_SUB:
          iop = LIR_SUB;
          break;
        case LANG_BIN_MUL:
          iop = LIR_MUL;
          break;
        case LANG_BIN_DIV:
          iop = LIR_DIV;
          break;
        case LANG_BIN_MOD:
          iop = LIR_MOD;
          break;
        case LANG_BIN_BITAND:
          iop = LIR_BITAND;
          break;
        case LANG_BIN_BITOR:
          iop = LIR_BITOR;
          break;
        case LANG_BIN_BITXOR:
          iop = LIR_BITXOR;
          break;
        case LANG_BIN_SHL:
          iop = LIR_SHL;
          break;
        case LANG_BIN_SHR:
          iop = LIR_SHR;
          break;
        case LANG_BIN_EQ:
          iop = LIR_EQ;
          break;
        case LANG_BIN_NE:
          iop = LIR_NE;
          break;
        case LANG_BIN_LT:
          iop = LIR_LT;
          break;
        case LANG_BIN_LE:
          iop = LIR_LE;
          break;
        case LANG_BIN_GT:
          iop = LIR_GT;
          break;
        case LANG_BIN_GE:
          iop = LIR_GE;
          break;
        default:
          break;
      }
      if (iop == LIR_NOP) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "binary operator is not supported by the native backend");
        return 1;
      }
      return fn_emit(F, iop, pt, e->span) == SIZE_MAX ? 1 : 0;
    }
    case LANG_EXPR_ASSIGN:
      return lower_assign(F, e);
    case LANG_EXPR_CALL:
      return lower_call(F, e);
    case LANG_EXPR_INDEX: {
      if (e->as.index.base == NULL || e->as.index.base->type == NULL) {
        fn_issue(F, SIZE_MAX, "E0200", "malformed index expression");
        return 1;
      }
      uint32_t base_type = 0;
      if (lower_expr_type(F, e->as.index.base, &base_type) != 0) {
        return 1;
      }
      if (base_type < F->L->irm->n_types &&
          F->L->irm->types[base_type].kind == LIR_T_STR) {
        if (lower_expr(F, e->as.index.base) != 0 ||
            lower_expr(F, e->as.index.index) != 0) {
          return 1;
        }
        return fn_emit(F, LIR_STR_GET, LIR_T_U32, e->span) == SIZE_MAX ? 1
                                                                     : 0;
      }
      if (e->as.index.base->type->kind != LANG_TYPE_ARRAY) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "only array and string indexing is supported by the C "
                 "backend");
        return 1;
      }
      if (e->as.index.base->type->is_view) {
        uint32_t elem = 0;
        if (lower_type(F->L, e->as.index.base->type->elem, &elem) != 0) {
          return 1;
        }
        if (lower_expr(F, e->as.index.base) != 0 ||
            lower_expr(F, e->as.index.index) != 0) {
          return 1;
        }
        return fn_emit(F, LIR_VIEW_INDEX_GET, elem, e->span) == SIZE_MAX
                   ? 1
                   : 0;
      }
      if (lower_expr(F, e->as.index.base) != 0) {
        return 1;
      }
      if (lower_expr(F, e->as.index.index) != 0) {
        return 1;
      }
      return fn_emit(F, LIR_ARRAY_GET, base_type, e->span) == SIZE_MAX ? 1
                                                                      : 0;
    }
    case LANG_EXPR_FIELD: {
      const LangType *bt = e->as.field.base != NULL
                               ? e->as.field.base->type
                               : NULL;
      uint32_t stype = 0;
      if (bt != NULL && bt->is_view) {
        if (lower_view_underlying_ir(F, bt, &stype) != 0) {
          return 1;
        }
      } else if (lower_expr_type(F, e->as.field.base, &stype) != 0) {
        return 1;
      }
      if (stype >= F->L->irm->n_types ||
          F->L->irm->types[stype].kind != LIR_T_STRUCT) {
        fn_issue(F, SIZE_MAX, "E0200", "field access on non-struct value");
        return 1;
      }
      int fi = ir_field_index(F->L->irm, stype, e->as.field.field);
      if (fi < 0) {
        fn_issue(F, SIZE_MAX, "E0100", "struct has no field '%s'",
                 e->as.field.field);
        return 1;
      }
      if (lower_expr(F, e->as.field.base) != 0) {
        return 1;
      }
      if (bt != NULL && bt->is_view) {
        if (fn_emit(F, LIR_VIEW_GET, stype, e->as.field.base->span) ==
            SIZE_MAX) {
          return 1;
        }
      }
      size_t idx = fn_emit(F, LIR_STRUCT_GET, stype, e->span);
      if (idx != SIZE_MAX) {
        F->fn->instrs[idx].a = (uint32_t)fi;
      }
      return idx == SIZE_MAX ? 1 : 0;
    }
    case LANG_EXPR_ARRAY: {
      uint32_t arr_type = 0;
      if (lower_type(F->L, e->type, &arr_type) != 0) {
        return 1;
      }
      if (F->L->irm->types[arr_type].kind != LIR_T_ARRAY) {
        fn_issue(F, SIZE_MAX, "E0000", "array literal with non-array type");
        return 1;
      }
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (lower_expr(F, e->as.array.elems[i]) != 0) {
          return 1;
        }
      }
      size_t idx = fn_emit(F, LIR_ARRAY_NEW, arr_type, e->span);
      if (idx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[idx].a = (uint32_t)e->as.array.count;
      return 0;
    }
    case LANG_EXPR_TUPLE: {
      uint32_t tt = 0;
      if (lower_type(F->L, e->type, &tt) != 0) {
        return 1;
      }
      if (tt >= F->L->irm->n_types ||
          F->L->irm->types[tt].kind != LIR_T_STRUCT ||
          F->L->irm->types[tt].n_fields !=
              (uint32_t)e->as.tuple.count) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "tuple literal with non-tuple result type");
        return 1;
      }
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        if (lower_expr(F, e->as.tuple.elems[i]) != 0) {
          return 1;
        }
      }
      size_t idx = fn_emit(F, LIR_STRUCT_NEW, tt, e->span);
      if (idx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[idx].a = (uint32_t)e->as.tuple.count;
      return 0;
    }
    case LANG_EXPR_BLOCK: {
      if (lower_block(F, e->as.block.block) != 0) {
        return 1;
      }
      return 0;
    }
    case LANG_EXPR_CAST: {
      uint32_t tt = 0;
      if (lower_expr_type(F, e, &tt) != 0) {
        return 1;
      }
      if (lower_expr(F, e->as.cast.operand) != 0) {
        return 1;
      }
      size_t ci = fn_emit(F, LIR_CAST, tt, e->span);
      if (ci == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ci].a =
          e->as.cast.type != NULL ? (uint32_t)e->as.cast.type->kind : 0u;
      LangType *src_t = e->as.cast.operand != NULL
                            ? e->as.cast.operand->type
                            : NULL;
      uint32_t src_kind =
          src_t != NULL ? (uint32_t)src_t->kind : (uint32_t)LANG_TYPE_VOID;
      F->fn->instrs[ci].b =
          src_kind |
          (e->as.cast.unchecked ? (uint32_t)LANG_IR_CAST_UNCHECKED : 0u);
      return 0;
    }
    case LANG_EXPR_TRY:
      return lower_try(F, e);
    case LANG_EXPR_COALESCE:
      return lower_coalesce(F, e);
    case LANG_EXPR_SPAWN:
      return lower_spawn_expr(F, e);
    case LANG_EXPR_TIMER:
      return lower_timer_expr(F, e);
  }
  fn_issue(F, SIZE_MAX, "E0200", "expression is not supported");
  return 1;
}

static int lower_pattern_jz(FnLower *F, uint32_t fail_label,
                           LangSpan span) {
  size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, span);
  if (jz == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[jz].a = fail_label;
  return 0;
}

static int ir_pattern_variant_index(FnLower *F, const LangPattern *pat,
                                    uint32_t src_type, uint32_t *out_vidx);

#define LIR_MAX_PATTERN_BINDINGS 128u

typedef struct PatternBindSlot {
  const LangPattern *pat;
  uint32_t slot;
} PatternBindSlot;

static int lower_pattern_prepare(FnLower *F, const LangPattern *pat,
                                 uint32_t type, PatternBindSlot *slots,
                                 size_t *n_slots, LangSpan span) {
  if (pat == NULL) {
    return 0;
  }
  if (pat->kind == LANG_PAT_IDENT) {
    if (!fn_type_needs_drop(F, type)) {
      return 0;
    }
    if (*n_slots >= LIR_MAX_PATTERN_BINDINGS) {
      fn_issue(F, SIZE_MAX, "E0200",
               "match pattern has too many bindings");
      return 1;
    }
    uint32_t slot = 0;
    if (fn_add_local(F, pat->name != NULL ? pat->name : "$pat", type,
                     &slot) != 0) {
      return 1;
    }
    if (emit_zero_value(F, type, span) != 0) {
      return 1;
    }
    size_t si = fn_emit(F, LIR_STORE_LOCAL, type, span);
    if (si == SIZE_MAX) {
      return 1;
    }
    F->fn->instrs[si].a = slot;
    slots[*n_slots].pat = pat;
    slots[*n_slots].slot = slot;
    (*n_slots)++;
    return 0;
  }
  if (pat->kind == LANG_PAT_STRUCT || pat->kind == LANG_PAT_TUPLE) {
    if (type >= F->L->irm->n_types ||
        F->L->irm->types[type].kind != LIR_T_STRUCT) {
      return 0;
    }
    const LangIrType *st = &F->L->irm->types[type];
    if (pat->n_subpatterns != (size_t)st->n_fields) {
      return 0;
    }
    for (size_t i = 0; i < pat->n_subpatterns; i++) {
      if (lower_pattern_prepare(F, &pat->subpatterns[i],
                                st->fields[i].type, slots, n_slots,
                                span) != 0) {
        return 1;
      }
    }
    return 0;
  }
  if (pat->kind == LANG_PAT_PATH) {
    uint32_t vidx = 0;
    if (ir_pattern_variant_index(F, pat, type, &vidx) != 0) {
      return 1;
    }
    const LangIrVariant *var = &F->L->irm->types[type].variants[vidx];
    if (pat->n_subpatterns > var->n_payload) {
      return 0;
    }
    for (size_t i = 0; i < pat->n_subpatterns; i++) {
      if (lower_pattern_prepare(F, &pat->subpatterns[i],
                                var->payload_types[i], slots, n_slots,
                                span) != 0) {
        return 1;
      }
    }
    return 0;
  }
  return 0;
}

static uint32_t lower_pattern_slot_for(const PatternBindSlot *slots,
                                       size_t n_slots,
                                       const LangPattern *pat) {
  for (size_t i = 0; i < n_slots; i++) {
    if (slots[i].pat == pat) {
      return slots[i].slot;
    }
  }
  return UINT32_MAX;
}

/* Bind src_slot's value to an immutable local visible in the arm
 * body/guard. Locals are value copies, so binding payloads alias no storage. */
static int lower_pattern_bind(FnLower *F, const LangPattern *pat,
                              uint32_t type, uint32_t src_slot,
                              uint32_t bind_slot) {
  const char *nm = pat->name != NULL ? pat->name : "$pat";
  LangSpan span = pat->span;
  if (bind_slot == UINT32_MAX) {
    if (fn_type_needs_drop(F, type)) {
      fn_issue(F, SIZE_MAX, "E0000", "pattern binding slot missing");
      return 1;
    }
    if (fn_add_local(F, nm, type, &bind_slot) != 0) {
      return 1;
    }
  }
  size_t l0 = fn_emit(F, LIR_LOAD_LOCAL, type, span);
  if (l0 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[l0].a = src_slot;
  size_t s0 = fn_emit(F, LIR_STORE_LOCAL, type, span);
  if (s0 == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[s0].a = bind_slot;
  if (fn_push_entry(F, nm, bind_slot) != 0) {
    return 1;
  }
  if (fn_type_needs_drop(F, type) &&
      fn_add_drop(F, bind_slot, type, F->scope_depth, span, 0) != 0) {
    return 1;
  }
  return 0;
}

/* Lower a pattern against the value held in src_slot. Any failing test jumps
 * to fail_label (the next arm). Payload bindings are lowered to existing
 * enum.payload + store.local operations so every backend inherits them. */
static int lower_pattern_match(FnLower *F, const LangPattern *pat,
                               uint32_t src_type, uint32_t src_slot,
                               uint32_t fail_label,
                               const PatternBindSlot *slots,
                               size_t n_slots) {
  if (F->failed || pat == NULL) {
    return 1;
  }
  switch (pat->kind) {
    case LANG_PAT_WILD:
      return 0;
    case LANG_PAT_IDENT:
      return lower_pattern_bind(
          F, pat, src_type, src_slot,
          lower_pattern_slot_for(slots, n_slots, pat));
    case LANG_PAT_BOOL: {
      if (src_type != LIR_T_BOOL) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "boolean pattern used with non-bool scrutinee");
        return 1;
      }
      size_t l0 = fn_emit(F, LIR_LOAD_LOCAL, src_type, pat->span);
      if (l0 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[l0].a = src_slot;
      size_t pb = fn_emit(F, LIR_PUSH_BOOL, LIR_T_BOOL, pat->span);
      if (pb == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[pb].u64 = pat->bool_value != 0 ? 1u : 0u;
      if (fn_emit(F, LIR_EQ, LIR_T_BOOL, pat->span) == SIZE_MAX) {
        return 1;
      }
      return lower_pattern_jz(F, fail_label, pat->span);
    }
    case LANG_PAT_INT: {
      if (!lang_ir_type_is_integer(F->L->irm, src_type)) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "integer pattern used with non-integer scrutinee");
        return 1;
      }
      size_t l0 = fn_emit(F, LIR_LOAD_LOCAL, src_type, pat->span);
      if (l0 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[l0].a = src_slot;
      if (emit_int_push(F, src_type, pat->int_value, pat->span) != 0) {
        return 1;
      }
      if (fn_emit(F, LIR_EQ, src_type, pat->span) == SIZE_MAX) {
        return 1;
      }
      return lower_pattern_jz(F, fail_label, pat->span);
    }
    case LANG_PAT_FLOAT: {
      if (src_type != LIR_T_F64) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "float pattern used with non-float scrutinee");
        return 1;
      }
      size_t l0 = fn_emit(F, LIR_LOAD_LOCAL, src_type, pat->span);
      if (l0 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[l0].a = src_slot;
      size_t pf = fn_emit(F, LIR_PUSH_F64, LIR_T_F64, pat->span);
      if (pf == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[pf].f64 = pat->float_value;
      if (fn_emit(F, LIR_EQ, LIR_T_F64, pat->span) == SIZE_MAX) {
        return 1;
      }
      return lower_pattern_jz(F, fail_label, pat->span);
    }
    case LANG_PAT_TUPLE:
    case LANG_PAT_STRUCT: {
      if (src_type >= F->L->irm->n_types ||
          F->L->irm->types[src_type].kind != LIR_T_STRUCT) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "struct/tuple pattern used with non-aggregate scrutinee");
        return 1;
      }
      const LangIrType *st = &F->L->irm->types[src_type];
      if (pat->kind == LANG_PAT_STRUCT &&
          (pat->name == NULL || st->name == NULL ||
           strcmp(st->name, pat->name) != 0)) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "struct pattern '%s' does not match scrutinee struct '%s'",
                 pat->name != NULL ? pat->name : "?",
                 st->name != NULL ? st->name : "?");
        return 1;
      }
      if (pat->n_subpatterns != (size_t)st->n_fields) {
        fn_issue(F, SIZE_MAX, "E0201",
                 "struct '%s' expects %u field pattern(s), got %zu",
                 st->name != NULL ? st->name : "?", (unsigned)st->n_fields,
                 pat->n_subpatterns);
        return 1;
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        const LangPattern *sub = &pat->subpatterns[i];
        if (sub->kind == LANG_PAT_WILD) {
          continue;
        }
        uint32_t ftype = st->fields[i].type;
        uint32_t fslot = 0;
        if (fn_add_local(F, "$patf", ftype, &fslot) != 0) {
          return 1;
        }
        size_t lp = fn_emit(F, LIR_LOAD_LOCAL, src_type, sub->span);
        if (lp == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[lp].a = src_slot;
        size_t fg = fn_emit(F, LIR_STRUCT_GET, src_type, sub->span);
        if (fg == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[fg].a = (uint32_t)i;
        size_t stf = fn_emit(F, LIR_STORE_LOCAL, ftype, sub->span);
        if (stf == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[stf].a = fslot;
        if (lower_pattern_match(F, sub, ftype, fslot, fail_label, slots,
                                n_slots) != 0) {
          return 1;
        }
      }
      return 0;
    }
    case LANG_PAT_STRING: {
      if (src_type != LIR_T_STR) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "string pattern used with non-string scrutinee");
        return 1;
      }
      size_t l0 = fn_emit(F, LIR_LOAD_LOCAL, src_type, pat->span);
      if (l0 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[l0].a = src_slot;
      const char *sdata = pat->string_data != NULL ? pat->string_data : "";
      uint32_t sidx = add_string(F->L, sdata, pat->string_length);
      if (sidx == LANG_IR_NO_INDEX) {
        F->failed = 1;
        return 1;
      }
      size_t ps = fn_emit(F, LIR_PUSH_STR, LIR_T_STR, pat->span);
      if (ps == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ps].a = sidx;
      if (fn_emit(F, LIR_EQ, LIR_T_STR, pat->span) == SIZE_MAX) {
        return 1;
      }
      return lower_pattern_jz(F, fail_label, pat->span);
    }
    case LANG_PAT_PATH: {
      if (src_type >= F->L->irm->n_types ||
          F->L->irm->types[src_type].kind != LIR_T_ENUM) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "enum pattern used with non-enum scrutinee");
        return 1;
      }
      const LangNamePath *p = &pat->path;
      if (p->count < 2 || p->parts == NULL) {
        fn_issue(F, SIZE_MAX, "E0200", "malformed enum pattern path");
        return 1;
      }
      const char *ename = p->parts[p->count - 2u];
      const char *vname = p->parts[p->count - 1u];
      const LangIrType *et = &F->L->irm->types[src_type];
      if (et->name == NULL || strcmp(et->name, ename) != 0) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "enum pattern '%s' does not match scrutinee enum '%s'",
                 ename, et->name != NULL ? et->name : "?");
        return 1;
      }
      int vidx = -1;
      for (uint32_t vi = 0; vi < et->n_variants; vi++) {
        if (et->variants[vi].name != NULL &&
            strcmp(et->variants[vi].name, vname) == 0) {
          vidx = (int)vi;
          break;
        }
      }
      if (vidx < 0) {
        fn_issue(F, SIZE_MAX, "E0100", "enum '%s' has no variant '%s'",
                 ename, vname);
        return 1;
      }
      const LangIrVariant *var = &et->variants[(uint32_t)vidx];
      if (pat->n_subpatterns > 0 &&
          pat->n_subpatterns != (size_t)var->n_payload) {
        fn_issue(F, SIZE_MAX, "E0201",
                 "enum variant '%s::%s' expects %u payload pattern(s), "
                 "got %zu",
                 ename, vname, (unsigned)var->n_payload,
                 pat->n_subpatterns);
        return 1;
      }
      size_t l0 = fn_emit(F, LIR_LOAD_LOCAL, src_type, pat->span);
      if (l0 == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[l0].a = src_slot;
      if (fn_emit(F, LIR_ENUM_TAG, src_type, pat->span) == SIZE_MAX) {
        return 1;
      }
      size_t pv = fn_emit(F, LIR_PUSH_I32, LIR_T_I32, pat->span);
      if (pv == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[pv].i64 = (int64_t)vidx;
      if (fn_emit(F, LIR_EQ, LIR_T_I32, pat->span) == SIZE_MAX) {
        return 1;
      }
      if (lower_pattern_jz(F, fail_label, pat->span) != 0) {
        return 1;
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        const LangPattern *sub = &pat->subpatterns[i];
        if (sub->kind == LANG_PAT_WILD) {
          continue;
        }
        uint32_t ptype = var->payload_types[i];
        uint32_t pslot = 0;
        if (fn_add_local(F, "$payload", ptype, &pslot) != 0) {
          return 1;
        }
        size_t lp = fn_emit(F, LIR_LOAD_LOCAL, src_type, sub->span);
        if (lp == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[lp].a = src_slot;
        size_t pe = fn_emit(F, LIR_ENUM_PAYLOAD, src_type, sub->span);
        if (pe == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[pe].a = (uint32_t)vidx;
        F->fn->instrs[pe].b = (uint32_t)i;
        size_t st = fn_emit(F, LIR_STORE_LOCAL, ptype, sub->span);
        if (st == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[st].a = pslot;
        if (lower_pattern_match(F, sub, ptype, pslot, fail_label, slots,
                                n_slots) != 0) {
          return 1;
        }
      }
      return 0;
    }
  }
  return 1;
}

static int ir_pattern_variant_index(FnLower *F, const LangPattern *pat,
                                    uint32_t src_type, uint32_t *out_vidx) {
  if (src_type >= F->L->irm->n_types ||
      F->L->irm->types[src_type].kind != LIR_T_ENUM) {
    fn_issue(F, SIZE_MAX, "E0200",
             "enum pattern used with non-enum scrutinee");
    return 1;
  }
  const LangNamePath *p = &pat->path;
  if (p->count < 2 || p->parts == NULL) {
    fn_issue(F, SIZE_MAX, "E0200", "malformed enum pattern path");
    return 1;
  }
  const char *ename = p->parts[p->count - 2u];
  const char *vname = p->parts[p->count - 1u];
  const LangIrType *et = &F->L->irm->types[src_type];
  if (et->name == NULL || strcmp(et->name, ename) != 0) {
    fn_issue(F, SIZE_MAX, "E0200",
             "enum pattern '%s' does not match scrutinee enum '%s'", ename,
             et->name != NULL ? et->name : "?");
    return 1;
  }
  for (uint32_t vi = 0; vi < et->n_variants; vi++) {
    if (et->variants[vi].name != NULL &&
        strcmp(et->variants[vi].name, vname) == 0) {
      *out_vidx = vi;
      return 0;
    }
  }
  fn_issue(F, SIZE_MAX, "E0100", "enum '%s' has no variant '%s'", ename,
           vname);
  return 1;
}

static int lower_pattern_unmatched(FnLower *F, const LangPattern *pat,
                                   uint32_t src_type, uint32_t src_slot,
                                   LangSpan span, unsigned depth) {
  if (pat == NULL || depth > 64u) {
    return 0;
  }
  if (!fn_type_needs_drop(F, src_type)) {
    return 0;
  }
  switch (pat->kind) {
    case LANG_PAT_WILD:
      return fn_emit_destroy_value(F, src_slot, src_type, span, depth);
    case LANG_PAT_IDENT:
      return 0;
    case LANG_PAT_TUPLE:
    case LANG_PAT_STRUCT: {
      if (src_type >= F->L->irm->n_types ||
          F->L->irm->types[src_type].kind != LIR_T_STRUCT) {
        return 0;
      }
      const LangIrType *st = &F->L->irm->types[src_type];
      if (pat->n_subpatterns != (size_t)st->n_fields) {
        return 0;
      }
      for (size_t i = 0; i < pat->n_subpatterns; i++) {
        const LangPattern *sub = &pat->subpatterns[i];
        if (sub->kind == LANG_PAT_IDENT) {
          continue;
        }
        uint32_t ftype = st->fields[i].type;
        if (!fn_type_needs_drop(F, ftype)) {
          continue;
        }
        uint32_t tmp = 0;
        if (fn_add_local(F, "$unmatched", ftype, &tmp) != 0) {
          return 1;
        }
        size_t ld = fn_emit(F, LIR_LOAD_LOCAL, src_type, sub->span);
        if (ld == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[ld].a = src_slot;
        size_t gi = fn_emit(F, LIR_STRUCT_GET, src_type, sub->span);
        if (gi == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[gi].a = (uint32_t)i;
        size_t sti = fn_emit(F, LIR_STORE_LOCAL, ftype, sub->span);
        if (sti == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[sti].a = tmp;
        if (lower_pattern_unmatched(F, sub, ftype, tmp, sub->span,
                                    depth + 1u) != 0) {
          return 1;
        }
      }
      return 0;
    }
    case LANG_PAT_PATH: {
      uint32_t vidx = 0;
      if (ir_pattern_variant_index(F, pat, src_type, &vidx) != 0) {
        return 1;
      }
      const LangIrType *et = &F->L->irm->types[src_type];
      const LangIrVariant *var = &et->variants[vidx];
      for (uint32_t p = 0; p < var->n_payload; p++) {
        uint32_t ptype = var->payload_types[p];
        if (!fn_type_needs_drop(F, ptype)) {
          continue;
        }
        const LangPattern *sub =
            p < pat->n_subpatterns ? &pat->subpatterns[p] : NULL;
        if (sub != NULL && sub->kind == LANG_PAT_IDENT) {
          continue;
        }
        uint32_t tmp = 0;
        LangSpan us = sub != NULL ? sub->span : span;
        if (fn_add_local(F, "$unmatched", ptype, &tmp) != 0) {
          return 1;
        }
        size_t ld = fn_emit(F, LIR_LOAD_LOCAL, src_type, us);
        if (ld == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[ld].a = src_slot;
        size_t pe = fn_emit(F, LIR_ENUM_PAYLOAD, src_type, us);
        if (pe == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[pe].a = vidx;
        F->fn->instrs[pe].b = p;
        size_t sti = fn_emit(F, LIR_STORE_LOCAL, ptype, us);
        if (sti == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[sti].a = tmp;
        if (sub != NULL) {
          if (lower_pattern_unmatched(F, sub, ptype, tmp, us,
                                      depth + 1u) != 0) {
            return 1;
          }
        } else if (fn_emit_destroy_value(F, tmp, ptype, us, depth) != 0) {
          return 1;
        }
      }
      return 0;
    }
    default:
      return 0;
  }
}

static int lower_match(FnLower *F, const LangStmt *st) {
  const LangExpr *scrut = st->as.match_stmt.scrutinee;
  if (scrut == NULL || scrut->type == NULL) {
    fn_issue(F, SIZE_MAX, "E0000", "malformed match statement");
    return 1;
  }
  uint32_t stype = 0;
  if (lower_expr_type(F, scrut, &stype) != 0) {
    return 1;
  }
  int stype_drop = fn_type_needs_drop(F, stype);
  if (stype_drop) {
    const LangExpr *se = scrut;
    if (se->kind == LANG_EXPR_UNARY && se->as.unary.op == LANG_UN_MOVE) {
      se = se->as.unary.operand;
    }
    if (se != NULL &&
        (se->kind == LANG_EXPR_FIELD || se->kind == LANG_EXPR_INDEX ||
         (se->kind == LANG_EXPR_UNARY &&
          se->as.unary.op == LANG_UN_DEREF))) {
      fn_issue(F, SIZE_MAX, "E0200",
               "matching a drop-typed field or element by value is not "
               "supported; match the whole value");
      return 1;
    }
  }
  uint32_t tmp = 0;
  if (fn_add_local(F, "$match", stype, &tmp) != 0) {
    return 1;
  }
  if (lower_expr(F, scrut) != 0) {
    return 1;
  }
  size_t stmp = fn_emit(F, LIR_STORE_LOCAL, stype, scrut->span);
  if (stmp == SIZE_MAX) {
    return 1;
  }
  F->fn->instrs[stmp].a = tmp;
  size_t match_mark = F->n_drops;
  size_t temp_drop_idx = SIZE_MAX;
  if (stype_drop) {
    temp_drop_idx = F->n_drops;
    if (fn_add_drop(F, tmp, stype, F->scope_depth, scrut->span, 1) != 0) {
      return 1;
    }
    const LangExpr *se = scrut;
    if (se->kind == LANG_EXPR_UNARY && se->as.unary.op == LANG_UN_MOVE) {
      se = se->as.unary.operand;
    }
    if (se != NULL && se->kind == LANG_EXPR_IDENT) {
      if (fn_mark_moved_expr(F, se, scrut->span) != 0) {
        return 1;
      }
    }
  }
  uint32_t end_label = fn_new_label(F);
  for (size_t ai = 0; ai < st->as.match_stmt.n_arms; ai++) {
    const LangMatchArm *arm = &st->as.match_stmt.arms[ai];
    size_t arm_mark = F->n_drops;
    uint32_t arm_fail = fn_new_label(F);
    uint32_t next_label = fn_new_label(F);
    size_t save_entries = F->n_entries;
    PatternBindSlot pb_slots[LIR_MAX_PATTERN_BINDINGS];
    size_t n_pb_slots = 0;
    F->scope_depth++;
    if (lower_pattern_prepare(F, &arm->pattern, stype, pb_slots,
                              &n_pb_slots, arm->span) != 0 ||
        lower_pattern_match(F, &arm->pattern, stype, tmp, arm_fail,
                            pb_slots, n_pb_slots) != 0) {
      F->scope_depth--;
      F->n_drops = arm_mark;
      F->n_entries = save_entries;
      return 1;
    }
    if (arm->guard != NULL) {
      if (lower_expr(F, arm->guard) != 0) {
        F->scope_depth--;
        F->n_drops = arm_mark;
        F->n_entries = save_entries;
        return 1;
      }
      size_t gj = fn_emit(F, LIR_JZ, LIR_T_BOOL, arm->guard->span);
      if (gj == SIZE_MAX) {
        F->scope_depth--;
        F->n_drops = arm_mark;
        F->n_entries = save_entries;
        return 1;
      }
      F->fn->instrs[gj].a = arm_fail;
    }
    for (size_t di = arm_mark; di < F->n_drops; di++) {
      if (fn_set_entry_flags(F, &F->drops[di], 1, arm->span) != 0) {
        F->scope_depth--;
        F->n_drops = arm_mark;
        F->n_entries = save_entries;
        return 1;
      }
    }
    if (stype_drop) {
      if (fn_set_entry_flags(F, &F->drops[temp_drop_idx], 0,
                             scrut->span) != 0 ||
          lower_pattern_unmatched(F, &arm->pattern, stype, tmp, arm->span,
                                  0u) != 0) {
        F->scope_depth--;
        F->n_drops = arm_mark;
        F->n_entries = save_entries;
        return 1;
      }
    }
    int arm_exits = 0;
    if (arm->block != NULL) {
      if (lower_block(F, arm->block) != 0) {
        F->scope_depth--;
        F->n_drops = arm_mark;
        F->n_entries = save_entries;
        return 1;
      }
      arm_exits = block_always_exits(arm->block);
    } else if (arm->expr != NULL) {
      if (lower_expr(F, arm->expr) != 0) {
        F->scope_depth--;
        F->n_drops = arm_mark;
        F->n_entries = save_entries;
        return 1;
      }
      if (arm->expr->type != NULL &&
          arm->expr->type->kind != LANG_TYPE_VOID) {
        uint32_t et = 0;
        if (lower_expr_type(F, arm->expr, &et) != 0) {
          F->scope_depth--;
          F->n_drops = arm_mark;
          F->n_entries = save_entries;
          return 1;
        }
        if (fn_type_needs_drop(F, et) &&
            expr_is_temp_value(arm->expr)) {
          uint32_t rtmp = 0;
          if (fn_add_local(F, "$matchres", et, &rtmp) != 0) {
            F->scope_depth--;
            F->n_drops = arm_mark;
            F->n_entries = save_entries;
            return 1;
          }
          size_t rsi = fn_emit(F, LIR_STORE_LOCAL, et, arm->expr->span);
          if (rsi == SIZE_MAX) {
            F->scope_depth--;
            F->n_drops = arm_mark;
            F->n_entries = save_entries;
            return 1;
          }
          F->fn->instrs[rsi].a = rtmp;
          if (fn_emit_destroy_value(F, rtmp, et, arm->expr->span, 0u) !=
              0) {
            F->scope_depth--;
            F->n_drops = arm_mark;
            F->n_entries = save_entries;
            return 1;
          }
        } else if (fn_emit(F, LIR_POP, LANG_IR_NO_INDEX,
                           arm->expr->span) == SIZE_MAX) {
          F->scope_depth--;
          F->n_drops = arm_mark;
          F->n_entries = save_entries;
          return 1;
        }
      }
    }
    if (!arm_exits) {
      if (fn_emit_drops_from(F, arm_mark) != 0) {
        F->scope_depth--;
        F->n_drops = arm_mark;
        F->n_entries = save_entries;
        return 1;
      }
      size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, arm->span);
      if (jm == SIZE_MAX) {
        F->scope_depth--;
        F->n_drops = arm_mark;
        F->n_entries = save_entries;
        return 1;
      }
      F->fn->instrs[jm].a = end_label;
    }
    size_t lf = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, arm->span);
    if (lf == SIZE_MAX) {
      F->scope_depth--;
      F->n_drops = arm_mark;
      F->n_entries = save_entries;
      return 1;
    }
    F->fn->instrs[lf].a = arm_fail;
    if (fn_emit_drops_from(F, arm_mark) != 0) {
      F->scope_depth--;
      F->n_drops = arm_mark;
      F->n_entries = save_entries;
      return 1;
    }
    size_t ln = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, arm->span);
    if (ln == SIZE_MAX) {
      F->scope_depth--;
      F->n_drops = arm_mark;
      F->n_entries = save_entries;
      return 1;
    }
    F->fn->instrs[ln].a = next_label;
    F->scope_depth--;
    F->n_drops = arm_mark;
    F->n_entries = save_entries;
  }
  if (temp_drop_idx != SIZE_MAX) {
    if (fn_emit_drop_one(F, &F->drops[temp_drop_idx], st->span) != 0) {
      F->n_drops = match_mark;
      return 1;
    }
  }
  /* No arm matched: fail closed with a clear runtime error (exit 1). */
  {
    LangSpan sp = st->span;
    size_t pf = fn_emit(F, LIR_PUSH_BOOL, LIR_T_BOOL, sp);
    if (pf == SIZE_MAX) {
      F->n_drops = match_mark;
      return 1;
    }
    F->fn->instrs[pf].u64 = 0;
    size_t af = fn_emit(F, LIR_CALL_BUILTIN, LIR_T_VOID, sp);
    if (af == SIZE_MAX) {
      F->n_drops = match_mark;
      return 1;
    }
    F->fn->instrs[af].a = LIR_B_ASSERT;
    F->fn->instrs[af].b = 1;
  }
  size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
  if (le == SIZE_MAX) {
    F->n_drops = match_mark;
    return 1;
  }
  F->fn->instrs[le].a = end_label;
  F->n_drops = match_mark;
  return 0;
}

static int lower_stmt(FnLower *F, const LangStmt *st) {
  if (F->failed || st == NULL) {
    return 1;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL: {
      uint32_t t = 0;
      if (lower_type(F->L, st->as.local.type, &t) != 0) {
        return 1;
      }
      if (t == LIR_T_VOID) {
        fn_issue(F, SIZE_MAX, "E0200", "local cannot have type void");
        return 1;
      }
      if (lower_expr_implicit_move(F, st->as.local.init) != 0) {
        return 1;
      }
      uint32_t slot = 0;
      if (fn_add_local(F, st->as.local.name, t, &slot) != 0) {
        return 1;
      }
      size_t si = fn_emit(F, LIR_STORE_LOCAL, t, st->span);
      if (si == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[si].a = slot;
      if (fn_push_entry(F, st->as.local.name, slot) != 0) {
        return 1;
      }
      uint32_t gkind = ir_lang_type_guard_kind(st->as.local.type);
      if (gkind != 0u) {
        if (fn_add_guard_drop(F, slot, gkind, F->scope_depth,
                              st->span) != 0) {
          return 1;
        }
      } else if (fn_type_needs_drop(F, t) &&
                 fn_add_drop(F, slot, t, F->scope_depth, st->span, 1) != 0) {
        return 1;
      }
      return 0;
    }
    case LANG_STMT_EXPR: {
      const LangExpr *e = st->as.expr_stmt.expr;
      if (lower_expr(F, e) != 0) {
        return 1;
      }
      if (e->type != NULL && e->type->kind != LANG_TYPE_VOID) {
        uint32_t t = 0;
        if (lower_expr_type(F, e, &t) != 0) {
          return 1;
        }
        if (fn_type_needs_drop(F, t) && expr_is_temp_value(e)) {
          uint32_t tmp = 0;
          if (fn_add_local(F, "$drop_temp", t, &tmp) != 0) {
            return 1;
          }
          size_t si = fn_emit(F, LIR_STORE_LOCAL, t, st->span);
          if (si == SIZE_MAX) {
            return 1;
          }
          F->fn->instrs[si].a = tmp;
          size_t mark = F->n_drops;
          if (fn_add_drop(F, tmp, t, F->scope_depth, st->span, 1) != 0) {
            return 1;
          }
          if (fn_emit_drop_one(F, &F->drops[mark], st->span) != 0) {
            return 1;
          }
          F->n_drops = mark;
          return 0;
        }
        return fn_emit(F, LIR_POP, LANG_IR_NO_INDEX, st->span) == SIZE_MAX
                   ? 1
                   : 0;
      }
      return 0;
    }
    case LANG_STMT_IF: {
      if (lower_expr(F, st->as.if_stmt.cond) != 0) {
        return 1;
      }
      uint32_t lbl_else = fn_new_label(F);
      uint32_t lbl_end = fn_new_label(F);
      size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, st->span);
      if (jz == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jz].a = lbl_else;
      if (lower_block(F, st->as.if_stmt.then_block) != 0) {
        return 1;
      }
      size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, st->span);
      if (jm == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jm].a = lbl_end;
      size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
      if (le == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[le].a = lbl_else;
      if (st->as.if_stmt.else_if != NULL) {
        if (lower_stmt(F, st->as.if_stmt.else_if) != 0) {
          return 1;
        }
      } else if (st->as.if_stmt.else_block != NULL) {
        if (lower_block(F, st->as.if_stmt.else_block) != 0) {
          return 1;
        }
      }
      size_t lx = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
      if (lx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lx].a = lbl_end;
      return 0;
    }
    case LANG_STMT_WHILE: {
      uint32_t lbl_hdr = fn_new_label(F);
      uint32_t lbl_end = fn_new_label(F);
      size_t lh = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
      if (lh == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lh].a = lbl_hdr;
      if (lower_expr(F, st->as.while_stmt.cond) != 0) {
        return 1;
      }
      size_t jz = fn_emit(F, LIR_JZ, LIR_T_BOOL, st->span);
      if (jz == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jz].a = lbl_end;
      if (fn_enter_loop(F, lbl_end, lbl_hdr, st->as.while_stmt.label,
                        st->span) != 0) {
        return 1;
      }
      int rc = lower_block(F, st->as.while_stmt.body);
      F->n_loops--;
      if (rc != 0) {
        return 1;
      }
      size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, st->span);
      if (jm == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jm].a = lbl_hdr;
      size_t lx = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
      if (lx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lx].a = lbl_end;
      return 0;
    }
    case LANG_STMT_LOOP: {
      uint32_t lbl_start = fn_new_label(F);
      uint32_t lbl_end = fn_new_label(F);
      size_t ls = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
      if (ls == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[ls].a = lbl_start;
      if (fn_enter_loop(F, lbl_end, lbl_start, st->as.loop_stmt.label,
                        st->span) != 0) {
        return 1;
      }
      int rc = lower_block(F, st->as.loop_stmt.body);
      F->n_loops--;
      if (rc != 0) {
        return 1;
      }
      size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, st->span);
      if (jm == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[jm].a = lbl_start;
      size_t lx = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
      if (lx == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[lx].a = lbl_end;
      return 0;
    }
    case LANG_STMT_FOR:
      return lower_for(F, st);
    case LANG_STMT_RETURN: {
      if (F->in_defer > 0) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "control flow inside a defer block is not allowed");
        return 1;
      }
      uint32_t rt = F->fn->ret_type;
      if (st->as.return_stmt.value == NULL) {
        if (rt != LIR_T_VOID) {
          fn_issue(F, SIZE_MAX, "E0200",
                   "return without a value in non-void function");
          return 1;
        }
        if (fn_has_active_defer(F) &&
            fn_emit_defers_exiting_depth(F, 0, 0) != 0) {
          return 1;
        }
        if (fn_emit_scopes_exiting_depth(F, 0) != 0 ||
            fn_emit_drops_exiting_depth(F, 0) != 0) {
          return 1;
        }
        if (fn_emit_contract_exit(F, LIR_T_VOID, st->span) != 0) {
          return 1;
        }
        if (fn_emit_view_token_clear(F, st->span) != 0) {
          return 1;
        }
        return fn_emit(F, LIR_RET, LIR_T_VOID, st->span) == SIZE_MAX ? 1 : 0;
      }
      if (rt == LIR_T_VOID) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "return with a value in void function");
        return 1;
      }
      if (lower_expr_implicit_move(F, st->as.return_stmt.value) != 0) {
        return 1;
      }
      LangTryShape rshape;
      if (fn_has_active_errdefer(F) &&
          lir_try_shape(&F->L->irm->types[rt], &rshape) !=
              LANG_TRY_ENUM_NONE) {
        /* Returning Err/None is an explicit error-path exit: run errdefer
         * blocks only on that path, while normal defers run on both. */
        uint32_t tmp = 0;
        if (fn_add_local(F, "$ret", rt, &tmp) != 0) {
          return 1;
        }
        size_t si = fn_emit(F, LIR_STORE_LOCAL, rt, st->span);
        if (si == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[si].a = tmp;
        size_t li = fn_emit(F, LIR_LOAD_LOCAL, rt, st->span);
        if (li == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[li].a = tmp;
        if (fn_emit(F, LIR_ENUM_TAG, rt, st->span) == SIZE_MAX) {
          return 1;
        }
        if (emit_int_push(F, LIR_T_I32, (uint64_t)rshape.err_variant,
                          st->span) != 0) {
          return 1;
        }
        if (fn_emit(F, LIR_EQ, LIR_T_I32, st->span) == SIZE_MAX) {
          return 1;
        }
        uint32_t lbl_err = fn_new_label(F);
        uint32_t lbl_common = fn_new_label(F);
        size_t jnz = fn_emit(F, LIR_JNZ, LIR_T_BOOL, st->span);
        if (jnz == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[jnz].a = lbl_err;
        if (fn_emit_defers_exiting_depth(F, 0, 0) != 0 ||
            fn_emit_scopes_exiting_depth(F, 0) != 0 ||
            fn_emit_drops_exiting_depth(F, 0) != 0) {
          return 1;
        }
        size_t jm = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, st->span);
        if (jm == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[jm].a = lbl_common;
        size_t le = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
        if (le == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[le].a = lbl_err;
        if (fn_emit_defers_exiting_depth(F, 0, 1) != 0 ||
            fn_emit_scopes_exiting_depth(F, 0) != 0 ||
            fn_emit_drops_exiting_depth(F, 0) != 0) {
          return 1;
        }
        size_t lc = fn_emit(F, LIR_LABEL, LANG_IR_NO_INDEX, st->span);
        if (lc == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[lc].a = lbl_common;
        size_t lret = fn_emit(F, LIR_LOAD_LOCAL, rt, st->span);
        if (lret == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[lret].a = tmp;
      } else if (fn_has_active_defer(F) || fn_has_any_drop(F) ||
                 fn_has_active_scope(F)) {
        /* Preserve the return value across deferred cleanup. */
        uint32_t tmp = 0;
        if (fn_add_local(F, "$ret", rt, &tmp) != 0) {
          return 1;
        }
        size_t si = fn_emit(F, LIR_STORE_LOCAL, rt, st->span);
        if (si == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[si].a = tmp;
        if (fn_emit_defers_exiting_depth(F, 0, 0) != 0 ||
            fn_emit_scopes_exiting_depth(F, 0) != 0 ||
            fn_emit_drops_exiting_depth(F, 0) != 0) {
          return 1;
        }
        size_t li = fn_emit(F, LIR_LOAD_LOCAL, rt, st->span);
        if (li == SIZE_MAX) {
          return 1;
        }
        F->fn->instrs[li].a = tmp;
      }
      if (fn_emit_contract_exit(F, rt, st->span) != 0) {
        return 1;
      }
      if (fn_emit_view_token_clear(F, st->span) != 0) {
        return 1;
      }
      return fn_emit(F, LIR_RET, rt, st->span) == SIZE_MAX ? 1 : 0;
    }
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE: {
      if (F->in_defer > 0) {
        fn_issue(F, SIZE_MAX, "E0200",
                 "control flow inside a defer block is not allowed");
        return 1;
      }
      const char *label = st->as.break_continue.label;
      const LoopCtx *lc = fn_find_loop(F, label);
      if (lc == NULL) {
        if (label != NULL) {
          fn_issue(F, SIZE_MAX, "E0200", "unknown loop label '%s'", label);
        } else {
          fn_issue(F, SIZE_MAX, "E0000", "break/continue outside loop");
        }
        return 1;
      }
      uint32_t target = st->kind == LANG_STMT_BREAK ? lc->break_label
                                                    : lc->continue_label;
      size_t keep_depth = lc->scope_depth;
      if (fn_emit_defers_exiting_depth(F, keep_depth, 0) != 0 ||
          fn_emit_scopes_exiting_depth(F, keep_depth) != 0 ||
          fn_emit_drops_exiting_depth(F, keep_depth) != 0) {
        return 1;
      }
      size_t j = fn_emit(F, LIR_JMP, LANG_IR_NO_INDEX, st->span);
      if (j == SIZE_MAX) {
        return 1;
      }
      F->fn->instrs[j].a = target;
      return 0;
    }
    case LANG_STMT_UNCHECKED: {
      if (st->as.unchecked_stmt.requires != NULL) {
        if (lower_expr(F, st->as.unchecked_stmt.requires) != 0) {
          return 1;
        }
        if (fn_emit_contract_check(F, st->as.unchecked_stmt.requires->span) !=
            0) {
          return 1;
        }
      }
      return lower_block(F, st->as.unchecked_stmt.body);
    }
    case LANG_STMT_DEFER:
      return fn_add_defer(F, st);
    case LANG_STMT_MATCH:
      return lower_match(F, st);
    case LANG_STMT_SCOPE:
      return lower_scope_stmt(F, st);
  }
  fn_issue(F, SIZE_MAX, "E0200", "statement is not supported");
  return 1;
}

static const LangParam *ir_item_params(const LangItem *it, size_t *n) {
  if (it != NULL && it->kind == LANG_ITEM_TEST) {
    if (n != NULL) {
      *n = it->as.test_decl.n_params;
    }
    return it->as.test_decl.params;
  }
  if (it != NULL && it->kind == LANG_ITEM_FN) {
    if (n != NULL) {
      *n = it->as.fn.n_params;
    }
    return it->as.fn.params;
  }
  if (it != NULL && it->kind == LANG_ITEM_EXTERN) {
    if (n != NULL) {
      *n = it->as.extern_decl.n_params;
    }
    return it->as.extern_decl.params;
  }
  if (n != NULL) {
    *n = 0;
  }
  return NULL;
}

static const LangBlock *ir_item_body(const LangItem *it) {
  if (it == NULL) {
    return NULL;
  }
  if (it->kind == LANG_ITEM_TEST) {
    return it->as.test_decl.body;
  }
  return it->kind == LANG_ITEM_FN ? it->as.fn.body : NULL;
}

static const LangType *ir_item_return_type(const LangItem *it) {
  if (it == NULL) {
    return NULL;
  }
  if (it->kind == LANG_ITEM_TEST) {
    return it->as.test_decl.return_type;
  }
  if (it->kind == LANG_ITEM_FN) {
    return it->as.fn.return_type;
  }
  return it->kind == LANG_ITEM_EXTERN ? it->as.extern_decl.return_type : NULL;
}

static int fn_add_header(Lower *L, const LangItem *it, int is_extern,
                         const char *name_override, uint32_t *out_index) {
  LangIrModule *m = L->irm;
  if (m->n_funcs == m->cap_funcs) {
    size_t nc = m->cap_funcs == 0 ? 16u : m->cap_funcs * 2u;
    LangIrFunction *grown = (LangIrFunction *)realloc(
        m->funcs, nc * sizeof(LangIrFunction));
    if (grown == NULL) {
      mod_issue(L, "E0000", "out of memory adding function");
      return 1;
    }
    m->funcs = grown;
    m->cap_funcs = nc;
  }
  LangIrFunction *fn = &m->funcs[m->n_funcs];
  memset(fn, 0, sizeof(*fn));
  fn->name = ir_strdup(name_override != NULL ? name_override : it->name);
  if (fn->name == NULL) {
    mod_issue(L, "E0000", "out of memory adding function");
    return 1;
  }
  fn->is_extern = is_extern;
  fn->decl_line = it->span.line;
  size_t n_params = 0;
  const LangParam *params = ir_item_params(it, &n_params);
  const LangType *ret = ir_item_return_type(it);
  if (ret == NULL) {
    fn->ret_type = LIR_T_VOID;
  } else {
    if (lower_type(L, ret, &fn->ret_type) != 0) {
      free(fn->name);
      fn->name = NULL;
      return 1;
    }
  }
  if (n_params > 0) {
    fn->param_types =
        (uint32_t *)calloc(n_params, sizeof(uint32_t));
    if (fn->param_types == NULL) {
      mod_issue(L, "E0000", "out of memory adding function parameters");
      free(fn->name);
      fn->name = NULL;
      return 1;
    }
    fn->n_params = n_params;
    for (size_t i = 0; i < n_params; i++) {
      if (params[i].type == NULL) {
        mod_issue(L, "E0200", "parameter '%s' has no resolved type",
                  params[i].name != NULL ? params[i].name : "?");
        return 1;
      }
      if (lower_type(L, params[i].type, &fn->param_types[i]) != 0) {
        return 1;
      }
      if (fn->param_types[i] == LIR_T_VOID) {
        mod_issue(L, "E0200", "parameter cannot have type void");
        return 1;
      }
    }
  }
  *out_index = (uint32_t)m->n_funcs;
  m->n_funcs++;
  return 0;
}

static int expr_has_view_addr(const LangExpr *e);

static int block_has_view_addr(const LangBlock *blk) {
  if (blk == NULL) {
    return 0;
  }
  for (size_t i = 0; i < blk->count; i++) {
    const LangStmt *st = blk->stmts[i];
    if (st == NULL) {
      continue;
    }
    switch (st->kind) {
      case LANG_STMT_LOCAL:
        if (expr_has_view_addr(st->as.local.init)) {
          return 1;
        }
        break;
      case LANG_STMT_EXPR:
        if (expr_has_view_addr(st->as.expr_stmt.expr)) {
          return 1;
        }
        break;
      case LANG_STMT_IF: {
        const LangStmt *ei = st;
        while (ei != NULL && ei->kind == LANG_STMT_IF) {
          if (expr_has_view_addr(ei->as.if_stmt.cond) ||
              block_has_view_addr(ei->as.if_stmt.then_block) ||
              block_has_view_addr(ei->as.if_stmt.else_block)) {
            return 1;
          }
          ei = ei->as.if_stmt.else_if;
        }
        break;
      }
      case LANG_STMT_WHILE:
        if (expr_has_view_addr(st->as.while_stmt.cond) ||
            block_has_view_addr(st->as.while_stmt.body)) {
          return 1;
        }
        break;
      case LANG_STMT_FOR:
        if (expr_has_view_addr(st->as.for_stmt.iter) ||
            block_has_view_addr(st->as.for_stmt.body)) {
          return 1;
        }
        break;
      case LANG_STMT_LOOP:
        if (block_has_view_addr(st->as.loop_stmt.body)) {
          return 1;
        }
        break;
      case LANG_STMT_RETURN:
        if (expr_has_view_addr(st->as.return_stmt.value)) {
          return 1;
        }
        break;
      case LANG_STMT_DEFER:
        if (block_has_view_addr(st->as.defer_stmt.body)) {
          return 1;
        }
        break;
      case LANG_STMT_UNCHECKED:
        if (expr_has_view_addr(st->as.unchecked_stmt.requires) ||
            block_has_view_addr(st->as.unchecked_stmt.body)) {
          return 1;
        }
        break;
      case LANG_STMT_SCOPE:
        if (block_has_view_addr(st->as.scope_stmt.body)) {
          return 1;
        }
        break;
      case LANG_STMT_MATCH:
        if (expr_has_view_addr(st->as.match_stmt.scrutinee)) {
          return 1;
        }
        for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
          const LangMatchArm *arm = &st->as.match_stmt.arms[a];
          if (expr_has_view_addr(arm->guard) ||
              block_has_view_addr(arm->block) ||
              expr_has_view_addr(arm->expr)) {
            return 1;
          }
        }
        break;
      default:
        break;
    }
  }
  return 0;
}

static int expr_has_view_addr(const LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  if (e->kind == LANG_EXPR_UNARY &&
      (e->as.unary.op == LANG_UN_ADDR || e->as.unary.op == LANG_UN_ADDR_MUT) &&
      e->type != NULL && e->type->is_view) {
    return 1;
  }
  switch (e->kind) {
    case LANG_EXPR_UNARY:
      return expr_has_view_addr(e->as.unary.operand);
    case LANG_EXPR_BINARY:
      return expr_has_view_addr(e->as.binary.lhs) ||
             expr_has_view_addr(e->as.binary.rhs);
    case LANG_EXPR_ASSIGN:
      return expr_has_view_addr(e->as.assign.target) ||
             expr_has_view_addr(e->as.assign.value);
    case LANG_EXPR_CALL:
      if (expr_has_view_addr(e->as.call.callee)) {
        return 1;
      }
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        if (expr_has_view_addr(e->as.call.args[i])) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_INDEX:
      return expr_has_view_addr(e->as.index.base) ||
             expr_has_view_addr(e->as.index.index);
    case LANG_EXPR_FIELD:
      return expr_has_view_addr(e->as.field.base);
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (expr_has_view_addr(e->as.array.elems[i])) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        if (expr_has_view_addr(e->as.tuple.elems[i])) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_BLOCK:
      return block_has_view_addr(e->as.block.block);
    case LANG_EXPR_CAST:
      return expr_has_view_addr(e->as.cast.operand);
    case LANG_EXPR_TRY:
      return expr_has_view_addr(e->as.try_expr.operand);
    case LANG_EXPR_COALESCE:
      return expr_has_view_addr(e->as.coalesce.lhs) ||
             expr_has_view_addr(e->as.coalesce.rhs);
    case LANG_EXPR_SPAWN:
      return expr_has_view_addr(e->as.spawn.call);
    default:
      return 0;
  }
}

static int lower_one_function(Lower *L, uint32_t fidx, const LangItem *it) {
  LangIrFunction *fn = &L->irm->funcs[fidx];
  FnLower F;
  memset(&F, 0, sizeof(F));
  F.L = L;
  F.fn = fn;
  F.fidx = fidx;
  F.contract_item = it;
  F.result_slot = 0;
  size_t ast_n_params = 0;
  const LangParam *params = ir_item_params(it, &ast_n_params);
  (void)ast_n_params;
  for (size_t i = 0; i < fn->n_params; i++) {
    uint32_t slot = 0;
    if (fn_add_local(&F, params[i].name != NULL ? params[i].name : "$p",
                     fn->param_types[i], &slot) != 0) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
    if (slot != (uint32_t)i) {
      fn_issue(&F, SIZE_MAX, "E0000", "parameter slot mismatch");
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
    if (fn_push_entry(&F, fn->locals[slot].name, slot) != 0) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
  }
  if (params != NULL) {
    for (size_t i = 0; i < fn->n_params && i < ast_n_params; i++) {
      if (!params[i].is_move || params[i].type == NULL) {
        continue;
      }
      if (fn_type_needs_drop(&F, fn->param_types[i]) &&
          fn_add_drop(&F, (uint32_t)i, fn->param_types[i], 1u,
                      params[i].span, 1) != 0) {
        free(F.entries);
        free(F.defers);
        fn_free_drop_entries(&F);
        return 1;
      }
    }
  }
  int rc = 0;
  const LangBlock *body = ir_item_body(it);
  if (body != NULL && block_has_view_addr(body)) {
    uint32_t tok = 0;
    if (fn_add_local(&F, "$view_owner", LIR_T_I64, &tok) != 0) {
      rc = 1;
    } else {
      F.view_token_slot = tok;
      F.has_view_token = 1;
      size_t zi = fn_emit(&F, LIR_PUSH_I64, LIR_T_I64, it->span);
      if (zi == SIZE_MAX) {
        rc = 1;
      } else {
        F.fn->instrs[zi].i64 = 1;
        size_t si = fn_emit(&F, LIR_STORE_LOCAL, LIR_T_I64, it->span);
        if (si == SIZE_MAX) {
          rc = 1;
        } else {
          F.fn->instrs[si].a = tok;
        }
      }
    }
  }
  if (rc == 0) {
    rc = fn_emit_contract_entry(&F);
  }
  if (body == NULL) {
    rc = 1;
  }
  if (rc == 0) {
    int exits = block_always_exits(body);
    rc = lower_block(&F, body);
    if (rc == 0 && !F.failed) {
      LangIrOp last = fn->n_instrs > 0 ? fn->instrs[fn->n_instrs - 1u].op
                                       : LIR_NOP;
      (void)exits;
      if (last != LIR_RET) {
        LangSpan sp;
        memset(&sp, 0, sizeof(sp));
        if (fn->n_instrs > 0) {
          sp.line = fn->instrs[fn->n_instrs - 1u].line;
          sp.column = fn->instrs[fn->n_instrs - 1u].col;
        }
        if (fn_emit_drops_exiting_depth(&F, 0) != 0) {
          rc = 1;
        } else if (fn->ret_type == LIR_T_VOID) {
          if (fn_emit_contract_exit(&F, LIR_T_VOID, sp) != 0 ||
              fn_emit_view_token_clear(&F, sp) != 0 ||
              fn_emit(&F, LIR_RET, LIR_T_VOID, sp) == SIZE_MAX) {
            rc = 1;
          }
        } else if (emit_zero_value(&F, fn->ret_type, sp) != 0 ||
                   fn_emit_contract_exit(&F, fn->ret_type, sp) != 0 ||
                   fn_emit_view_token_clear(&F, sp) != 0 ||
                   fn_emit(&F, LIR_RET, fn->ret_type, sp) == SIZE_MAX) {
          rc = 1;
        }
      }
    }
  }
  if (rc == 0 && !F.failed) {
    size_t nflags = 0;
    size_t add = 0;
    for (size_t i = 0; i < fn->n_locals; i++) {
      const LangIrLocal *lc = &fn->locals[i];
      if (lc->name != NULL && strcmp(lc->name, "$dropflag") == 0) {
        nflags++;
        add += 2u;
      } else if (lc->name != NULL &&
                 strcmp(lc->name, "$dropflags") == 0 &&
                 lc->type < F.L->irm->n_types &&
                 F.L->irm->types[lc->type].kind == LIR_T_ARRAY &&
                 F.L->irm->types[lc->type].len >= 0) {
        nflags++;
        add += (size_t)F.L->irm->types[lc->type].len + 2u;
      }
    }
    if (nflags > 0) {
      size_t oldn = fn->n_instrs;
      if (oldn > SIZE_MAX / sizeof(LangIrInstr) - add) {
        fn_issue(&F, SIZE_MAX, "E0000", "instruction count overflow");
        rc = 1;
      } else {
        LangIrInstr *old = fn->instrs;
        LangIrInstr *ni = (LangIrInstr *)calloc(oldn + add,
                                                sizeof(LangIrInstr));
        if (ni == NULL) {
          fn_issue(&F, SIZE_MAX, "E0000",
                   "out of memory lowering function");
          rc = 1;
        } else {
          uint32_t pline = oldn > 0 ? old[0].line : 0u;
          uint32_t pcol = oldn > 0 ? old[0].col : 0u;
          size_t w = 0;
          for (size_t i = 0; i < fn->n_locals; i++) {
            const LangIrLocal *lc = &fn->locals[i];
            if (lc->name == NULL) {
              continue;
            }
            if (strcmp(lc->name, "$dropflag") == 0) {
              LangIrInstr *p = &ni[w++];
              p->op = LIR_PUSH_BOOL;
              p->type = LIR_T_BOOL;
              p->a = LANG_IR_NO_INDEX;
              p->u64 = 0;
              p->line = pline;
              p->col = pcol;
              LangIrInstr *s = &ni[w++];
              s->op = LIR_STORE_LOCAL;
              s->type = LIR_T_BOOL;
              s->a = (uint32_t)i;
              s->line = pline;
              s->col = pcol;
            } else if (strcmp(lc->name, "$dropflags") == 0 &&
                       lc->type < F.L->irm->n_types &&
                       F.L->irm->types[lc->type].kind == LIR_T_ARRAY &&
                       F.L->irm->types[lc->type].len >= 0) {
              int64_t chunks = F.L->irm->types[lc->type].len;
              for (int64_t c = 0; c < chunks; c++) {
                LangIrInstr *p = &ni[w++];
                p->op = LIR_PUSH_U64;
                p->type = LIR_T_U64;
                p->a = LANG_IR_NO_INDEX;
                p->u64 = 0;
                p->line = pline;
                p->col = pcol;
              }
              LangIrInstr *a = &ni[w++];
              a->op = LIR_ARRAY_NEW;
              a->type = lc->type;
              a->a = (uint32_t)chunks;
              a->line = pline;
              a->col = pcol;
              LangIrInstr *s = &ni[w++];
              s->op = LIR_STORE_LOCAL;
              s->type = lc->type;
              s->a = (uint32_t)i;
              s->line = pline;
              s->col = pcol;
            }
          }
          if (oldn > 0) {
            memcpy(ni + add, old, oldn * sizeof(LangIrInstr));
          }
          free(old);
          fn->instrs = ni;
          fn->n_instrs = oldn + add;
        }
      }
    }
  }
  free(F.entries);
  free(F.defers);
  fn_free_drop_entries(&F);
  return (rc != 0 || F.failed) ? 1 : 0;
}

static int lower_init_function(Lower *L, uint32_t fidx) {
  LangIrFunction *fn = &L->irm->funcs[fidx];
  FnLower F;
  memset(&F, 0, sizeof(F));
  F.L = L;
  F.fn = fn;
  F.fidx = fidx;
  int rc = 0;
  size_t g = 0;
  for (size_t i = 0; i < L->mod->n_items && rc == 0; i++) {
    const LangItem *it = L->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_GLOBAL) {
      continue;
    }
    if (g >= L->irm->n_globals) {
      break;
    }
    if (lower_expr(&F, it->as.const_decl.init) != 0) {
      rc = 1;
      break;
    }
    size_t si = fn_emit(&F, LIR_STORE_GLOBAL, L->irm->globals[g].type,
                        it->span);
    if (si == SIZE_MAX) {
      rc = 1;
      break;
    }
    F.fn->instrs[si].a = (uint32_t)g;
    g++;
  }
  if (rc == 0 && !F.failed) {
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    if (fn->n_instrs > 0) {
      sp.line = fn->instrs[fn->n_instrs - 1u].line;
      sp.column = fn->instrs[fn->n_instrs - 1u].col;
    }
    if (fn_emit(&F, LIR_RET, LIR_T_VOID, sp) == SIZE_MAX) {
      rc = 1;
    }
  }
  free(F.entries);
  free(F.defers);
  fn_free_drop_entries(&F);
  return (rc != 0 || F.failed) ? 1 : 0;
}

typedef struct ReachCtx {
  const LangModule *mod;
  unsigned char *mark;
  size_t *queue;
  size_t qhead;
  size_t qtail;
  size_t qcap;
} ReachCtx;

static void reach_enqueue(ReachCtx *rc, size_t idx) {
  if (rc->mark[idx]) {
    return;
  }
  rc->mark[idx] = 1;
  if (rc->qtail < rc->qcap) {
    rc->queue[rc->qtail++] = idx;
  }
}

static void reach_name(ReachCtx *rc, const char *name) {
  if (name == NULL) {
    return;
  }
  for (size_t i = 0; i < rc->mod->n_items; i++) {
    const LangItem *it = rc->mod->items[i];
    if (it == NULL || it->name == NULL) {
      continue;
    }
    if (strcmp(it->name, name) != 0) {
      continue;
    }
    if ((it->kind == LANG_ITEM_FN && it->as.fn.body != NULL) ||
        it->kind == LANG_ITEM_CONST || it->kind == LANG_ITEM_GLOBAL) {
      reach_enqueue(rc, i);
    }
  }
}

static void reach_expr(ReachCtx *rc, const LangExpr *e);
static void reach_block(ReachCtx *rc, const LangBlock *blk);

static void reach_expr(ReachCtx *rc, const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_IDENT:
      reach_name(rc, e->as.ident.name);
      break;
    case LANG_EXPR_PATH: {
      const LangNamePath *p = &e->as.path.path;
      if (p->count == 2u && p->parts != NULL) {
        /* Enum variant paths are not functions; still allow a module-level
         * helper to be resolved if it was rewritten to a path. */
        reach_name(rc, p->parts[0]);
      }
      break;
    }
    case LANG_EXPR_UNARY:
      reach_expr(rc, e->as.unary.operand);
      break;
    case LANG_EXPR_BINARY:
      reach_expr(rc, e->as.binary.lhs);
      reach_expr(rc, e->as.binary.rhs);
      break;
    case LANG_EXPR_ASSIGN:
      reach_expr(rc, e->as.assign.target);
      reach_expr(rc, e->as.assign.value);
      break;
    case LANG_EXPR_CALL:
      reach_expr(rc, e->as.call.callee);
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        reach_expr(rc, e->as.call.args[i]);
      }
      break;
    case LANG_EXPR_INDEX:
      reach_expr(rc, e->as.index.base);
      reach_expr(rc, e->as.index.index);
      break;
    case LANG_EXPR_FIELD:
      reach_expr(rc, e->as.field.base);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        reach_expr(rc, e->as.array.elems[i]);
      }
      break;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        reach_expr(rc, e->as.tuple.elems[i]);
      }
      break;
    case LANG_EXPR_BLOCK:
      reach_block(rc, e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      reach_expr(rc, e->as.cast.operand);
      break;
    case LANG_EXPR_TRY:
      reach_expr(rc, e->as.try_expr.operand);
      break;
    case LANG_EXPR_COALESCE:
      reach_expr(rc, e->as.coalesce.lhs);
      reach_expr(rc, e->as.coalesce.rhs);
      break;
    case LANG_EXPR_SPAWN:
      if (e->as.spawn.call != NULL &&
          e->as.spawn.call->kind == LANG_EXPR_CALL &&
          e->as.spawn.call->as.call.callee != NULL &&
          e->as.spawn.call->as.call.callee->kind == LANG_EXPR_IDENT) {
        reach_name(rc,
                   e->as.spawn.call->as.call.callee->as.ident.name);
      }
      reach_expr(rc, e->as.spawn.delay);
      reach_expr(rc, e->as.spawn.call);
      break;
    case LANG_EXPR_TIMER:
      if (e->as.timer.call != NULL &&
          e->as.timer.call->kind == LANG_EXPR_CALL &&
          e->as.timer.call->as.call.callee != NULL &&
          e->as.timer.call->as.call.callee->kind == LANG_EXPR_IDENT) {
        reach_name(rc,
                   e->as.timer.call->as.call.callee->as.ident.name);
      }
      reach_expr(rc, e->as.timer.call);
      break;
    default:
      break;
  }
}

static void reach_if(ReachCtx *rc, const LangStmt *st) {
  if (st == NULL) {
    return;
  }
  reach_expr(rc, st->as.if_stmt.cond);
  reach_block(rc, st->as.if_stmt.then_block);
  if (st->as.if_stmt.else_if != NULL) {
    reach_if(rc, st->as.if_stmt.else_if);
  }
  reach_block(rc, st->as.if_stmt.else_block);
}

static void reach_block(ReachCtx *rc, const LangBlock *blk) {
  if (blk == NULL) {
    return;
  }
  for (size_t i = 0; i < blk->count; i++) {
    const LangStmt *st = blk->stmts[i];
    if (st == NULL) {
      continue;
    }
    switch (st->kind) {
      case LANG_STMT_LOCAL:
        reach_expr(rc, st->as.local.init);
        break;
      case LANG_STMT_EXPR:
        reach_expr(rc, st->as.expr_stmt.expr);
        break;
      case LANG_STMT_IF:
        reach_if(rc, st);
        break;
      case LANG_STMT_WHILE:
        reach_expr(rc, st->as.while_stmt.cond);
        reach_block(rc, st->as.while_stmt.body);
        break;
      case LANG_STMT_FOR:
        reach_expr(rc, st->as.for_stmt.iter);
        reach_block(rc, st->as.for_stmt.body);
        break;
      case LANG_STMT_LOOP:
        reach_block(rc, st->as.loop_stmt.body);
        break;
      case LANG_STMT_RETURN:
        reach_expr(rc, st->as.return_stmt.value);
        break;
      case LANG_STMT_DEFER:
        reach_block(rc, st->as.defer_stmt.body);
        break;
      case LANG_STMT_UNCHECKED:
        reach_expr(rc, st->as.unchecked_stmt.requires);
        reach_block(rc, st->as.unchecked_stmt.body);
        break;
      case LANG_STMT_SCOPE:
        reach_block(rc, st->as.scope_stmt.body);
        break;
      case LANG_STMT_MATCH:
        reach_expr(rc, st->as.match_stmt.scrutinee);
        for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
          const LangMatchArm *arm = &st->as.match_stmt.arms[a];
          reach_expr(rc, arm->guard);
          reach_block(rc, arm->block);
          reach_expr(rc, arm->expr);
        }
        break;
      default:
        break;
    }
  }
}

static void reach_item_exprs(ReachCtx *rc, const LangItem *it) {
  if (it == NULL) {
    return;
  }
  if (it->kind == LANG_ITEM_FN && it->as.fn.body != NULL) {
    for (size_t c = 0; c < it->as.fn.n_contracts; c++) {
      reach_expr(rc, it->as.fn.contracts[c].expr);
    }
    reach_block(rc, it->as.fn.body);
  } else if (it->kind == LANG_ITEM_IMPL) {
    for (size_t m = 0; m < it->as.methods.n_methods; m++) {
      const LangItem *mi = it->as.methods.methods[m];
      if (mi != NULL && mi->kind == LANG_ITEM_FN && mi->as.fn.body != NULL) {
        for (size_t c = 0; c < mi->as.fn.n_contracts; c++) {
          reach_expr(rc, mi->as.fn.contracts[c].expr);
        }
        reach_block(rc, mi->as.fn.body);
      }
    }
  } else if (it->kind == LANG_ITEM_TEST && it->as.test_decl.body != NULL) {
    reach_block(rc, it->as.test_decl.body);
  } else if (it->kind == LANG_ITEM_CONST ||
             it->kind == LANG_ITEM_GLOBAL) {
    reach_expr(rc, it->as.const_decl.init);
  } else if (it->kind == LANG_ITEM_DROP) {
    reach_block(rc, it->as.drop_decl.body);
  }
}

static unsigned char *compute_reachable_fns(const LangModule *mod,
                                             int test_mode,
                                             size_t test_seed_index) {
  unsigned char *mark =
      (unsigned char *)calloc(mod->n_items == 0 ? 1u : mod->n_items, 1u);
  size_t *queue =
      (size_t *)calloc(mod->n_items == 0 ? 1u : mod->n_items, sizeof(size_t));
  if (mark == NULL || queue == NULL) {
    free(mark);
    free(queue);
    return NULL;
  }
  ReachCtx rc;
  memset(&rc, 0, sizeof(rc));
  rc.mod = mod;
  rc.mark = mark;
  rc.queue = queue;
  rc.qcap = mod->n_items == 0 ? 1u : mod->n_items;
  for (size_t i = 0; i < mod->n_items; i++) {
    const LangItem *it = mod->items[i];
    if (!test_mode && it != NULL && it->kind == LANG_ITEM_FN &&
        it->name != NULL && strcmp(it->name, "main") == 0 &&
        it->as.fn.body != NULL) {
      reach_enqueue(&rc, i);
    }
    if (it != NULL &&
        (it->kind == LANG_ITEM_DROP || it->kind == LANG_ITEM_IMPL ||
         it->kind == LANG_ITEM_GLOBAL || it->kind == LANG_ITEM_CONST)) {
      reach_enqueue(&rc, i);
    }
  }
  if (test_mode && test_seed_index < mod->n_items) {
    reach_enqueue(&rc, test_seed_index);
  }
  while (rc.qhead < rc.qtail) {
    size_t idx = rc.queue[rc.qhead++];
    reach_item_exprs(&rc, mod->items[idx]);
  }
  free(queue);
  return mark;
}

static int add_plain_function_header(Lower *L, const char *name,
                                     uint32_t ret_type, uint32_t *out_index) {
  LangIrModule *m = L->irm;
  if (m->n_funcs == m->cap_funcs) {
    size_t nc = m->cap_funcs == 0 ? 16u : m->cap_funcs * 2u;
    LangIrFunction *grown = (LangIrFunction *)realloc(
        m->funcs, nc * sizeof(LangIrFunction));
    if (grown == NULL) {
      mod_issue(L, "E0000", "out of memory adding function");
      return 1;
    }
    m->funcs = grown;
    m->cap_funcs = nc;
  }
  LangIrFunction *fn = &m->funcs[m->n_funcs];
  memset(fn, 0, sizeof(*fn));
  fn->name = ir_strdup(name);
  if (fn->name == NULL) {
    mod_issue(L, "E0000", "out of memory adding function");
    return 1;
  }
  fn->is_extern = 0;
  fn->ret_type = ret_type;
  *out_index = (uint32_t)m->n_funcs;
  m->n_funcs++;
  return 0;
}

/* Lower a generated `fn main() -> i32` that calls the selected test wrapper
 * with deterministic default arguments and returns 1 when a bool-returning
 * test yields false. */
static int lower_test_main(Lower *L, uint32_t main_fidx, uint32_t test_fidx,
                           LangSpan span) {
  LangIrFunction *main_fn = &L->irm->funcs[main_fidx];
  LangIrFunction *test_fn = &L->irm->funcs[test_fidx];
  FnLower F;
  memset(&F, 0, sizeof(F));
  F.L = L;
  F.fn = main_fn;
  F.fidx = main_fidx;
  for (size_t i = 0; i < test_fn->n_params; i++) {
    if (emit_zero_value(&F, test_fn->param_types[i], span) != 0) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
  }
  uint32_t ret_type = test_fn->ret_type;
  if (ret_type != LIR_T_VOID && ret_type != LIR_T_BOOL) {
    free(F.entries);
    free(F.defers);
    fn_free_drop_entries(&F);
    return 1;
  }
  size_t ci = fn_emit(&F, LIR_CALL, ret_type, span);
  if (ci == SIZE_MAX) {
    free(F.entries);
    free(F.defers);
    fn_free_drop_entries(&F);
    return 1;
  }
  main_fn->instrs[ci].a = test_fidx;
  main_fn->instrs[ci].b = (uint32_t)test_fn->n_params;
  if (ret_type == LIR_T_BOOL) {
    uint32_t fail_label = fn_new_label(&F);
    size_t jz = fn_emit(&F, LIR_JZ, LIR_T_BOOL, span);
    if (jz == SIZE_MAX) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
    main_fn->instrs[jz].a = fail_label;
    size_t z = fn_emit(&F, LIR_PUSH_I32, LIR_T_I32, span);
    if (z == SIZE_MAX) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
    main_fn->instrs[z].i64 = 0;
    if (fn_emit(&F, LIR_RET, LIR_T_I32, span) == SIZE_MAX) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
    size_t lab = fn_emit(&F, LIR_LABEL, LANG_IR_NO_INDEX, span);
    if (lab == SIZE_MAX) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
    main_fn->instrs[lab].a = fail_label;
    size_t o = fn_emit(&F, LIR_PUSH_I32, LIR_T_I32, span);
    if (o == SIZE_MAX) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
    main_fn->instrs[o].i64 = 1;
    if (fn_emit(&F, LIR_RET, LIR_T_I32, span) == SIZE_MAX) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
  } else {
    size_t z = fn_emit(&F, LIR_PUSH_I32, LIR_T_I32, span);
    if (z == SIZE_MAX) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
    main_fn->instrs[z].i64 = 0;
    if (fn_emit(&F, LIR_RET, LIR_T_I32, span) == SIZE_MAX) {
      free(F.entries);
      free(F.defers);
      fn_free_drop_entries(&F);
      return 1;
    }
  }
  free(F.entries);
  free(F.defers);
  fn_free_drop_entries(&F);
  return F.failed ? 1 : 0;
}

static int lower_module_impl(const LangModule *mod, const char *src,
                             size_t src_len, int test_mode,
                             size_t test_seed_index, int library,
                             LangIrModule **out, LangIrIssueList *issues) {
  if (out != NULL) {
    *out = NULL;
  }
  if (issues != NULL) {
    lang_ir_issues_init(issues);
  } else {
    return 1;
  }
  if (mod == NULL) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "no module to lower");
    return 1;
  }
  if (test_mode) {
    if (test_seed_index >= mod->n_items ||
        mod->items[test_seed_index] == NULL ||
        mod->items[test_seed_index]->kind != LANG_ITEM_TEST ||
        mod->items[test_seed_index]->as.test_decl.body == NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "invalid test item index");
      return 1;
    }
  }
  LangIrModule *m = (LangIrModule *)calloc(1, sizeof(LangIrModule));
  if (m == NULL) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "out of memory creating IR module");
    return 1;
  }
  m->cap_types = 16u;
  m->types = (LangIrType *)calloc(m->cap_types, sizeof(LangIrType));
  if (m->types == NULL) {
    free(m);
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "out of memory creating IR type table");
    return 1;
  }
  for (unsigned i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    m->types[i].kind = (LangIrTypeKind)i;
    m->types[i].elem = LANG_IR_NO_INDEX;
    m->types[i].len = 0;
  }
  m->n_types = LANG_IR_PRIM_COUNT;
  Lower L;
  memset(&L, 0, sizeof(L));
  L.mod = mod;
  L.src = src;
  L.src_len = src_len;
  L.irm = m;
  L.issues = issues;

  uint32_t *item_func =
      (uint32_t *)malloc((mod->n_items == 0 ? 1u : mod->n_items) *
                         sizeof(uint32_t));
  if (item_func == NULL) {
    lang_ir_module_free(m);
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "out of memory lowering module");
    return 1;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    item_func[i] = LANG_IR_NO_INDEX;
  }
  int failed = 0;
  uint32_t gen_main_fidx = LANG_IR_NO_INDEX;
  uint32_t test_fidx = LANG_IR_NO_INDEX;
  unsigned char *reach = compute_reachable_fns(mod, test_mode,
                                               test_seed_index);
  if (reach == NULL) {
    lang_ir_module_free(m);
    free(item_func);
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "out of memory computing reachable functions");
    return 1;
  }
  /* Pass 1: headers for reachable functions, externs, globals. */
  for (size_t i = 0; i < mod->n_items && !failed; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL) {
      continue;
    }
    if (it->kind == LANG_ITEM_FN && it->as.fn.body != NULL) {
      if (it->n_generics > 0 || !reach[i]) {
        continue;
      }
      if (test_mode && it->name != NULL && strcmp(it->name, "main") == 0) {
        continue;
      }
      uint32_t fidx = 0;
      if (fn_add_header(&L, it, 0, NULL, &fidx) != 0) {
        failed = 1;
        break;
      }
      item_func[i] = fidx;
    } else if (test_mode && it->kind == LANG_ITEM_TEST &&
               i == test_seed_index) {
      if (it->as.test_decl.n_params > 0) {
        mod_issue(&L, "E0201",
                  "parameterized tests are not supported by native test "
                  "execution");
        failed = 1;
        break;
      }
      if (fn_add_header(&L, it, 0, "__lang_test", &test_fidx) != 0) {
        failed = 1;
        break;
      }
      item_func[i] = test_fidx;
    } else if (it->kind == LANG_ITEM_EXTERN) {
      if (it->name != NULL &&
          (lang_ir_builtin_lookup(it->name) >= 0 ||
           strncmp(it->name, LANG_CTOR_PREFIX, strlen(LANG_CTOR_PREFIX)) ==
               0 ||
           strncmp(it->name, LANG_STR_OP_PREFIX,
                   strlen(LANG_STR_OP_PREFIX)) == 0 ||
           mod_find_item(mod, LANG_ITEM_STRUCT, it->name) != NULL)) {
        continue;
      }
      uint32_t fidx = 0;
      if (fn_add_header(&L, it, 1, NULL, &fidx) != 0) {
        failed = 1;
        break;
      }
      item_func[i] = fidx;
    } else if (it->kind == LANG_ITEM_IMPL) {
      if (it->n_generics > 0) {
        continue; /* generic impl templates are specialized by mono */
      }
      for (size_t j = 0; j < it->as.methods.n_methods; j++) {
        const LangItem *mi = it->as.methods.methods[j];
        if (mi == NULL || mi->kind != LANG_ITEM_FN ||
            mi->as.fn.body == NULL || mi->name == NULL ||
            mi->n_generics > 0) {
          continue;
        }
        char nm[64];
        impl_method_ir_name(i, j, nm, sizeof(nm));
        uint32_t fidx = 0;
        if (fn_add_header(&L, mi, 0, nm, &fidx) != 0) {
          failed = 1;
          break;
        }
      }
      if (failed) {
        break;
      }
    } else if (it->kind == LANG_ITEM_GLOBAL) {
      if (it->name == NULL) {
        mod_issue(&L, "E0200", "global without a name");
        failed = 1;
        break;
      }
      if (m->n_globals == m->cap_globals) {
        size_t nc = m->cap_globals == 0 ? 16u : m->cap_globals * 2u;
        LangIrGlobal *grown = (LangIrGlobal *)realloc(
            m->globals, nc * sizeof(LangIrGlobal));
        if (grown == NULL) {
          mod_issue(&L, "E0000", "out of memory adding global");
          failed = 1;
          break;
        }
        m->globals = grown;
        m->cap_globals = nc;
      }
      uint32_t gt = 0;
      if (it->as.const_decl.type == NULL ||
          lower_type(&L, it->as.const_decl.type, &gt) != 0) {
        failed = 1;
        break;
      }
      if (gt == LIR_T_VOID) {
        mod_issue(&L, "E0200", "global cannot have type void");
        failed = 1;
        break;
      }
      LangIrGlobal *g = &m->globals[m->n_globals];
      g->name = ir_strdup(it->name);
      g->type = gt;
      if (g->name == NULL) {
        mod_issue(&L, "E0000", "out of memory adding global");
        failed = 1;
        break;
      }
      m->n_globals++;
    }
  }
  /* Require main (if we got this far). In test mode a synthetic main is
   * generated below; library modules (multi-module link inputs) omit main. */
  if (!failed && !test_mode && !library) {
    uint32_t main_idx = 0;
    int has_main = 0;
    for (size_t i = 0; i < m->n_funcs; i++) {
      if (!m->funcs[i].is_extern &&
          strcmp(m->funcs[i].name, "main") == 0) {
        main_idx = (uint32_t)i;
        has_main = 1;
        break;
      }
    }
    if (!has_main) {
      mod_issue(&L, "E0100", "missing 'main' function");
      failed = 1;
    } else {
      const LangIrFunction *mf = &m->funcs[main_idx];
      if (mf->n_params != 0) {
        mod_issue(&L, "E0201", "'main' must not take parameters");
        failed = 1;
      } else if (mf->ret_type != LIR_T_VOID &&
                 !lang_ir_type_is_integer(m, mf->ret_type)) {
        mod_issue(&L, "E0200",
                  "'main' must return void or an integer type");
        failed = 1;
      }
    }
  }
  if (!failed && test_mode) {
    if (add_plain_function_header(&L, "main", LIR_T_I32,
                                  &gen_main_fidx) != 0) {
      failed = 1;
    }
  }
  /* Add init function if needed. */
  if (!failed && m->n_globals > 0) {
    if (m->n_funcs == m->cap_funcs) {
      size_t nc = m->cap_funcs == 0 ? 16u : m->cap_funcs * 2u;
      LangIrFunction *grown = (LangIrFunction *)realloc(
          m->funcs, nc * sizeof(LangIrFunction));
      if (grown == NULL) {
        mod_issue(&L, "E0000", "out of memory adding initializer");
        failed = 1;
      } else {
        m->funcs = grown;
        m->cap_funcs = nc;
      }
    }
    if (!failed) {
      LangIrFunction *init = &m->funcs[m->n_funcs];
      memset(init, 0, sizeof(*init));
      init->name = ir_strdup("__lang_init_globals");
      if (init->name == NULL) {
        mod_issue(&L, "E0000", "out of memory adding initializer");
        failed = 1;
      } else {
        init->ret_type = LIR_T_VOID;
        init->is_extern = 0;
        m->init_func = (uint32_t)m->n_funcs;
        m->has_init = 1;
        m->n_funcs++;
      }
    }
  }
  /* Reserve headroom for concurrency runtime externs added lazily while
   * lowering bodies, so LangIrFunction pointers stay stable. */
  if (!failed) {
    size_t need = m->n_funcs + 64u;
    if (m->cap_funcs < need) {
      LangIrFunction *grown =
          (LangIrFunction *)realloc(m->funcs, need * sizeof(LangIrFunction));
      if (grown == NULL) {
        mod_issue(&L, "E0000", "out of memory reserving function table");
        failed = 1;
      } else {
        m->funcs = grown;
        m->cap_funcs = need;
      }
    }
  }
  /* Pass 2: function bodies. */
  for (size_t i = 0; i < mod->n_items && !failed; i++) {
    if (item_func[i] == LANG_IR_NO_INDEX) {
      continue;
    }
    const LangItem *it = mod->items[i];
    if (!(it->kind == LANG_ITEM_FN ||
          (test_mode && it->kind == LANG_ITEM_TEST)) ||
        (m->has_init && item_func[i] == m->init_func)) {
      continue;
    }
    if (lower_one_function(&L, item_func[i], it) != 0) {
      failed = 1;
      break;
    }
  }
  /* Pass 2b: impl methods lowered as hidden functions (From conversions and
   * statically dispatched trait/impl methods). */
  for (size_t i = 0; i < mod->n_items && !failed; i++) {
    const LangItem *it = mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->n_generics > 0) {
      continue;
    }
    for (size_t j = 0; j < it->as.methods.n_methods; j++) {
      const LangItem *mi = it->as.methods.methods[j];
      if (mi == NULL || mi->kind != LANG_ITEM_FN ||
          mi->as.fn.body == NULL || mi->name == NULL ||
          mi->n_generics > 0) {
        continue;
      }
      char nm[64];
      impl_method_ir_name(i, j, nm, sizeof(nm));
      uint32_t fidx = 0;
      if (find_func_index(&L, nm, &fidx)) {
        if (lower_one_function(&L, fidx, mi) != 0) {
          failed = 1;
          break;
        }
      }
    }
  }
  if (!failed && m->has_init) {
    if (lower_init_function(&L, m->init_func) != 0) {
      failed = 1;
    }
  }
  if (!failed && test_mode) {
    if (gen_main_fidx == LANG_IR_NO_INDEX ||
        test_fidx == LANG_IR_NO_INDEX ||
        lower_test_main(&L, gen_main_fidx, test_fidx,
                        mod->items[test_seed_index]->span) != 0) {
      failed = 1;
    }
  }
  free(reach);
  free(item_func);
  if (failed) {
    lang_ir_module_free(m);
    return 1;
  }
  *out = m;
  return 0;
}

int lang_ir_lower_module(const LangModule *mod, const char *src, size_t src_len,
                         LangIrModule **out, LangIrIssueList *issues) {
  return lower_module_impl(mod, src, src_len, 0, 0, 0, out, issues);
}

int lang_ir_lower_library_module(const LangModule *mod, const char *src,
                                 size_t src_len, LangIrModule **out,
                                 LangIrIssueList *issues) {
  return lower_module_impl(mod, src, src_len, 0, 0, 1, out, issues);
}

int lang_ir_lower_test_module(const LangModule *mod, const char *src,
                              size_t src_len, size_t test_item_index,
                              LangIrModule **out, LangIrIssueList *issues) {
  return lower_module_impl(mod, src, src_len, 1, test_item_index, 0, out,
                           issues);
}
