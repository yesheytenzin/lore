#include "check/ownership.h"

#include "frontend/frontend.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Result / diagnostics                                               */
/* ------------------------------------------------------------------ */

void lang_own_result_init(LangOwnResult *r) {
  if (r == NULL) {
    return;
  }
  r->count = 0;
  for (size_t i = 0; i < (size_t)LANG_OWN_MAX_DIAGS; i++) {
    lang_diag_init(&r->diags[i]);
  }
}

static void own_fix_span(LangSpan *sp) {
  if (sp->line == 0) {
    sp->line = 1;
    sp->column = 1;
    if (sp->end_line == 0) {
      sp->end_line = 1;
    }
    if (sp->end_column == 0) {
      sp->end_column = sp->line;
    }
  }
}

static void own_add_diag(LangOwnResult *res, const char *path,
                         const char *code, LangSpan span, const char *fmt,
                         ...) {
  if (res == NULL) {
    return;
  }
  own_fix_span(&span);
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
  for (size_t i = 0; i < res->count; i++) {
    const LangDiag *d = &res->diags[i];
    if (d->has_error && strcmp(d->code, code) == 0 &&
        d->span.offset == span.offset && d->span.line == span.line &&
        d->span.column == span.column && strcmp(d->message, buf) == 0) {
      return;
    }
  }
  if (res->count >= (size_t)LANG_OWN_MAX_DIAGS) {
    return;
  }
  LangDiag *slot = &res->diags[res->count];
  lang_diag_init(slot);
  if (lang_diag_set(slot, code, path != NULL ? path : "<input>", span, "%s",
                    buf)) {
    res->count++;
  }
}

static void json_string(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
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
      case '\b':
        fputs("\\b", out);
        break;
      case '\f':
        fputs("\\f", out);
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

void lang_own_render_json(FILE *out, const LangOwnResult *r) {
  if (out == NULL) {
    return;
  }
  fputs("{\"schema_version\":1,\"diagnostics\":[", out);
  int first = 1;
  if (r != NULL) {
    for (size_t i = 0; i < r->count; i++) {
      const LangDiag *d = &r->diags[i];
      if (!d->has_error) {
        continue;
      }
      if (!first) {
        fputc(',', out);
      }
      first = 0;
      fputs("{\"code\":", out);
      json_string(out, d->code);
      fputs(",\"message\":", out);
      json_string(out, d->message);
      fputs(",\"file\":", out);
      json_string(out, d->file);
      fprintf(out,
              ",\"line\":%lu,\"column\":%lu,\"end_line\":%lu,"
              "\"end_column\":%lu,\"severity\":\"error\"}",
              (unsigned long)d->span.line, (unsigned long)d->span.column,
              (unsigned long)d->span.end_line,
              (unsigned long)d->span.end_column);
    }
  }
  fputs("]}\n", out);
}

void lang_own_render_human(FILE *out, const LangOwnResult *r, const char *src,
                           size_t src_len) {
  if (out == NULL || r == NULL) {
    return;
  }
  for (size_t i = 0; i < r->count; i++) {
    const LangDiag *d = &r->diags[i];
    if (!d->has_error) {
      continue;
    }
    lang_diag_render_human(out, d, src, src_len);
  }
}

/* ------------------------------------------------------------------ */
/* Analysis data structures                                           */
/* ------------------------------------------------------------------ */

#define LANG_OWN_MAX_TEMP 64u
#define LANG_OWN_MAX_LOOP_ITERS 6
#define OWN_MAX_FIELD_DEPTH 8u
#define OWN_MAX_FIELD_NODES 64u
#define OWN_PATH_ARRAY_FLAG 0x80000000u
#define OWN_PATH_IS_ARRAY(seg) (((seg) & OWN_PATH_ARRAY_FLAG) != 0u)
#define OWN_PATH_ARRAY_INDEX(seg) ((seg) & ~OWN_PATH_ARRAY_FLAG)

typedef enum OriginKind {
  ORIGIN_NONE = 0,
  ORIGIN_LOCAL,
  ORIGIN_PARAM,
  ORIGIN_GLOBAL,
  ORIGIN_EXTERNAL,
  ORIGIN_UNKNOWN
} OriginKind;

typedef struct DirectiveName {
  char name[128];
} DirectiveName;

typedef struct TypeDeclInfo {
  const char *name;
  LangItem *item;
  int marked_linear;
  int marked_copy;
  int linear;
  int copy;
} TypeDeclInfo;

typedef struct FnInfo {
  const char *name;
  const LangParam *params;
  size_t n_params;
  const LangType *ret;
} FnInfo;

typedef struct UseBind {
  const char *name;
  uint32_t decl_offset;
  uint32_t last_use;
} UseBind;

typedef struct UseEntry {
  uint32_t decl_offset;
  uint32_t last_use;
} UseEntry;

typedef struct UsePass {
  UseBind *binds;
  size_t n_binds;
  size_t cap_binds;
  UseEntry *entries;
  size_t n_entries;
  size_t cap_entries;
  uint32_t use_override;
  int has_override;
} UsePass;

typedef struct VarInfo {
  int id;
  const char *name;
  LangSpan span;
  LangType *type;
  int is_linear;
  int is_copy;
  int is_view;
  int view_mut;
  int is_mut_binding;
  int is_param;
  int is_drop_self; /* synthetic exclusive-borrow receiver of a drop body */
  int is_pattern_binding; /* immutable arm payload binding */
  int scope_depth;
  int active;
  uint32_t decl_offset;
  uint32_t last_use_offset;
} VarInfo;

typedef struct VState {
  unsigned char init_may;
  unsigned char init_must;
  unsigned char moved_may;
  unsigned char moved_must;
  unsigned char has_origin;
  int origin_id;
  int origin_kind;
  int origin_depth;
  uint32_t creation_off;
  /* Per-field moved state for partial moves of struct/tuple fields.
   * Bit indices are deterministic DFS pre-order field positions. */
  uint64_t moved_fields_may;
  uint64_t moved_fields_must;
  /* A runtime-indexed array element move makes the specific moved element
   * unknown statically; conservatively mark the aggregate until it is
   * reassigned as a whole. */
  unsigned char moved_dynamic_may;
  unsigned char moved_dynamic_must;
} VState;

typedef struct State {
  VState *v;
  size_t count;
} State;

typedef struct ScopeBind {
  const char *name;
  VarInfo *var;
} ScopeBind;

typedef struct DeferEntry {
  LangBlock *body;
  int scope_depth;
  int is_errdefer;
  LangSpan span;
} DeferEntry;

typedef struct LoopCtx {
  int target_depth;
  State *breaks;
  size_t n_breaks;
  size_t cap_breaks;
  State *conts;
  size_t n_conts;
  size_t cap_conts;
} LoopCtx;

typedef struct TempLoan {
  int origin_id;
  int is_mut;
  uint32_t last_use_off;
  const char *origin_name;
} TempLoan;

typedef struct Analysis {
  LangOwnResult *res;
  const char *path;
  const LangModule *mod;
  const char *src;
  size_t src_len;

  DirectiveName *linear_names;
  size_t n_linear_names;
  size_t cap_linear_names;
  DirectiveName *copy_names;
  size_t n_copy_names;
  size_t cap_copy_names;

  TypeDeclInfo *types;
  size_t n_types;
  size_t cap_types;
  FnInfo *fns;
  size_t n_fns;
  size_t cap_fns;

  UsePass use;

  VarInfo **vars;
  size_t n_vars;
  size_t cap_vars;

  ScopeBind *binds;
  size_t n_binds;
  size_t cap_binds;

  int depth;
  DeferEntry *defers;
  size_t n_defers;
  size_t cap_defers;
  LoopCtx *loops;
  size_t n_loops;
  size_t cap_loops;

  TempLoan temps[LANG_OWN_MAX_TEMP];
  size_t n_temps;
  uint32_t cur_stmt_end;
  int executing_defer;
  int mark_drop_self;
  int recursion_depth;
} Analysis;

typedef struct ExprInfo {
  int is_view;
  int view_mut;
  int origin_id;
  int origin_kind;
  int origin_depth;
} ExprInfo;

static void *own_realloc_array(void *ptr, size_t *cap, size_t need,
                               size_t elem_size) {
  if (need <= *cap) {
    return ptr;
  }
  size_t nc = *cap == 0 ? 8u : *cap;
  while (nc < need) {
    if (nc > SIZE_MAX / 2u) {
      return NULL;
    }
    nc *= 2u;
  }
  if (elem_size != 0 && nc > SIZE_MAX / elem_size) {
    return NULL;
  }
  void *grown = realloc(ptr, nc * elem_size);
  if (grown == NULL) {
    return NULL;
  }
  *cap = nc;
  return grown;
}

static void analysis_init(Analysis *a, LangOwnResult *res, const char *path,
                          const char *src, size_t len) {
  memset(a, 0, sizeof(*a));
  a->res = res;
  a->path = path != NULL ? path : "<input>";
  a->src = src;
  a->src_len = len;
}

static void analysis_free(Analysis *a) {
  free(a->linear_names);
  free(a->copy_names);
  free(a->types);
  free(a->fns);
  free(a->use.binds);
  free(a->use.entries);
  for (size_t i = 0; i < a->n_vars; i++) {
    free(a->vars[i]);
  }
  free(a->vars);
  free(a->binds);
  free(a->defers);
  for (size_t i = 0; i < a->n_loops; i++) {
    for (size_t j = 0; j < a->loops[i].n_breaks; j++) {
      free(a->loops[i].breaks[j].v);
    }
    free(a->loops[i].breaks);
    for (size_t j = 0; j < a->loops[i].n_conts; j++) {
      free(a->loops[i].conts[j].v);
    }
    free(a->loops[i].conts);
  }
  free(a->loops);
}

/* ------------------------------------------------------------------ */
/* Comment directives (`// @linear Name`, `// @copy Name`)            */
/* Native AST flags are preferred; directives remain a fallback.      */
/* ------------------------------------------------------------------ */

static int name_in_list(const DirectiveName *list, size_t n,
                        const char *name) {
  if (name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < n; i++) {
    if (strcmp(list[i].name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static void add_directive_name(DirectiveName **list, size_t *n, size_t *cap,
                               const char *start, size_t len) {
  if (len == 0 || len >= sizeof((*list)->name)) {
    return;
  }
  DirectiveName *grown = (DirectiveName *)own_realloc_array(
      *list, cap, *n + 1u, sizeof(DirectiveName));
  if (grown == NULL) {
    return;
  }
  *list = grown;
  memset(&grown[*n], 0, sizeof(DirectiveName));
  memcpy(grown[*n].name, start, len);
  grown[*n].name[len] = '\0';
  (*n)++;
}

static int is_ident_start_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_ident_cont_char(unsigned char c) {
  return is_ident_start_char(c) || (c >= '0' && c <= '9');
}

static void scan_directives(Analysis *a) {
  if (a->src == NULL || a->src_len == 0) {
    return;
  }
  size_t i = 0;
  while (i < a->src_len) {
    size_t line_start = i;
    while (i < a->src_len && a->src[i] != '\n' && a->src[i] != '\r') {
      i++;
    }
    size_t line_end = i;
    if (i < a->src_len) {
      if (a->src[i] == '\r' && i + 1u < a->src_len &&
          a->src[i + 1u] == '\n') {
        i += 2u;
      } else {
        i++;
      }
    }
    size_t p = line_start;
    while (p < line_end && (a->src[p] == ' ' || a->src[p] == '\t')) {
      p++;
    }
    if (p + 1u >= line_end || a->src[p] != '/' || a->src[p + 1u] != '/') {
      continue;
    }
    p += 2u;
    while (p < line_end && (a->src[p] == ' ' || a->src[p] == '\t')) {
      p++;
    }
    if (p >= line_end || a->src[p] != '@') {
      continue;
    }
    p++;
    int kind = 0; /* 1 linear, 2 copy */
    if (line_end - p >= 6u && memcmp(a->src + p, "linear", 6u) == 0) {
      kind = 1;
      p += 6u;
    } else if (line_end - p >= 4u && memcmp(a->src + p, "copy", 4u) == 0) {
      kind = 2;
      p += 4u;
    } else {
      continue;
    }
    if (p >= line_end || (a->src[p] != ' ' && a->src[p] != '\t')) {
      continue;
    }
    while (p < line_end && (a->src[p] == ' ' || a->src[p] == '\t')) {
      p++;
    }
    size_t ns = p;
    while (p < line_end && is_ident_cont_char((unsigned char)a->src[p])) {
      p++;
    }
    if (p == ns) {
      continue;
    }
    if (kind == 1) {
      add_directive_name(&a->linear_names, &a->n_linear_names,
                         &a->cap_linear_names, a->src + ns, p - ns);
    } else {
      add_directive_name(&a->copy_names, &a->n_copy_names,
                         &a->cap_copy_names, a->src + ns, p - ns);
    }
  }
}

/* ------------------------------------------------------------------ */
/* Type classification (Copy / linear)                                */
/* ------------------------------------------------------------------ */

static const char *type_named_name(const LangType *t) {
  if (t == NULL || t->kind != LANG_TYPE_NAMED || t->path.count == 0 ||
      t->path.parts == NULL) {
    return NULL;
  }
  return t->path.parts[t->path.count - 1u];
}

static int type_is_box_named(const LangType *t) {
  const char *nm = type_named_name(t);
  return nm != NULL && strcmp(nm, "Box") == 0;
}

static int type_is_guard(const LangType *t) {
  const char *nm = type_named_name(t);
  return nm != NULL &&
         (strcmp(nm, "MutexGuard") == 0 ||
          strcmp(nm, "RwLockGuard") == 0);
}

static int type_is_linear_raw(const Analysis *a, const LangType *t) {
  if (t == NULL) {
    return 0;
  }
  if (t->is_view) {
    return 0;
  }
  if (type_is_guard(t)) {
    return 1;
  }
  if (t->is_linear) {
    return 1;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (lang_tuple_type_elements(t, &elems, &nelems)) {
      for (size_t i = 0; i < nelems; i++) {
        if (type_is_linear_raw(a, elems[i])) {
          return 1;
        }
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return type_is_linear_raw(a, t->elem);
  }
  if (t->kind == LANG_TYPE_NAMED) {
    const char *nm = type_named_name(t);
    if (nm == NULL) {
      return 0;
    }
    if (name_in_list(a->linear_names, a->n_linear_names, nm)) {
      return 1;
    }
    for (size_t i = 0; i < a->n_types; i++) {
      if (a->types[i].name != NULL && strcmp(a->types[i].name, nm) == 0) {
        return a->types[i].linear;
      }
    }
  }
  return 0;
}

static int type_is_copy_raw(const Analysis *a, const LangType *t) {
  if (t == NULL) {
    return 1;
  }
  if (t->is_view) {
    return 0;
  }
  if (t->is_ptr) {
    /* Raw pointers are plain copyable nullable handles. */
    return 1;
  }
  if (t->kind == LANG_TYPE_NAMED && t->n_generic_args == 1 &&
      type_named_name(t) != NULL && strcmp(type_named_name(t), "ptr") == 0) {
    return 1;
  }
  if (t->is_linear || type_is_guard(t)) {
    return 0;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (!lang_tuple_type_elements(t, &elems, &nelems)) {
      return 0;
    }
    for (size_t i = 0; i < nelems; i++) {
      if (!type_is_copy_raw(a, elems[i])) {
        return 0;
      }
    }
    return 1;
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
    case LANG_TYPE_FN:
      return 1;
    case LANG_TYPE_STR:
      return 0;
    case LANG_TYPE_ARRAY:
      return type_is_copy_raw(a, t->elem);
    case LANG_TYPE_NAMED: {
      const char *nm = type_named_name(t);
      if (nm == NULL) {
        return 0;
      }
      if (name_in_list(a->linear_names, a->n_linear_names, nm)) {
        return 0;
      }
      for (size_t i = 0; i < a->n_types; i++) {
        if (a->types[i].name != NULL && strcmp(a->types[i].name, nm) == 0) {
          if (a->types[i].linear) {
            return 0;
          }
          return a->types[i].copy;
        }
      }
      return name_in_list(a->copy_names, a->n_copy_names, nm) ? 1 : 0;
    }
    case LANG_TYPE_ERROR:
    default:
      return 0;
  }
}

static int type_is_linear(const Analysis *a, const LangType *t) {
  if (t == NULL || t->is_view) {
    return 0;
  }
  if (type_is_linear_raw(a, t)) {
    return 1;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (lang_tuple_type_elements(t, &elems, &nelems)) {
      for (size_t i = 0; i < nelems; i++) {
        if (type_is_linear(a, elems[i])) {
          return 1;
        }
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return type_is_linear(a, t->elem);
  }
  return 0;
}

static int type_is_copy(const Analysis *a, const LangType *t) {
  if (type_is_linear(a, t)) {
    return 0;
  }
  return type_is_copy_raw(a, t);
}

static int own_type_equal(const LangType *a, const LangType *b) {
  if (a == b) {
    return 1;
  }
  if (a == NULL || b == NULL || a->kind != b->kind) {
    return 0;
  }
  if (a->kind == LANG_TYPE_ARRAY) {
    return a->array_len == b->array_len &&
           own_type_equal(a->elem, b->elem);
  }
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
      if (!own_type_equal(ae[i], be[i])) {
        return 0;
      }
    }
    return 1;
  }
  if (a->kind != LANG_TYPE_NAMED) {
    return 1;
  }
  if (a->n_generic_args != b->n_generic_args) {
    return 0;
  }
  const char *an = a->path.count > 0 ? a->path.parts[a->path.count - 1u]
                                     : NULL;
  const char *bn = b->path.count > 0 ? b->path.parts[b->path.count - 1u]
                                     : NULL;
  if (an == NULL || bn == NULL || strcmp(an, bn) != 0) {
    return 0;
  }
  for (size_t i = 0; i < a->n_generic_args; i++) {
    if (!own_type_equal(a->generic_args[i], b->generic_args[i])) {
      return 0;
    }
  }
  return 1;
}

static int own_type_has_drop(const Analysis *a, const LangType *t) {
  if (a == NULL || a->mod == NULL || t == NULL) {
    return 0;
  }
  for (size_t i = 0; i < a->mod->n_items; i++) {
    const LangItem *it = a->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_DROP ||
        it->as.drop_decl.type == NULL) {
      continue;
    }
    if (own_type_equal(it->as.drop_decl.type, t)) {
      return 1;
    }
  }
  return 0;
}

static int own_type_needs_drop(const Analysis *a, const LangType *t,
                               unsigned depth);

static int own_item_needs_drop(const Analysis *a, const LangItem *it,
                               unsigned depth) {
  if (a == NULL || it == NULL || depth > 64u) {
    return 0;
  }
  if (it->kind == LANG_ITEM_TYPE) {
    return own_type_needs_drop(a, it->as.type_decl.type, depth + 1u);
  }
  if (it->kind == LANG_ITEM_STRUCT) {
    for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
      if (own_type_needs_drop(a, it->as.struct_decl.fields[f].type,
                              depth + 1u)) {
        return 1;
      }
    }
  } else if (it->kind == LANG_ITEM_ENUM) {
    for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
      const LangVariant *var = &it->as.enum_decl.variants[v];
      for (size_t p = 0; p < var->n_payload; p++) {
        if (own_type_needs_drop(a, var->payload[p], depth + 1u)) {
          return 1;
        }
      }
    }
  }
  return 0;
}

static int own_type_needs_drop(const Analysis *a, const LangType *t,
                               unsigned depth) {
  if (a == NULL || a->mod == NULL || t == NULL || depth > 64u) {
    return 0;
  }
  if (own_type_has_drop(a, t)) {
    return 1;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t nelems = 0;
    if (lang_tuple_type_elements(t, &elems, &nelems)) {
      for (size_t i = 0; i < nelems; i++) {
        if (own_type_needs_drop(a, elems[i], depth + 1u)) {
          return 1;
        }
      }
    }
    return 0;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    return own_type_needs_drop(a, t->elem, depth + 1u);
  }
  if (t->kind != LANG_TYPE_NAMED) {
    return 0;
  }
  const char *name = type_named_name(t);
  if (name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < a->mod->n_items; i++) {
    const LangItem *it = a->mod->items[i];
    if (it == NULL || it->name == NULL || strcmp(it->name, name) != 0) {
      continue;
    }
    if (it->kind == LANG_ITEM_STRUCT || it->kind == LANG_ITEM_ENUM ||
        it->kind == LANG_ITEM_TYPE) {
      return own_item_needs_drop(a, it, depth + 1u);
    }
  }
  return 0;
}

static void build_type_table(Analysis *a) {
  if (a->mod == NULL) {
    return;
  }
  for (size_t i = 0; i < a->mod->n_items; i++) {
    LangItem *it = a->mod->items[i];
    if (it->kind != LANG_ITEM_STRUCT && it->kind != LANG_ITEM_ENUM &&
        it->kind != LANG_ITEM_TYPE) {
      continue;
    }
    if (it->name == NULL) {
      continue;
    }
    TypeDeclInfo *grown = (TypeDeclInfo *)own_realloc_array(
        a->types, &a->cap_types, a->n_types + 1u, sizeof(TypeDeclInfo));
    if (grown == NULL) {
      return;
    }
    a->types = grown;
    TypeDeclInfo *ti = &a->types[a->n_types++];
    memset(ti, 0, sizeof(*ti));
    ti->name = it->name;
    ti->item = it;
    if (it->is_linear ||
        name_in_list(a->linear_names, a->n_linear_names, it->name)) {
      ti->marked_linear = 1;
    }
    if (it->is_copy ||
        name_in_list(a->copy_names, a->n_copy_names, it->name)) {
      ti->marked_copy = 1;
    }
  }
  /* Fixed point for linear propagation through fields/payloads/aliases. */
  for (size_t iter = 0; iter <= a->n_types; iter++) {
    int changed = 0;
    for (size_t i = 0; i < a->n_types; i++) {
      TypeDeclInfo *ti = &a->types[i];
      if (ti->linear) {
        continue;
      }
      int lin = ti->marked_linear;
      LangItem *it = ti->item;
      if (it->kind == LANG_ITEM_STRUCT) {
        for (size_t f = 0; f < it->as.struct_decl.n_fields && !lin; f++) {
          if (type_is_linear_raw(a, it->as.struct_decl.fields[f].type)) {
            lin = 1;
          }
        }
      } else if (it->kind == LANG_ITEM_ENUM) {
        for (size_t v = 0; v < it->as.enum_decl.n_variants && !lin; v++) {
          LangVariant *var = &it->as.enum_decl.variants[v];
          for (size_t p = 0; p < var->n_payload && !lin; p++) {
            if (type_is_linear_raw(a, var->payload[p])) {
              lin = 1;
            }
          }
        }
      } else if (it->kind == LANG_ITEM_TYPE) {
        if (type_is_linear_raw(a, it->as.type_decl.type)) {
          lin = 1;
        }
      }
      if (lin) {
        ti->linear = 1;
        changed = 1;
      }
    }
    if (!changed) {
      break;
    }
  }
  /* Fixed point for opt-in Copy aggregates and aliases. */
  for (size_t iter = 0; iter <= a->n_types; iter++) {
    int changed = 0;
    for (size_t i = 0; i < a->n_types; i++) {
      TypeDeclInfo *ti = &a->types[i];
      if (ti->linear || ti->copy) {
        continue;
      }
      LangItem *it = ti->item;
      int cp = 0;
      if (it->kind == LANG_ITEM_TYPE) {
        cp = type_is_copy_raw(a, it->as.type_decl.type);
        if (!cp && ti->marked_copy) {
          cp = 1;
        }
      } else if (ti->marked_copy) {
        cp = 1;
        if (it->kind == LANG_ITEM_STRUCT) {
          for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
            if (!type_is_copy_raw(a, it->as.struct_decl.fields[f].type)) {
              cp = 0;
              break;
            }
          }
        } else if (it->kind == LANG_ITEM_ENUM) {
          for (size_t v = 0; v < it->as.enum_decl.n_variants && cp; v++) {
            LangVariant *var = &it->as.enum_decl.variants[v];
            for (size_t p = 0; p < var->n_payload; p++) {
              if (!type_is_copy_raw(a, var->payload[p])) {
                cp = 0;
                break;
              }
            }
          }
        }
      }
      if (cp && own_item_needs_drop(a, it, 0u)) {
        cp = 0;
      }
      if (cp) {
        ti->copy = 1;
        changed = 1;
      }
    }
    if (!changed) {
      break;
    }
  }
}

static void add_fn_info(Analysis *a, const char *name, const LangParam *params,
                        size_t n_params, const LangType *ret) {
  if (name == NULL) {
    return;
  }
  FnInfo *grown = (FnInfo *)own_realloc_array(a->fns, &a->cap_fns,
                                              a->n_fns + 1u, sizeof(FnInfo));
  if (grown == NULL) {
    return;
  }
  a->fns = grown;
  FnInfo *fi = &a->fns[a->n_fns++];
  fi->name = name;
  fi->params = params;
  fi->n_params = n_params;
  fi->ret = ret;
}

static void add_method_fns(Analysis *a, LangItem *it) {
  if (it->kind != LANG_ITEM_IMPL && it->kind != LANG_ITEM_TRAIT) {
    return;
  }
  for (size_t i = 0; i < it->as.methods.n_methods; i++) {
    LangItem *m = it->as.methods.methods[i];
    if (m != NULL && m->kind == LANG_ITEM_FN) {
      add_fn_info(a, m->name, m->as.fn.params, m->as.fn.n_params,
                  m->as.fn.return_type);
    }
  }
}

static void build_fn_table(Analysis *a) {
  if (a->mod == NULL) {
    return;
  }
  for (size_t i = 0; i < a->mod->n_items; i++) {
    LangItem *it = a->mod->items[i];
    if (it->kind == LANG_ITEM_FN) {
      add_fn_info(a, it->name, it->as.fn.params, it->as.fn.n_params,
                  it->as.fn.return_type);
    } else if (it->kind == LANG_ITEM_EXTERN) {
      add_fn_info(a, it->name, it->as.extern_decl.params,
                  it->as.extern_decl.n_params, it->as.extern_decl.return_type);
    } else if (it->kind == LANG_ITEM_IMPL || it->kind == LANG_ITEM_TRAIT) {
      add_method_fns(a, it);
    }
  }
}

static const FnInfo *find_fn_info(const Analysis *a, const char *name) {
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = a->n_fns; i > 0; i--) {
    if (a->fns[i - 1u].name != NULL && strcmp(a->fns[i - 1u].name, name) == 0) {
      return &a->fns[i - 1u];
    }
  }
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Prepass: last syntactic use per declaration                        */
/* ------------------------------------------------------------------ */

static void use_pass_reset(UsePass *u) {
  u->n_binds = 0;
  u->n_entries = 0;
  u->use_override = 0;
  u->has_override = 0;
}

static void use_push(UsePass *u, const char *name, uint32_t decl_offset) {
  UseBind *grown = (UseBind *)own_realloc_array(
      u->binds, &u->cap_binds, u->n_binds + 1u, sizeof(UseBind));
  if (grown == NULL) {
    return;
  }
  u->binds = grown;
  u->binds[u->n_binds].name = name;
  u->binds[u->n_binds].decl_offset = decl_offset;
  u->binds[u->n_binds].last_use = 0;
  u->n_binds++;
}

static void use_pop_to(UsePass *u, size_t mark) {
  while (u->n_binds > mark) {
    u->n_binds--;
    UseBind *b = &u->binds[u->n_binds];
    if (b->last_use != 0 && b->last_use > b->decl_offset) {
      UseEntry *grown = (UseEntry *)own_realloc_array(
          u->entries, &u->cap_entries, u->n_entries + 1u, sizeof(UseEntry));
      if (grown != NULL) {
        u->entries = grown;
        u->entries[u->n_entries].decl_offset = b->decl_offset;
        u->entries[u->n_entries].last_use = b->last_use;
        u->n_entries++;
      }
    }
  }
}

static void use_mark(UsePass *u, const char *name, uint32_t off) {
  if (name == NULL) {
    return;
  }
  uint32_t use_off = u->has_override ? u->use_override : off;
  for (size_t i = u->n_binds; i > 0; i--) {
    UseBind *b = &u->binds[i - 1u];
    if (b->name != NULL && strcmp(b->name, name) == 0) {
      if (use_off > b->last_use) {
        b->last_use = use_off;
      }
      return;
    }
  }
}

static uint32_t use_last_offset(const UsePass *u, uint32_t decl_offset) {
  for (size_t i = 0; i < u->n_entries; i++) {
    if (u->entries[i].decl_offset == decl_offset) {
      return u->entries[i].last_use;
    }
  }
  return 0;
}

static void pre_expr(UsePass *u, const LangExpr *e);
static void pre_block(UsePass *u, const LangBlock *blk);
static void pre_stmt(UsePass *u, const LangStmt *st);

static void pre_target(UsePass *u, const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_IDENT:
      return;
    case LANG_EXPR_FIELD:
      pre_expr(u, e->as.field.base);
      return;
    case LANG_EXPR_INDEX:
      pre_expr(u, e->as.index.base);
      pre_expr(u, e->as.index.index);
      return;
    case LANG_EXPR_UNARY:
      if (e->as.unary.op == LANG_UN_DEREF) {
        pre_expr(u, e->as.unary.operand);
      } else {
        pre_expr(u, e);
      }
      return;
    default:
      pre_expr(u, e);
      return;
  }
}

static void pre_expr(UsePass *u, const LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
      return;
    case LANG_EXPR_IDENT:
      use_mark(u, e->as.ident.name, e->span.offset);
      return;
    case LANG_EXPR_PATH:
      return;
    case LANG_EXPR_UNARY:
      pre_expr(u, e->as.unary.operand);
      return;
    case LANG_EXPR_BINARY:
      pre_expr(u, e->as.binary.lhs);
      pre_expr(u, e->as.binary.rhs);
      return;
    case LANG_EXPR_ASSIGN:
      pre_target(u, e->as.assign.target);
      pre_expr(u, e->as.assign.value);
      return;
    case LANG_EXPR_CALL:
      pre_expr(u, e->as.call.callee);
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        pre_expr(u, e->as.call.args[i]);
      }
      return;
    case LANG_EXPR_INDEX:
      pre_expr(u, e->as.index.base);
      pre_expr(u, e->as.index.index);
      return;
    case LANG_EXPR_FIELD:
      pre_expr(u, e->as.field.base);
      return;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        pre_expr(u, e->as.array.elems[i]);
      }
      return;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        pre_expr(u, e->as.tuple.elems[i]);
      }
      return;
    case LANG_EXPR_BLOCK:
      pre_block(u, e->as.block.block);
      return;
    case LANG_EXPR_CAST:
      pre_expr(u, e->as.cast.operand);
      return;
    case LANG_EXPR_TRY:
      pre_expr(u, e->as.try_expr.operand);
      return;
    case LANG_EXPR_COALESCE:
      pre_expr(u, e->as.coalesce.lhs);
      pre_expr(u, e->as.coalesce.rhs);
      return;
    case LANG_EXPR_SPAWN:
      pre_expr(u, e->as.spawn.delay);
      pre_expr(u, e->as.spawn.call);
      return;
    case LANG_EXPR_TIMER:
      pre_expr(u, e->as.timer.call);
      return;
  }
}

static void pre_block(UsePass *u, const LangBlock *blk) {
  if (blk == NULL) {
    return;
  }
  size_t mark = u->n_binds;
  for (size_t i = 0; i < blk->count; i++) {
    pre_stmt(u, blk->stmts[i]);
  }
  use_pop_to(u, mark);
}

/* Register every binding introduced anywhere in a (possibly nested) pattern. */
static void use_push_pattern(UsePass *u, const LangPattern *pat) {
  if (pat == NULL) {
    return;
  }
  if (pat->kind == LANG_PAT_IDENT) {
    use_push(u, pat->name, pat->span.offset);
    return;
  }
  for (size_t i = 0; i < pat->n_subpatterns; i++) {
    use_push_pattern(u, &pat->subpatterns[i]);
  }
}

static void pre_stmt(UsePass *u, const LangStmt *st) {
  if (st == NULL) {
    return;
  }
  switch (st->kind) {
    case LANG_STMT_LOCAL:
      pre_expr(u, st->as.local.init);
      use_push(u, st->as.local.name, st->as.local.name_span.offset);
      return;
    case LANG_STMT_EXPR:
      pre_expr(u, st->as.expr_stmt.expr);
      return;
    case LANG_STMT_IF: {
      pre_expr(u, st->as.if_stmt.cond);
      pre_block(u, st->as.if_stmt.then_block);
      if (st->as.if_stmt.else_if != NULL) {
        pre_stmt(u, st->as.if_stmt.else_if);
      }
      pre_block(u, st->as.if_stmt.else_block);
      return;
    }
    case LANG_STMT_WHILE:
      pre_expr(u, st->as.while_stmt.cond);
      pre_block(u, st->as.while_stmt.body);
      return;
    case LANG_STMT_LOOP:
      pre_block(u, st->as.loop_stmt.body);
      return;
    case LANG_STMT_FOR: {
      pre_expr(u, st->as.for_stmt.iter);
      size_t mark = u->n_binds;
      use_push(u, st->as.for_stmt.var, st->as.for_stmt.var_span.offset);
      pre_block(u, st->as.for_stmt.body);
      use_pop_to(u, mark);
      return;
    }
    case LANG_STMT_RETURN:
      pre_expr(u, st->as.return_stmt.value);
      return;
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE:
      return;
    case LANG_STMT_DEFER: {
      int saved_has = u->has_override;
      uint32_t saved_off = u->use_override;
      u->has_override = 1;
      u->use_override = 0xFFFFFFF0u;
      pre_block(u, st->as.defer_stmt.body);
      u->has_override = saved_has;
      u->use_override = saved_off;
      return;
    }
    case LANG_STMT_UNCHECKED:
      pre_expr(u, st->as.unchecked_stmt.requires);
      pre_block(u, st->as.unchecked_stmt.body);
      return;
    case LANG_STMT_SCOPE:
      pre_block(u, st->as.scope_stmt.body);
      return;
    case LANG_STMT_MATCH: {
      pre_expr(u, st->as.match_stmt.scrutinee);
      for (size_t i = 0; i < st->as.match_stmt.n_arms; i++) {
        const LangMatchArm *arm = &st->as.match_stmt.arms[i];
        size_t mark = u->n_binds;
        use_push_pattern(u, &arm->pattern);
        pre_expr(u, arm->guard);
        if (arm->block != NULL) {
          pre_block(u, arm->block);
        }
        pre_expr(u, arm->expr);
        use_pop_to(u, mark);
      }
      return;
    }
  }
}

static void prepass_function(Analysis *a, const LangParam *params,
                             size_t n_params, const LangBlock *body) {
  UsePass *u = &a->use;
  use_pass_reset(u);
  for (size_t i = 0; i < n_params; i++) {
    use_push(u, params[i].name, params[i].span.offset);
  }
  pre_block(u, body);
  /* Force entries for params into the table even if unused. */
  use_pop_to(u, 0);
  /* Rebuild param entries with last_use=0 is harmless: main treats 0 as no
   * future use.  Drop the name/value pairs only; entries table persists. */
}

/* ------------------------------------------------------------------ */
/* State helpers                                                      */
/* ------------------------------------------------------------------ */

static void state_init(State *s) {
  s->v = NULL;
  s->count = 0;
}

static void state_free(State *s) {
  free(s->v);
  s->v = NULL;
  s->count = 0;
}

static int state_ensure(State *s, size_t n) {
  if (n <= s->count) {
    return 1;
  }
  VState *nv = (VState *)realloc(s->v, n * sizeof(VState));
  if (nv == NULL) {
    return 0;
  }
  memset(nv + s->count, 0, (n - s->count) * sizeof(VState));
  for (size_t i = s->count; i < n; i++) {
    nv[i].origin_id = -1;
  }
  s->v = nv;
  s->count = n;
  return 1;
}

static void state_trim(State *s, size_t n) {
  if (n < s->count) {
    s->count = n;
  }
}

static int state_clone(State *dst, const State *src) {
  state_init(dst);
  if (src->count == 0) {
    return 1;
  }
  dst->v = (VState *)malloc(src->count * sizeof(VState));
  if (dst->v == NULL) {
    return 0;
  }
  memcpy(dst->v, src->v, src->count * sizeof(VState));
  dst->count = src->count;
  return 1;
}

static VState *state_get(State *s, int id) {
  if (id < 0 || (size_t)id >= s->count) {
    return NULL;
  }
  return &s->v[(size_t)id];
}

static void state_merge_into(State *dst, State *other, size_t boundary) {
  if (!state_ensure(dst, boundary) || !state_ensure(other, boundary)) {
    return;
  }
  for (size_t i = 0; i < boundary; i++) {
    VState *r = &dst->v[i];
    const VState *b = &other->v[i];
    unsigned char old_im = r->init_may;
    unsigned char old_iM = r->init_must;
    unsigned char old_mm = r->moved_may;
    unsigned char old_mM = r->moved_must;
    unsigned char old_ho = r->has_origin;
    int old_oid = r->origin_id;
    int old_ok = r->origin_kind;
    int old_od = r->origin_depth;
    uint32_t old_co = r->creation_off;
    r->init_may = (unsigned char)(old_im || b->init_may);
    r->init_must = (unsigned char)(old_iM && b->init_must);
    r->moved_may = (unsigned char)(old_mm || b->moved_may);
    r->moved_must = (unsigned char)(old_mM && b->moved_must);
    r->moved_fields_may = r->moved_fields_may | b->moved_fields_may;
    r->moved_fields_must = r->moved_fields_must & b->moved_fields_must;
    r->moved_dynamic_may = (unsigned char)(r->moved_dynamic_may ||
                                           b->moved_dynamic_may);
    r->moved_dynamic_must = (unsigned char)(r->moved_dynamic_must &&
                                            b->moved_dynamic_must);
    if (old_ho && b->has_origin && old_oid == b->origin_id &&
        old_ok == b->origin_kind) {
      r->has_origin = 1;
      r->origin_id = old_oid;
      r->origin_kind = old_ok;
      r->origin_depth = old_od > b->origin_depth ? old_od : b->origin_depth;
      r->creation_off = old_co < b->creation_off ? old_co : b->creation_off;
    } else {
      r->has_origin = 0;
      r->origin_id = -1;
      r->origin_kind = ORIGIN_UNKNOWN;
      r->origin_depth = 0;
      r->creation_off = 0;
    }
  }
  state_trim(dst, boundary);
}

static int state_equal_prefix(const State *a, const State *b, size_t boundary) {
  for (size_t i = 0; i < boundary; i++) {
    const VState *x = i < a->count ? &a->v[i] : NULL;
    const VState *y = i < b->count ? &b->v[i] : NULL;
    if (x == NULL || y == NULL) {
      return 0;
    }
    if (x->init_may != y->init_may || x->init_must != y->init_must ||
        x->moved_may != y->moved_may || x->moved_must != y->moved_must ||
        x->moved_fields_may != y->moved_fields_may ||
        x->moved_fields_must != y->moved_fields_must ||
        x->moved_dynamic_may != y->moved_dynamic_may ||
        x->moved_dynamic_must != y->moved_dynamic_must) {
      return 0;
    }
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* Scopes, variables, diagnostics                                     */
/* ------------------------------------------------------------------ */

static void diag_at(Analysis *a, const char *code, LangSpan span,
                    const char *fmt, ...) {
  if (a->res == NULL) {
    return;
  }
  own_fix_span(&span);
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
  for (size_t i = 0; i < a->res->count; i++) {
    const LangDiag *d = &a->res->diags[i];
    if (d->has_error && strcmp(d->code, code) == 0 &&
        d->span.offset == span.offset && d->span.line == span.line &&
        d->span.column == span.column && strcmp(d->message, buf) == 0) {
      return;
    }
  }
  if (a->res->count >= (size_t)LANG_OWN_MAX_DIAGS) {
    return;
  }
  LangDiag *slot = &a->res->diags[a->res->count];
  lang_diag_init(slot);
  if (lang_diag_set(slot, code, a->path, span, "%s", buf)) {
    a->res->count++;
  }
}

static VarInfo *lookup_var(Analysis *a, const char *name) {
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = a->n_binds; i > 0; i--) {
    if (a->binds[i - 1u].name != NULL &&
        strcmp(a->binds[i - 1u].name, name) == 0) {
      return a->binds[i - 1u].var;
    }
  }
  return NULL;
}

static void push_bind(Analysis *a, const char *name, VarInfo *v) {
  ScopeBind *grown = (ScopeBind *)own_realloc_array(
      a->binds, &a->cap_binds, a->n_binds + 1u, sizeof(ScopeBind));
  if (grown == NULL) {
    return;
  }
  a->binds = grown;
  a->binds[a->n_binds].name = name;
  a->binds[a->n_binds].var = v;
  a->n_binds++;
}

static void pop_binds_to(Analysis *a, size_t mark) {
  while (a->n_binds > mark) {
    a->n_binds--;
    VarInfo *v = a->binds[a->n_binds].var;
    if (v != NULL) {
      v->active = 0;
    }
  }
}

static VarInfo *add_var(Analysis *a, const char *name, LangSpan span,
                        LangType *type, int is_linear, int is_copy, int is_view,
                        int view_mut, int is_mut_binding, int is_param,
                        uint32_t decl_offset) {
  VarInfo *v = (VarInfo *)calloc(1, sizeof(VarInfo));
  if (v == NULL) {
    return NULL;
  }
  v->id = (int)a->n_vars;
  v->name = name;
  v->span = span;
  v->type = type;
  v->is_linear = is_linear;
  v->is_copy = is_copy;
  v->is_view = is_view;
  v->view_mut = view_mut;
  v->is_mut_binding = is_mut_binding;
  v->is_param = is_param;
  v->scope_depth = a->depth;
  v->active = 1;
  v->decl_offset = decl_offset;
  v->last_use_offset = use_last_offset(&a->use, decl_offset);
  VarInfo **grown = (VarInfo **)own_realloc_array(
      a->vars, &a->cap_vars, a->n_vars + 1u, sizeof(VarInfo *));
  if (grown == NULL) {
    free(v);
    return NULL;
  }
  a->vars = grown;
  a->vars[a->n_vars++] = v;
  return v;
}

static void clear_function_vars(Analysis *a) {
  for (size_t i = 0; i < a->n_vars; i++) {
    free(a->vars[i]);
  }
  a->n_vars = 0;
}

/* Look up the enum variant named by a path pattern (loader-mangled names). */
static const LangVariant *pattern_enum_variant(const Analysis *a,
                                               const LangPattern *pat) {
  if (a == NULL || a->mod == NULL || pat == NULL ||
      pat->kind != LANG_PAT_PATH || pat->path.count < 2 ||
      pat->path.parts == NULL) {
    return NULL;
  }
  const char *ename = pat->path.parts[pat->path.count - 2u];
  const char *vname = pat->path.parts[pat->path.count - 1u];
  if (ename == NULL || vname == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < a->mod->n_items; i++) {
    const LangItem *it = a->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_ENUM || it->name == NULL ||
        strcmp(it->name, ename) != 0) {
      continue;
    }
    for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
      if (it->as.enum_decl.variants[v].name != NULL &&
          strcmp(it->as.enum_decl.variants[v].name, vname) == 0) {
        return &it->as.enum_decl.variants[v];
      }
    }
  }
  return NULL;
}

/* Best-effort static type of a scrutinee expression for binding ownership
 * classification (the ownership pass can run before/without sema types). */
static LangType *expr_static_type(Analysis *a, const LangExpr *e) {
  if (e == NULL) {
    return NULL;
  }
  if (e->type != NULL) {
    return e->type;
  }
  if (e->kind == LANG_EXPR_IDENT) {
    VarInfo *v = lookup_var(a, e->as.ident.name);
    return v != NULL ? v->type : NULL;
  }
  if (e->kind == LANG_EXPR_UNARY && e->as.unary.operand != NULL) {
    return expr_static_type(a, e->as.unary.operand);
  }
  return NULL;
}

/* Add immutable pattern bindings with their payload types and mark them
 * initialized in the arm state. */
static void pattern_bindings(Analysis *a, State *st, const LangPattern *pat,
                             LangType *type) {
  if (pat == NULL) {
    return;
  }
  if (pat->kind == LANG_PAT_IDENT) {
    if (pat->name == NULL) {
      return;
    }
    int lin = type_is_linear(a, type);
    int cp = type_is_copy(a, type);
    int is_view = type != NULL && type->is_view;
    int vmut = type != NULL ? type->view_mut : 0;
    VarInfo *pv = add_var(a, pat->name, pat->span, type, lin, cp, is_view,
                          vmut, 0, 0, pat->span.offset);
    if (pv == NULL) {
      return;
    }
    pv->is_pattern_binding = 1;
    push_bind(a, pv->name, pv);
    (void)state_ensure(st, (size_t)pv->id + 1u);
    VState *vs = state_get(st, pv->id);
    if (vs != NULL) {
      vs->init_may = 1;
      vs->init_must = 1;
      vs->origin_id = -1;
      if (is_view) {
        vs->has_origin = 1;
        vs->origin_kind = ORIGIN_UNKNOWN;
      }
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
      pattern_bindings(a, st, &pat->subpatterns[i], elems[i]);
    }
    return;
  }
  if (pat->kind == LANG_PAT_STRUCT) {
    const char *tn = type_named_name(type);
    if (tn == NULL) {
      return;
    }
    for (size_t i = 0; i < a->n_types; i++) {
      const LangItem *it = a->types[i].item;
      if (it == NULL || a->types[i].name == NULL ||
          strcmp(a->types[i].name, tn) != 0 ||
          it->kind != LANG_ITEM_STRUCT) {
        continue;
      }
      for (size_t f = 0; f < pat->n_subpatterns &&
                         f < it->as.struct_decl.n_fields;
           f++) {
        pattern_bindings(a, st, &pat->subpatterns[f],
                         (LangType *)it->as.struct_decl.fields[f].type);
      }
      return;
    }
    return;
  }
  if (pat->kind == LANG_PAT_PATH) {
    const LangVariant *var = pattern_enum_variant(a, pat);
    if (var == NULL) {
      return;
    }
    for (size_t i = 0; i < pat->n_subpatterns && i < var->n_payload; i++) {
      pattern_bindings(a, st, &pat->subpatterns[i], var->payload[i]);
    }
  }
}

/* ------------------------------------------------------------------ */
/* Liveness / conflicts                                               */
/* ------------------------------------------------------------------ */

static int view_loan_live(const Analysis *a, const VarInfo *v,
                          const VState *vs, uint32_t point) {
  if (!v->active || !v->is_view || vs == NULL || !vs->has_origin) {
    return 0;
  }
  if (vs->moved_must) {
    return 0;
  }
  if (!vs->init_may) {
    return 0;
  }
  if (vs->creation_off >= point) {
    return 0;
  }
  uint32_t last = v->last_use_offset;
  if (last == 0 || last < vs->creation_off) {
    /* Unused view (or a reassigned view not read after the assignment):
     * conservatively keep the loan live to the end of the view's scope. */
    last = 0xFFFFFFF0u;
  }
  if (point > last) {
    return 0;
  }
  (void)a;
  return 1;
}

/* Find a live view on origin_id that conflicts at point.
 * want_mut_only: only mut views conflict (origin read). */
static const VarInfo *find_view_conflict(Analysis *a, State *st, int origin_id,
                                         uint32_t point, int want_mut_only,
                                         int exclude_id) {
  if (origin_id < 0) {
    return NULL;
  }
  for (size_t i = 0; i < a->n_vars; i++) {
    VarInfo *v = a->vars[i];
    if (v == NULL || !v->active || !v->is_view || v->id == exclude_id) {
      continue;
    }
    VState *vs = state_get(st, v->id);
    if (vs == NULL || !vs->has_origin || vs->origin_id != origin_id) {
      continue;
    }
    if (!view_loan_live(a, v, vs, point)) {
      continue;
    }
    if (want_mut_only && !v->view_mut) {
      continue;
    }
    return v;
  }
  return NULL;
}

static const TempLoan *find_temp_conflict(const Analysis *a, int origin_id,
                                          uint32_t point, int want_mut_only) {
  for (size_t i = 0; i < a->n_temps; i++) {
    const TempLoan *t = &a->temps[i];
    if (t->origin_id != origin_id) {
      continue;
    }
    if (want_mut_only && !t->is_mut) {
      continue;
    }
    if (t->last_use_off != 0 && point > t->last_use_off) {
      continue;
    }
    return t;
  }
  return NULL;
}

static void add_temp_loan(Analysis *a, int origin_id, int is_mut,
                          const char *name) {
  if (origin_id < 0 || a->n_temps >= (size_t)LANG_OWN_MAX_TEMP) {
    return;
  }
  TempLoan *t = &a->temps[a->n_temps++];
  t->origin_id = origin_id;
  t->is_mut = is_mut;
  t->last_use_off = a->cur_stmt_end;
  t->origin_name = name;
}

static void check_read_conflict(Analysis *a, State *st, VarInfo *v,
                                uint32_t point, LangSpan span, const char *what) {
  const VarInfo *w = find_view_conflict(a, st, v->id, point, 1, -1);
  if (w != NULL) {
    diag_at(a, "E0302", span,
            "%s '%s' while mutably borrowed by view '%s'", what, v->name,
            w->name != NULL ? w->name : "?");
    return;
  }
  const TempLoan *t = find_temp_conflict(a, v->id, point, 1);
  if (t != NULL) {
    diag_at(a, "E0302", span,
            "%s '%s' while mutably borrowed", what, v->name);
  }
}

static void check_mutate_conflict(Analysis *a, State *st, VarInfo *v,
                                  uint32_t point, LangSpan span,
                                  const char *what) {
  const VarInfo *w = find_view_conflict(a, st, v->id, point, 0, -1);
  if (w != NULL) {
    diag_at(a, "E0302", span,
            "%s '%s' while borrowed by view '%s'", what, v->name,
            w->name != NULL ? w->name : "?");
    return;
  }
  const TempLoan *t = find_temp_conflict(a, v->id, point, 0);
  if (t != NULL) {
    diag_at(a, "E0302", span, "%s '%s' while borrowed", what, v->name);
  }
}

/* ------------------------------------------------------------------ */
/* Expression helpers / forward declarations                          */
/* ------------------------------------------------------------------ */

static ExprInfo analyze_expr(Analysis *a, State *st, const LangExpr *e);
static ExprInfo analyze_expr_flags(Analysis *a, State *st, const LangExpr *e,
                                   int suppress_temp);
static ExprInfo consume_operand(Analysis *a, State *st, const LangExpr *e);
static const LangType *own_expr_static_type(Analysis *a, const LangExpr *e);
static int own_type_field_index(const Analysis *a, const LangType *base,
                                const char *name, uint32_t *out_idx,
                                const LangType **out_type);
static int own_collect_field_path(Analysis *a, const LangExpr *raw,
                                  VarInfo **out_v, uint32_t *out_path,
                                  uint32_t *out_len, int *out_has_index,
                                  const LangType **out_leaf);
static int own_field_masks(const Analysis *a, const LangType *root_type,
                           const uint32_t *path, uint32_t len,
                           uint64_t *out_bit, uint64_t *out_anc,
                           uint64_t *out_sub, const LangType **out_type);
static int own_path_has_own_drop(const Analysis *a, const LangType *root,
                                 uint32_t *path, uint32_t len);
static void consume_var(Analysis *a, State *st, VarInfo *v, LangSpan span);
static ExprInfo info_from_var(Analysis *a, State *st, VarInfo *v);
static void analyze_stmt_into(Analysis *a, State *st, const LangStmt *stm,
                              int *reachable);
static void analyze_block_forward(Analysis *a, State *st, const LangBlock *blk,
                                  int new_scope, int *out_reachable);

static ExprInfo info_from_var(Analysis *a, State *st, VarInfo *v) {
  ExprInfo info;
  memset(&info, 0, sizeof(info));
  if (v == NULL) {
    return info;
  }
  if (v->is_view) {
    VState *vs = state_get(st, v->id);
    info.is_view = 1;
    info.view_mut = v->view_mut;
    if (vs != NULL && vs->has_origin) {
      info.origin_id = vs->origin_id;
      info.origin_kind = vs->origin_kind;
      info.origin_depth = vs->origin_depth;
    } else {
      info.origin_id = -1;
      info.origin_kind = ORIGIN_UNKNOWN;
    }
    if (info.origin_id >= 0 && (size_t)info.origin_id < a->n_vars &&
        a->vars[info.origin_id] != NULL) {
      info.origin_depth = a->vars[info.origin_id]->scope_depth;
    }
  }
  return info;
}

static int check_uninit_moved_read(Analysis *a, State *st, VarInfo *v,
                                   LangSpan span) {
  VState *vs = state_get(st, v->id);
  if (vs == NULL) {
    return 0;
  }
  if (vs->moved_may) {
    diag_at(a, "E0301", span,
            vs->moved_must ? "use of moved value '%s'"
                           : "use of possibly-moved value '%s'",
            v->name);
    return 1;
  }
  if (vs->moved_fields_may || vs->moved_dynamic_may) {
    diag_at(a, "E0301", span,
            (vs->moved_fields_must || vs->moved_dynamic_must)
                ? "use of partially-moved value '%s'"
                : "use of possibly partially-moved value '%s'",
            v->name);
    return 1;
  }
  if (!vs->init_must) {
    diag_at(a, "E0306", span,
            vs->init_may ? "use of possibly-uninitialized value '%s'"
                         : "use of uninitialized value '%s'",
            v->name);
    return 1;
  }
  return 0;
}

/* Read a variable as a place/value (not moving it). */
static ExprInfo read_var_ident(Analysis *a, State *st, VarInfo *v,
                               uint32_t point, LangSpan span) {
  ExprInfo info;
  memset(&info, 0, sizeof(info));
  VState *vs = state_get(st, v->id);
  if (vs == NULL) {
    return info;
  }
  if (check_uninit_moved_read(a, st, v, span)) {
    return info;
  }
  if (v->is_view) {
    if (vs->has_origin && vs->origin_id >= 0) {
      const VarInfo *w =
          find_view_conflict(a, st, vs->origin_id, point, 1, v->id);
      if (w != NULL) {
        diag_at(a, "E0302", span,
                "cannot read through view '%s' while origin is mutably "
                "borrowed by view '%s'",
                v->name, w->name != NULL ? w->name : "?");
      } else {
        const TempLoan *t =
            find_temp_conflict(a, vs->origin_id, point, 1);
        if (t != NULL) {
          diag_at(a, "E0302", span,
                  "cannot read through view '%s' while origin is mutably "
                  "borrowed",
                  v->name);
        }
      }
    }
    info = info_from_var(a, st, v);
    return info;
  }
  check_read_conflict(a, st, v, point, span, "cannot read");
  (void)info;
  return info;
}

static ExprInfo consume_operand(Analysis *a, State *st, const LangExpr *e) {
  ExprInfo info;
  memset(&info, 0, sizeof(info));
  if (e == NULL) {
    return info;
  }
  if (e->kind == LANG_EXPR_IDENT) {
    VarInfo *v = lookup_var(a, e->as.ident.name);
    if (v != NULL) {
      info = info_from_var(a, st, v);
      consume_var(a, st, v, e->span);
    }
    return info;
  }
  if (e->kind == LANG_EXPR_FIELD || e->kind == LANG_EXPR_INDEX) {
    VarInfo *rv = NULL;
    uint32_t path[OWN_MAX_FIELD_DEPTH];
    uint32_t plen = 0;
    int has_index = 0;
    const LangType *leaf = NULL;
    int local = own_collect_field_path(a, e, &rv, path, &plen, &has_index,
                                       &leaf);
    if (local && rv != NULL) {
      VState *vs = state_get(st, rv->id);
      int root_drop = own_type_needs_drop(a, rv->type, 0u);
      int leaf_drop = leaf != NULL && own_type_needs_drop(a, leaf, 0u);
      if (!root_drop && local && rv != NULL) {
        (void)analyze_expr_flags(a, st, e, 0);
        return info;
      }
      if (has_index) {
        const LangExpr *base = e->kind == LANG_EXPR_FIELD
                                   ? e->as.field.base
                                   : e->as.index.base;
        if (root_drop || leaf_drop) {
          if (rv->is_view) {
            diag_at(a, "E0200", e->span,
                    "moving an array element through a view is not "
                    "supported");
            return info;
          }
          if (rv->is_linear) {
            diag_at(a, "E0200", e->span,
                    "partial move of linear aggregate '%s' is not supported",
                    rv->name);
            return info;
          }
          if (vs == NULL) {
            return info;
          }
          if (vs->moved_may) {
            diag_at(a, "E0301", e->span,
                    vs->moved_must ? "use of moved value '%s'"
                                   : "use of possibly-moved value '%s'",
                    rv->name);
            return info;
          }
          if (!vs->init_must) {
            diag_at(a, "E0306", e->span,
                    vs->init_may
                        ? "use of possibly-uninitialized value '%s'"
                        : "use of uninitialized value '%s'",
                    rv->name);
            return info;
          }
          check_mutate_conflict(a, st, rv, e->span.offset, e->span,
                                "cannot move");
          (void)analyze_expr(a, st, base);
          if (e->kind == LANG_EXPR_INDEX) {
            (void)analyze_expr(a, st, e->as.index.index);
          }
          vs->moved_dynamic_may = 1;
          vs->moved_dynamic_must = 1;
          info = info_from_var(a, st, rv);
          return info;
        }
        (void)analyze_expr(a, st, base);
        if (vs != NULL) {
          info = info_from_var(a, st, rv);
          consume_var(a, st, rv, e->span);
        }
        return info;
      }
      if (root_drop && plen > 0) {
        if (own_path_has_own_drop(a, rv->type, path, plen)) {
          diag_at(a, "E0200", e->span,
                  "partial move from drop-typed value '%s' with its own drop "
                  "body is not supported; move the whole value",
                  rv->name);
          return info;
        }
        if (rv->is_linear) {
          diag_at(a, "E0200", e->span,
                  "partial move of linear aggregate '%s' is not supported",
                  rv->name);
          return info;
        }
        uint64_t bit = 0, anc = 0, sub = 0;
        const LangType *lty = NULL;
        int mrc = own_field_masks(a, rv->type, path, plen, &bit, &anc, &sub,
                                  &lty);
        if (mrc < 0) {
          diag_at(a, "E0200", e->span,
                  "aggregate '%s' has too many nested fields for partial "
                  "move tracking",
                  rv->name);
          return info;
        }
        if (mrc == 0) {
          if (leaf_drop) {
            diag_at(a, "E0200", e->span,
                    "unsupported partial move path on drop-typed value '%s'",
                    rv->name);
            return info;
          }
          (void)analyze_expr_flags(a, st, e, 0);
          return info;
        }
        if (vs == NULL) {
          return info;
        }
        if (vs->moved_may) {
          diag_at(a, "E0301", e->span,
                  vs->moved_must
                      ? "use of moved value '%s'"
                      : "use of possibly-moved value '%s'",
                  rv->name);
          return info;
        }
        if (!vs->init_must) {
          diag_at(a, "E0306", e->span,
                  vs->init_may
                      ? "use of possibly-uninitialized value '%s'"
                      : "use of uninitialized value '%s'",
                  rv->name);
          return info;
        }
        if (vs->moved_dynamic_may) {
          diag_at(a, "E0301", e->span,
                  "use of partially-moved array '%s'", rv->name);
          return info;
        }
        if (vs->moved_fields_may & (anc | sub)) {
          diag_at(a, "E0301", e->span,
                  "use of moved field of '%s'", rv->name);
          return info;
        }
        if (leaf != NULL && type_is_copy(a, leaf) && !type_is_linear(a, leaf)) {
          check_read_conflict(a, st, rv, e->span.offset, e->span,
                              "cannot read");
          info = info_from_var(a, st, rv);
          return info;
        }
        check_mutate_conflict(a, st, rv, e->span.offset, e->span,
                              "cannot move");
        vs->moved_fields_may |= bit;
        vs->moved_fields_must |= bit;
        info = info_from_var(a, st, rv);
        return info;
      }
    }
    if (leaf != NULL && own_type_needs_drop(a, leaf, 0u) && !local) {
      diag_at(a, "E0200", e->span,
              "cannot partially move a drop-typed field from a temporary or "
              "non-local aggregate; bind it to a local first");
      return info;
    }
    const LangExpr *base = e->kind == LANG_EXPR_FIELD ? e->as.field.base
                                                      : e->as.index.base;
    if (e->kind == LANG_EXPR_INDEX) {
      (void)analyze_expr(a, st, e->as.index.index);
    }
    while (base != NULL &&
           (base->kind == LANG_EXPR_FIELD || base->kind == LANG_EXPR_INDEX)) {
      if (base->kind == LANG_EXPR_INDEX) {
        (void)analyze_expr(a, st, base->as.index.index);
      }
      base = base->kind == LANG_EXPR_FIELD ? base->as.field.base
                                           : base->as.index.base;
    }
    if (base != NULL && base->kind == LANG_EXPR_IDENT) {
      VarInfo *v = lookup_var(a, base->as.ident.name);
      if (v != NULL) {
        info = info_from_var(a, st, v);
        consume_var(a, st, v, e->span);
        return info;
      }
    }
    (void)analyze_expr(a, st, e);
    return info;
  }
  if (e->kind == LANG_EXPR_UNARY && e->as.unary.op == LANG_UN_DEREF) {
    ExprInfo oi = analyze_expr(a, st, e->as.unary.operand);
    if (oi.is_view && oi.origin_id >= 0) {
      info = oi;
      info.is_view = 0;
    }
    return info;
  }
  (void)analyze_expr(a, st, e);
  return info;
}

static void consume_var(Analysis *a, State *st, VarInfo *v, LangSpan span) {
  VState *vs = state_get(st, v->id);
  if (vs == NULL) {
    return;
  }
  if (type_is_guard(v->type)) {
    diag_at(a, "E0307", span,
            "linear guard '%s' cannot be moved or discarded; consume with "
            "mutex_guard_unlock/rwlock_guard_unlock or let scope drop it",
            v->name);
    return;
  }
  if (v->is_drop_self) {
    diag_at(a, "E0200", span,
            "cannot move the drop receiver 'self'");
    return;
  }
  if (v->is_view) {
    if (vs->moved_may) {
      diag_at(a, "E0301", span,
              vs->moved_must ? "use of moved value '%s'"
                             : "use of possibly-moved value '%s'",
              v->name);
      return;
    }
    if (!vs->init_must) {
      diag_at(a, "E0306", span,
              vs->init_may ? "use of possibly-uninitialized value '%s'"
                           : "use of uninitialized value '%s'",
              v->name);
      return;
    }
    vs->moved_may = 1;
    vs->moved_must = 1;
    return;
  }
  if (vs->moved_may || vs->moved_fields_may || vs->moved_dynamic_may) {
    int partial = vs->moved_fields_may || vs->moved_dynamic_may;
    if (v->is_linear) {
      diag_at(a, "E0304", span,
              (vs->moved_must && !partial)
                  ? "linear value '%s' is consumed more than once"
                  : "linear value '%s' may already have been consumed",
              v->name);
    } else {
      diag_at(a, "E0301", span,
              (vs->moved_must && !partial)
                  ? "use of moved value '%s'"
                  : (partial
                         ? "use of partially-moved value '%s'"
                         : "use of possibly-moved value '%s'"),
              v->name);
    }
    return;
  }
  if (!vs->init_must) {
    diag_at(a, "E0306", span,
            vs->init_may ? "use of possibly-uninitialized value '%s'"
                         : "use of uninitialized value '%s'",
            v->name);
  }
  if (v->is_copy && !v->is_linear) {
    check_read_conflict(a, st, v, span.offset, span, "cannot read");
    return;
  }
  check_mutate_conflict(a, st, v, span.offset, span, "cannot move");
  vs->moved_may = 1;
  vs->moved_must = 1;
}

/* ------------------------------------------------------------------ */
/* Mutation target handling                                           */
/* ------------------------------------------------------------------ */

static void mutate_place(Analysis *a, State *st, const LangExpr *e,
                         uint32_t point) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_IDENT: {
      VarInfo *v = lookup_var(a, e->as.ident.name);
      if (v == NULL) {
        return;
      }
      if (v->is_pattern_binding) {
        diag_at(a, "E0302", e->span,
                "cannot mutate immutable pattern binding '%s'", v->name);
        return;
      }
      VState *vs = state_get(st, v->id);
      if (vs == NULL) {
        return;
      }
      if (check_uninit_moved_read(a, st, v, e->span)) {
        return;
      }
      if (v->is_view) {
        if (!v->view_mut) {
          diag_at(a, "E0302", e->span,
                  "cannot mutate through read-only view '%s'", v->name);
          return;
        }
        if (vs->has_origin && vs->origin_id >= 0) {
          const VarInfo *w =
              find_view_conflict(a, st, vs->origin_id, point, 0, v->id);
          if (w != NULL) {
            diag_at(a, "E0302", e->span,
                    "cannot mutate origin of view '%s' while borrowed by "
                    "view '%s'",
                    v->name, w->name != NULL ? w->name : "?");
          } else {
            const TempLoan *t =
                find_temp_conflict(a, vs->origin_id, point, 0);
            if (t != NULL) {
              diag_at(a, "E0302", e->span,
                      "cannot mutate origin of view '%s' while borrowed",
                      v->name);
            }
          }
        }
        return;
      }
      check_mutate_conflict(a, st, v, point, e->span, "cannot mutate");
      return;
    }
    case LANG_EXPR_FIELD:
      mutate_place(a, st, e->as.field.base, point);
      return;
    case LANG_EXPR_INDEX:
      mutate_place(a, st, e->as.index.base, point);
      (void)analyze_expr(a, st, e->as.index.index);
      return;
    case LANG_EXPR_UNARY:
      if (e->as.unary.op == LANG_UN_DEREF) {
        const LangExpr *op = e->as.unary.operand;
        if (op != NULL && op->kind == LANG_EXPR_IDENT) {
          mutate_place(a, st, op, point);
        } else {
          ExprInfo oi = analyze_expr(a, st, op);
          if (!oi.is_view) {
            /* Box[T] deref through a field/index/expression is mutable under
             * unique ownership; sema has already verified the Box type. */
            if (op == NULL ||
                (op->kind != LANG_EXPR_FIELD &&
                 op->kind != LANG_EXPR_INDEX &&
                 op->kind != LANG_EXPR_CALL)) {
              diag_at(a, "E0302", e->span,
                      "cannot mutate through non-view expression");
            }
          } else if (!oi.view_mut) {
            diag_at(a, "E0302", e->span,
                    "cannot mutate through read-only view");
          } else if (oi.origin_id >= 0) {
            const VarInfo *w =
                find_view_conflict(a, st, oi.origin_id, point, 0, -1);
            if (w != NULL) {
              diag_at(a, "E0302", e->span,
                      "cannot mutate origin while borrowed by view '%s'",
                      w->name != NULL ? w->name : "?");
            } else {
              const TempLoan *t =
                  find_temp_conflict(a, oi.origin_id, point, 0);
              if (t != NULL) {
                diag_at(a, "E0302", e->span,
                        "cannot mutate origin while borrowed");
              }
            }
          }
        }
        return;
      }
      (void)analyze_expr(a, st, e);
      return;
    default:
      (void)analyze_expr(a, st, e);
      return;
  }
}

/* ------------------------------------------------------------------ */
/* Expressions                                                        */
/* ------------------------------------------------------------------ */

static const ExprInfo kEmptyExprInfo = {0, 0, -1, ORIGIN_NONE, 0};

static ExprInfo check_borrow_operand(Analysis *a, State *st,
                                     const LangExpr *op, LangSpan span,
                                     uint32_t point, int is_mut,
                                     int suppress_temp) {
  ExprInfo info = kEmptyExprInfo;
  if (op == NULL) {
    return info;
  }
  if (op->kind == LANG_EXPR_UNARY && op->as.unary.op == LANG_UN_DEREF) {
    const LangExpr *boxop = op->as.unary.operand;
    const LangType *bot = own_expr_static_type(a, boxop);
    if (bot != NULL && bot->is_view) {
      ExprInfo oi = analyze_expr(a, st, boxop);
      if (oi.is_view) {
        if (oi.origin_id >= 0) {
          if (is_mut) {
            const VarInfo *w =
                find_view_conflict(a, st, oi.origin_id, point, 0, -1);
            if (w != NULL) {
              diag_at(a, "E0302", span,
                      "cannot create mutable borrow while borrowed by view '%s'",
                      w->name != NULL ? w->name : "?");
            } else {
              const TempLoan *t = find_temp_conflict(a, oi.origin_id, point, 0);
              if (t != NULL) {
                diag_at(a, "E0302", span,
                        "cannot create mutable borrow while borrowed");
              }
            }
          } else {
            const VarInfo *w =
                find_view_conflict(a, st, oi.origin_id, point, 1, -1);
            if (w != NULL) {
              diag_at(a, "E0302", span,
                      "cannot borrow while mutably borrowed by view '%s'",
                      w->name != NULL ? w->name : "?");
            } else {
              const TempLoan *t = find_temp_conflict(a, oi.origin_id, point, 1);
              if (t != NULL) {
                diag_at(a, "E0302", span,
                        "cannot borrow while mutably borrowed");
              }
            }
          }
          if (!suppress_temp) {
            add_temp_loan(a, oi.origin_id, is_mut, "?");
          }
        }
        info.is_view = 1;
        info.view_mut = is_mut ? 1 : 0;
        info.origin_id = oi.origin_id;
        info.origin_kind = oi.origin_kind;
        info.origin_depth = oi.origin_depth;
      }
      return info;
    }
    if (bot != NULL && type_is_box_named(bot)) {
      /* Borrowing `*box` borrows the owning Box binding: moving or freeing
       * the Box while the view is live is a borrow conflict. */
      (void)analyze_expr(a, st, boxop);
      const LangExpr *root = boxop;
      while (root != NULL &&
             (root->kind == LANG_EXPR_FIELD || root->kind == LANG_EXPR_INDEX)) {
        root = root->kind == LANG_EXPR_FIELD ? root->as.field.base
                                             : root->as.index.base;
      }
      if (root != NULL && root->kind == LANG_EXPR_IDENT) {
        VarInfo *v = lookup_var(a, root->as.ident.name);
        if (v != NULL) {
          if (is_mut) {
            const VarInfo *w =
                find_view_conflict(a, st, v->id, point, 0, -1);
            if (w != NULL) {
              diag_at(a, "E0302", span,
                      "cannot create mutable borrow of '%s' while borrowed by "
                      "view '%s'", v->name,
                      w->name != NULL ? w->name : "?");
            }
            const TempLoan *t = find_temp_conflict(a, v->id, point, 0);
            if (t != NULL) {
              diag_at(a, "E0302", span,
                      "cannot create mutable borrow of '%s' while borrowed",
                      v->name);
            }
          } else {
            const VarInfo *w =
                find_view_conflict(a, st, v->id, point, 1, -1);
            if (w != NULL) {
              diag_at(a, "E0302", span,
                      "cannot borrow '%s' while mutably borrowed by view '%s'",
                      v->name, w->name != NULL ? w->name : "?");
            }
            const TempLoan *t = find_temp_conflict(a, v->id, point, 1);
            if (t != NULL) {
              diag_at(a, "E0302", span,
                      "cannot borrow '%s' while mutably borrowed", v->name);
            }
          }
          if (!suppress_temp) {
            add_temp_loan(a, v->id, is_mut, v->name);
          }
          info.is_view = 1;
          info.view_mut = is_mut;
          info.origin_id = v->id;
          info.origin_kind = v->is_param ? ORIGIN_PARAM : ORIGIN_LOCAL;
          info.origin_depth = v->scope_depth;
          return info;
        }
      }
      info.is_view = 1;
      info.view_mut = is_mut;
      info.origin_id = -1;
      info.origin_kind = ORIGIN_LOCAL;
      info.origin_depth = a->depth;
      return info;
    }
    (void)analyze_expr(a, st, boxop);
    return info;
  }
  /* Find the root place expression.
   * For &x.field / &arr[i], the origin is the root variable. */
  const LangExpr *root = op;
  while (root != NULL &&
         (root->kind == LANG_EXPR_FIELD || root->kind == LANG_EXPR_INDEX)) {
    if (root->kind == LANG_EXPR_INDEX) {
      (void)analyze_expr(a, st, root->as.index.index);
    }
    root = root->kind == LANG_EXPR_FIELD ? root->as.field.base
                                         : root->as.index.base;
  }
  if (root == NULL) {
    return info;
  }
  if (root->kind == LANG_EXPR_IDENT) {
    VarInfo *v = lookup_var(a, root->as.ident.name);
    if (v == NULL) {
      /* Global / const / external place: allowed as a global origin. */
      info.is_view = 1;
      info.view_mut = is_mut;
      info.origin_id = -1;
      info.origin_kind = ORIGIN_GLOBAL;
      return info;
    }
    VState *vs = state_get(st, v->id);
    if (vs == NULL) {
      return info;
    }
    if (v->is_view) {
      /* Taking a borrow of a place through a view: reborrow its origin. */
      ExprInfo vi = read_var_ident(a, st, v, point, root->span);
      if (!vi.is_view) {
        return info;
      }
      if (is_mut && !vi.view_mut) {
        diag_at(a, "E0302", span,
                "cannot mutably reborrow through read-only view '%s'",
                v->name);
      }
      if (vi.origin_id >= 0) {
        if (is_mut) {
          const VarInfo *w =
              find_view_conflict(a, st, vi.origin_id, point, 0, v->id);
          if (w != NULL) {
            diag_at(a, "E0302", span,
                    "cannot reborrow while borrowed by view '%s'",
                    w->name != NULL ? w->name : "?");
          }
        } else {
          const VarInfo *w =
              find_view_conflict(a, st, vi.origin_id, point, 1, v->id);
          if (w != NULL) {
            diag_at(a, "E0302", span,
                    "cannot reborrow while mutably borrowed by view '%s'",
                    w->name != NULL ? w->name : "?");
          }
        }
        if (!suppress_temp) {
          add_temp_loan(a, vi.origin_id, is_mut, v->name);
        }
      }
      info.is_view = 1;
      info.view_mut = is_mut;
      info.origin_id = vi.origin_id;
      info.origin_kind = vi.origin_kind;
      info.origin_depth = vi.origin_depth;
      return info;
    }
    VarInfo *pv = NULL;
    uint32_t ppath[OWN_MAX_FIELD_DEPTH];
    uint32_t plen = 0;
    int phas_index = 0;
    (void)own_collect_field_path(a, op, &pv, ppath, &plen, &phas_index,
                                 NULL);
    if (pv == v && plen > 0 && !phas_index && !v->is_view &&
        own_type_needs_drop(a, v->type, 0u)) {
      VState *pvs = state_get(st, v->id);
      if (pvs != NULL) {
        if (pvs->moved_may) {
          diag_at(a, "E0301", span,
                  pvs->moved_must ? "use of moved value '%s'"
                                  : "use of possibly-moved value '%s'",
                  v->name);
          return info;
        }
        if (!pvs->init_must) {
          diag_at(a, "E0306", span,
                  pvs->init_may
                      ? "use of possibly-uninitialized value '%s'"
                      : "use of uninitialized value '%s'",
                  v->name);
          return info;
        }
        uint64_t bit = 0, anc = 0, sub = 0;
        int mrc = own_field_masks(a, v->type, ppath, plen, &bit, &anc, &sub,
                                  NULL);
        if (mrc < 0) {
          diag_at(a, "E0200", span,
                  "aggregate '%s' has too many nested fields for partial move "
                  "tracking", v->name);
          return info;
        }
        if (mrc > 0 && (pvs->moved_fields_may & (anc | sub))) {
          diag_at(a, "E0301", span, "use of moved field of '%s'", v->name);
          return info;
        }
      }
    } else if (check_uninit_moved_read(a, st, v, root->span)) {
      return info;
    }
    if (is_mut) {
      if (!v->is_mut_binding) {
        diag_at(a, "E0302", span,
                "cannot mutably borrow immutable binding '%s'", v->name);
        return info;
      }
      const VarInfo *w =
          find_view_conflict(a, st, v->id, point, 0, -1);
      if (w != NULL) {
        diag_at(a, "E0302", span,
                "cannot create mutable borrow of '%s' while borrowed by "
                "view '%s'",
                v->name, w->name != NULL ? w->name : "?");
        return info;
      }
      const TempLoan *t =
          find_temp_conflict(a, v->id, point, 0);
      if (t != NULL) {
        diag_at(a, "E0302", span,
                "cannot create mutable borrow of '%s' while borrowed",
                v->name);
        return info;
      }
    } else {
      const VarInfo *w =
          find_view_conflict(a, st, v->id, point, 1, -1);
      if (w != NULL) {
        diag_at(a, "E0302", span,
                "cannot borrow '%s' while mutably borrowed by view '%s'",
                v->name, w->name != NULL ? w->name : "?");
        return info;
      }
      const TempLoan *t =
          find_temp_conflict(a, v->id, point, 1);
      if (t != NULL) {
        diag_at(a, "E0302", span,
                "cannot borrow '%s' while mutably borrowed", v->name);
        return info;
      }
    }
    info.is_view = 1;
    info.view_mut = is_mut;
    info.origin_id = v->id;
    /* A by-value parameter's storage lives in this call frame; only a
     * heap-indirected parameter or an explicit view parameter may outlive
     * the return. */
    info.origin_kind = v->is_param && type_is_box_named(v->type)
                           ? ORIGIN_PARAM
                           : ORIGIN_LOCAL;
    info.origin_depth = v->scope_depth;
    if (!suppress_temp) {
      add_temp_loan(a, v->id, is_mut, v->name);
    }
    return info;
  }
  /* Borrow of an arbitrary expression (e.g. temporary array). */
  (void)analyze_expr(a, st, op);
  info.is_view = 1;
  info.view_mut = is_mut;
  info.origin_id = -1;
  info.origin_kind = ORIGIN_LOCAL;
  info.origin_depth = a->depth;
  return info;
}

static ExprInfo check_addr_expr(Analysis *a, State *st, const LangExpr *e,
                                int is_mut, int suppress_temp) {
  return check_borrow_operand(a, st, e->as.unary.operand, e->span,
                              e->span.offset, is_mut, suppress_temp);
}

/* Exclusive borrow from a `mut x` argument/expression. */
static void analyze_mut_borrow(Analysis *a, State *st, const LangExpr *e) {
  const LangExpr *op = e->as.unary.operand;
  if (op == NULL) {
    return;
  }
  (void)check_borrow_operand(a, st, op, e->span, e->span.offset, 1, 0);
}

/* ------------------------------------------------------------------ */
/* Method receiver ownership rules                                    */
/* ------------------------------------------------------------------ */

static int own_type_field_index(const Analysis *a, const LangType *base,
                                const char *name, uint32_t *out_idx,
                                const LangType **out_type);

static const LangType *own_expr_static_type(Analysis *a, const LangExpr *e) {
  if (a == NULL || e == NULL) {
    return NULL;
  }
  if (e->type != NULL) {
    return e->type;
  }
  switch (e->kind) {
    case LANG_EXPR_IDENT: {
      VarInfo *v = lookup_var(a, e->as.ident.name);
      return v != NULL ? v->type : NULL;
    }
    case LANG_EXPR_FIELD: {
      const LangType *bt = own_expr_static_type(a, e->as.field.base);
      const LangType *ft = NULL;
      if (own_type_field_index(a, bt, e->as.field.field, NULL, &ft)) {
        return ft;
      }
      const char *tn = type_named_name(bt);
      if (tn == NULL || e->as.field.field == NULL) {
        return NULL;
      }
      for (size_t i = 0; i < a->n_types; i++) {
        const LangItem *it = a->types[i].item;
        if (it == NULL || a->types[i].name == NULL ||
            strcmp(a->types[i].name, tn) != 0 ||
            it->kind != LANG_ITEM_STRUCT) {
          continue;
        }
        for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
          if (it->as.struct_decl.fields[f].name != NULL &&
              strcmp(it->as.struct_decl.fields[f].name,
                     e->as.field.field) == 0) {
            return it->as.struct_decl.fields[f].type;
          }
        }
      }
      return NULL;
    }
    case LANG_EXPR_INDEX: {
      const LangType *bt = own_expr_static_type(a, e->as.index.base);
      if (bt != NULL && bt->kind == LANG_TYPE_ARRAY) {
        return bt->elem;
      }
      return NULL;
    }
    case LANG_EXPR_CAST:
      return e->as.cast.type;
    default:
      return NULL;
  }
}

typedef struct OwnFieldNode {
  uint32_t path[OWN_MAX_FIELD_DEPTH];
  uint32_t len;
  uint32_t bit;
  const LangType *type;
} OwnFieldNode;

typedef struct OwnFieldTable {
  OwnFieldNode nodes[OWN_MAX_FIELD_NODES];
  size_t n;
  int overflow;
} OwnFieldTable;

/* Return the ordered fields of a struct or tuple type. For tuples the field
 * names are the decimal element indices. */
static int own_type_fields(const Analysis *a, const LangType *t,
                           LangType ***out_fields, const char ***out_names,
                           size_t *out_n) {
  if (out_fields != NULL) {
    *out_fields = NULL;
  }
  if (out_names != NULL) {
    *out_names = NULL;
  }
  if (out_n != NULL) {
    *out_n = 0;
  }
  if (a == NULL || t == NULL) {
    return 0;
  }
  if (lang_tuple_type_arity(t) > 0) {
    LangType **elems = NULL;
    size_t n = 0;
    if (lang_tuple_type_elements(t, &elems, &n)) {
      if (out_fields != NULL) {
        *out_fields = elems;
      }
      if (out_n != NULL) {
        *out_n = n;
      }
      return n > 0;
    }
  }
  if (t->kind != LANG_TYPE_NAMED) {
    return 0;
  }
  const char *name = type_named_name(t);
  if (name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < a->mod->n_items; i++) {
    LangItem *it = a->mod->items[i];
    if (it == NULL || it->name == NULL || it->kind != LANG_ITEM_STRUCT ||
        strcmp(it->name, name) != 0) {
      continue;
    }
    size_t n = it->as.struct_decl.n_fields;
    LangType **fields =
        (LangType **)calloc(n == 0 ? 1u : n, sizeof(LangType *));
    const char **names =
        (const char **)calloc(n == 0 ? 1u : n, sizeof(const char *));
    if (fields == NULL || names == NULL) {
      free(fields);
      free(names);
      return 0;
    }
    for (size_t f = 0; f < n; f++) {
      fields[f] = it->as.struct_decl.fields[f].type;
      names[f] = it->as.struct_decl.fields[f].name;
    }
    if (out_fields != NULL) {
      *out_fields = fields;
    } else {
      free(fields);
    }
    if (out_names != NULL) {
      *out_names = names;
    } else {
      free(names);
    }
    if (out_n != NULL) {
      *out_n = n;
    }
    return 1;
  }
  return 0;
}

static void own_type_fields_free(const LangType *t, LangType **fields,
                                 const char **names) {
  if (lang_tuple_type_arity(t) > 0) {
    return;
  }
  free(fields);
  free(names);
}

static int own_type_field_index(const Analysis *a, const LangType *base,
                                const char *name, uint32_t *out_idx,
                                const LangType **out_type) {
  if (base == NULL || name == NULL || name[0] == '\0') {
    return 0;
  }
  if (lang_tuple_type_arity(base) > 0) {
    LangType **elems = NULL;
    size_t n = 0;
    if (!lang_tuple_type_elements(base, &elems, &n)) {
      return 0;
    }
    char *end = NULL;
    unsigned long idx = strtoul(name, &end, 10);
    if (end == name || end == NULL || *end != '\0' || idx >= n) {
      return 0;
    }
    if (out_idx != NULL) {
      *out_idx = (uint32_t)idx;
    }
    if (out_type != NULL) {
      *out_type = elems[idx];
    }
    return 1;
  }
  LangType **fields = NULL;
  const char **names = NULL;
  size_t n = 0;
  if (!own_type_fields(a, base, &fields, &names, &n)) {
    return 0;
  }
  int found = 0;
  for (size_t i = 0; i < n; i++) {
    if (names[i] != NULL && strcmp(names[i], name) == 0) {
      if (out_idx != NULL) {
        *out_idx = (uint32_t)i;
      }
      if (out_type != NULL) {
        *out_type = fields[i];
      }
      found = 1;
      break;
    }
  }
  own_type_fields_free(base, fields, names);
  return found;
}

static void own_field_table_walk(const Analysis *a, const LangType *t,
                                 OwnFieldTable *tab, uint32_t *path,
                                 uint32_t depth) {
  if (t == NULL || tab == NULL || depth >= OWN_MAX_FIELD_DEPTH) {
    return;
  }
  if (t->kind == LANG_TYPE_ARRAY) {
    if (t->array_len < 0 || t->elem == NULL) {
      tab->overflow = 1;
      return;
    }
    if ((uint64_t)t->array_len >
        (uint64_t)(OWN_MAX_FIELD_NODES - tab->n)) {
      tab->overflow = 1;
      return;
    }
    for (int64_t i = 0; i < t->array_len; i++) {
      if (tab->n >= OWN_MAX_FIELD_NODES) {
        tab->overflow = 1;
        return;
      }
      path[depth] = OWN_PATH_ARRAY_FLAG | (uint32_t)i;
      OwnFieldNode *node = &tab->nodes[tab->n];
      memset(node, 0, sizeof(*node));
      node->len = depth + 1u;
      memcpy(node->path, path, node->len * sizeof(uint32_t));
      node->bit = (uint32_t)tab->n;
      node->type = t->elem;
      tab->n++;
      own_field_table_walk(a, t->elem, tab, path, depth + 1u);
      if (tab->overflow) {
        return;
      }
    }
    return;
  }
  LangType **fields = NULL;
  const char **names = NULL;
  size_t n = 0;
  if (!own_type_fields(a, t, &fields, &names, &n)) {
    return;
  }
  for (size_t i = 0; i < n; i++) {
    if (tab->n >= OWN_MAX_FIELD_NODES) {
      tab->overflow = 1;
      break;
    }
    path[depth] = (uint32_t)i;
    OwnFieldNode *node = &tab->nodes[tab->n];
    memset(node, 0, sizeof(*node));
    node->len = depth + 1u;
    memcpy(node->path, path, node->len * sizeof(uint32_t));
    node->bit = (uint32_t)tab->n;
    node->type = fields[i];
    tab->n++;
    own_field_table_walk(a, fields[i], tab, path, depth + 1u);
    if (tab->overflow) {
      break;
    }
  }
  own_type_fields_free(t, fields, names);
}

static void own_field_table_build(const Analysis *a, const LangType *t,
                                  OwnFieldTable *tab) {
  memset(tab, 0, sizeof(*tab));
  uint32_t path[OWN_MAX_FIELD_DEPTH];
  own_field_table_walk(a, t, tab, path, 0u);
}

static int own_path_has_prefix(const OwnFieldNode *node,
                               const uint32_t *path, uint32_t len) {
  if (node->len < len) {
    return 0;
  }
  return memcmp(node->path, path, len * sizeof(uint32_t)) == 0;
}

/* Look up a field path in the root type's table. Returns masks covering the
 * target node plus its moved ancestors/descendants. */
static int own_field_masks(const Analysis *a, const LangType *root_type,
                           const uint32_t *path, uint32_t len,
                           uint64_t *out_bit, uint64_t *out_anc,
                           uint64_t *out_sub, const LangType **out_type) {
  if (len == 0 || len > OWN_MAX_FIELD_DEPTH) {
    return 0;
  }
  OwnFieldTable tab;
  own_field_table_build(a, root_type, &tab);
  if (tab.overflow) {
    return -1;
  }
  uint64_t anc = 0;
  uint64_t sub = 0;
  uint64_t bit = 0;
  int found = 0;
  const LangType *leaf = NULL;
  for (size_t i = 0; i < tab.n; i++) {
    const OwnFieldNode *node = &tab.nodes[i];
    if (node->len == len &&
        memcmp(node->path, path, len * sizeof(uint32_t)) == 0) {
      bit = 1ULL << node->bit;
      anc |= bit;
      found = 1;
      leaf = node->type;
    } else if (node->len < len && own_path_has_prefix(node, path, node->len) &&
               memcmp(node->path, path,
                      node->len * sizeof(uint32_t)) == 0) {
      anc |= 1ULL << node->bit;
    }
    if (own_path_has_prefix(node, path, len)) {
      sub |= 1ULL << node->bit;
    }
  }
  if (!found) {
    return 0;
  }
  if (out_bit != NULL) {
    *out_bit = bit;
  }
  if (out_anc != NULL) {
    *out_anc = anc;
  }
  if (out_sub != NULL) {
    *out_sub = sub;
  }
  if (out_type != NULL) {
    *out_type = leaf;
  }
  return 1;
}

/* Collect the static struct/tuple field path of a place expression rooted at
 * a local variable. Returns 0 when the expression is not rooted at a local. */
static int own_const_array_index(Analysis *a, const LangExpr *idx,
                                 const LangType *base, uint32_t *out) {
  if (a == NULL || idx == NULL || base == NULL ||
      base->kind != LANG_TYPE_ARRAY || base->array_len <= 0 ||
      idx->kind != LANG_EXPR_INT) {
    return 0;
  }
  uint64_t v = idx->as.int_lit.value;
  if (v >= (uint64_t)base->array_len) {
    return 0;
  }
  if (out != NULL) {
    *out = OWN_PATH_ARRAY_FLAG | (uint32_t)v;
  }
  return 1;
}

static int own_collect_field_path(Analysis *a, const LangExpr *raw,
                                  VarInfo **out_v, uint32_t *out_path,
                                  uint32_t *out_len, int *out_has_index,
                                  const LangType **out_leaf) {
  if (out_v != NULL) {
    *out_v = NULL;
  }
  if (out_has_index != NULL) {
    *out_has_index = 0;
  }
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (out_leaf != NULL) {
    *out_leaf = NULL;
  }
  const LangExpr *e = raw;
  while (e != NULL && e->kind == LANG_EXPR_UNARY &&
         (e->as.unary.op == LANG_UN_MOVE ||
          e->as.unary.op == LANG_UN_MUT)) {
    e = e->as.unary.operand;
  }
  if (e == NULL) {
    return 0;
  }
  const LangType *leaf = own_expr_static_type(a, e);
  if (out_leaf != NULL) {
    *out_leaf = leaf;
  }
  uint32_t rev[OWN_MAX_FIELD_DEPTH];
  uint32_t n = 0;
  int has_index = 0;
  const LangExpr *cur = e;
  int unknown_path = 0;
  while (cur != NULL && (cur->kind == LANG_EXPR_FIELD ||
                         cur->kind == LANG_EXPR_INDEX)) {
    if (cur->kind == LANG_EXPR_INDEX) {
      const LangExpr *base = cur->as.index.base;
      const LangType *bt = own_expr_static_type(a, base);
      uint32_t seg = 0;
      if (!unknown_path) {
        if (own_const_array_index(a, cur->as.index.index, bt, &seg)) {
          if (n >= OWN_MAX_FIELD_DEPTH) {
            unknown_path = 1;
            n = 0;
          } else {
            rev[n++] = seg;
          }
        } else {
          has_index = 1;
          unknown_path = 1;
          n = 0;
        }
      }
      cur = base;
      continue;
    }
    const LangExpr *base = cur->as.field.base;
    if (!unknown_path) {
      const LangType *bt = own_expr_static_type(a, base);
      uint32_t idx = 0;
      if (!own_type_field_index(a, bt, cur->as.field.field, &idx, NULL)) {
        unknown_path = 1;
        n = 0;
      } else if (n >= OWN_MAX_FIELD_DEPTH) {
        unknown_path = 1;
        n = 0;
      } else {
        rev[n++] = idx;
      }
    }
    cur = base;
  }
  if (cur == NULL || cur->kind != LANG_EXPR_IDENT) {
    return 0;
  }
  VarInfo *v = lookup_var(a, cur->as.ident.name);
  if (out_v != NULL) {
    *out_v = v;
  }
  if (out_has_index != NULL) {
    *out_has_index = has_index ? 1 : 0;
  }
  if (v == NULL || unknown_path) {
    return v != NULL ? 1 : 0;
  }
  for (uint32_t i = 0; i < n; i++) {
    if (out_path != NULL) {
      out_path[i] = rev[n - 1u - i];
    }
  }
  if (out_len != NULL) {
    *out_len = n;
  }
  return 1;
}

static int own_path_has_own_drop(const Analysis *a, const LangType *root,
                                 uint32_t *path, uint32_t len) {
  if (own_type_has_drop(a, root)) {
    return 1;
  }
  const LangType *t = root;
  for (uint32_t i = 0; i < len; i++) {
    const LangType *ft = NULL;
    if (OWN_PATH_IS_ARRAY(path[i])) {
      if (t == NULL || t->kind != LANG_TYPE_ARRAY) {
        return 1;
      }
      ft = t->elem;
    } else {
      LangType **fields = NULL;
      const char **names = NULL;
      size_t n = 0;
      if (!own_type_fields(a, t, &fields, &names, &n) || path[i] >= n) {
        own_type_fields_free(t, fields, names);
        return 1;
      }
      ft = fields[path[i]];
      own_type_fields_free(t, fields, names);
    }
    if (i + 1u < len && ft != NULL && own_type_has_drop(a, ft)) {
      return 1;
    }
    t = ft;
  }
  return 0;
}

static const LangExpr *own_strip_move(const LangExpr *e) {
  while (e != NULL && e->kind == LANG_EXPR_UNARY &&
         (e->as.unary.op == LANG_UN_MOVE ||
          e->as.unary.op == LANG_UN_MUT)) {
    e = e->as.unary.operand;
  }
  return e;
}

/* Validate an assignment target field/index rooted at a local variable and
 * update its partial-move state (reinitialization clears moved field bits). */
static int own_assign_local_path(Analysis *a, State *st, const LangExpr *target,
                                 uint32_t point) {
  if (target == NULL ||
      (target->kind != LANG_EXPR_FIELD && target->kind != LANG_EXPR_INDEX)) {
    return 0;
  }
  VarInfo *rv = NULL;
  uint32_t path[OWN_MAX_FIELD_DEPTH];
  uint32_t plen = 0;
  int has_index = 0;
  int local = own_collect_field_path(a, target, &rv, path, &plen,
                                     &has_index, NULL);
  if (!local || rv == NULL || rv->is_view) {
    return 0;
  }
  VState *vs = state_get(st, rv->id);
  if (vs == NULL) {
    return 1;
  }
  if (rv->is_pattern_binding) {
    diag_at(a, "E0302", target->span,
            "cannot mutate immutable pattern binding '%s'", rv->name);
    return 1;
  }
  if (vs->moved_may) {
    diag_at(a, "E0301", target->span,
            vs->moved_must ? "use of moved value '%s'"
                           : "use of possibly-moved value '%s'",
            rv->name);
    return 1;
  }
  if (!vs->init_must) {
    diag_at(a, "E0306", target->span,
            vs->init_may ? "use of possibly-uninitialized value '%s'"
                         : "use of uninitialized value '%s'",
            rv->name);
    return 1;
  }
  check_mutate_conflict(a, st, rv, point, target->span, "cannot assign to");
  if (has_index) {
    /* Validate the field prefix whose element is being replaced. */
    const LangExpr *base = target;
    while (base != NULL && base->kind == LANG_EXPR_INDEX) {
      base = base->as.index.base;
    }
    if (base != NULL && base->kind == LANG_EXPR_FIELD &&
        own_type_needs_drop(a, rv->type, 0u)) {
      VarInfo *bv = NULL;
      uint32_t bpath[OWN_MAX_FIELD_DEPTH];
      uint32_t blen = 0;
      int bhi = 0;
      (void)own_collect_field_path(a, base, &bv, bpath, &blen, &bhi, NULL);
      if (bv == rv && blen > 0 && !bhi) {
        uint64_t bit = 0, anc = 0, sub = 0;
        int mrc = own_field_masks(a, rv->type, bpath, blen, &bit, &anc, &sub,
                                  NULL);
        if (mrc < 0) {
          diag_at(a, "E0200", target->span,
                  "aggregate '%s' has too many nested fields for partial move "
                  "tracking", rv->name);
          return 1;
        }
        if (mrc > 0 && (vs->moved_fields_may & (anc | sub))) {
          diag_at(a, "E0301", target->span, "use of moved field of '%s'",
                  rv->name);
          return 1;
        }
      }
    }
    /* Index expressions may have side effects/types; check them. */
    const LangExpr *cur = target;
    while (cur != NULL && cur->kind == LANG_EXPR_INDEX) {
      (void)analyze_expr(a, st, cur->as.index.index);
      cur = cur->as.index.base;
    }
    return 1;
  }
  if (plen > 0 && own_type_needs_drop(a, rv->type, 0u)) {
    uint64_t bit = 0, anc = 0, sub = 0;
    int mrc = own_field_masks(a, rv->type, path, plen, &bit, &anc, &sub,
                              NULL);
    if (mrc < 0) {
      diag_at(a, "E0200", target->span,
              "aggregate '%s' has too many nested fields for partial move "
              "tracking", rv->name);
      return 1;
    }
    if (mrc > 0) {
      uint64_t anc_only = anc & ~bit;
      if (vs->moved_fields_may & anc_only) {
        diag_at(a, "E0301", target->span,
                "use of moved parent field of '%s'", rv->name);
        return 1;
      }
      /* Assigning the whole field reinitializes it and its descendants. */
      vs->moved_fields_may &= ~sub;
      vs->moved_fields_must &= ~sub;
    }
  }
  return 1;
}

static int own_expr_is_place(const LangExpr *e) {
  e = own_strip_move(e);
  if (e == NULL) {
    return 0;
  }
  return e->kind == LANG_EXPR_IDENT || e->kind == LANG_EXPR_FIELD ||
         e->kind == LANG_EXPR_INDEX ||
         (e->kind == LANG_EXPR_UNARY &&
          e->as.unary.op == LANG_UN_DEREF);
}

static int own_reject_unmoved_drop_aggregate_arg(Analysis *a,
                                                 const LangExpr *arg,
                                                 const LangType *type) {
  if (a == NULL || arg == NULL || type == NULL) {
    return 0;
  }
  if (!own_type_needs_drop(a, type, 0u)) {
    return 0;
  }
  if (!own_expr_is_place(arg)) {
    return 0;
  }
  if (arg->kind == LANG_EXPR_UNARY && arg->as.unary.op == LANG_UN_MOVE) {
    return 0;
  }
  diag_at(a, "E0200", arg->span,
          "drop-typed aggregate field or element requires an explicit "
          "'move' for place arguments");
  return 1;
}

static int own_receiver_type_matches(const LangType *pattern,
                                     const LangType *actual) {
  const char *pn = type_named_name(pattern);
  const char *an = type_named_name(actual);
  return pn != NULL && an != NULL && strcmp(pn, an) == 0;
}

static int own_impl_is_blanket(const LangItem *impl) {
  if (impl == NULL || impl->n_generics == 0 ||
      impl->as.methods.for_type == NULL) {
    return 0;
  }
  const char *tn = type_named_name(impl->as.methods.for_type);
  if (tn == NULL) {
    return 0;
  }
  for (size_t i = 0; i < impl->n_generics; i++) {
    if (impl->generics[i].name != NULL &&
        strcmp(impl->generics[i].name, tn) == 0) {
      return 1;
    }
  }
  return 0;
}

/* Return true when the selected impl or trait-default method for
 * `receiver.name()` declares an exclusive-borrow receiver (`mut self`). */
static int own_method_receiver_is_mut(Analysis *a, const LangExpr *receiver,
                                      const char *name) {
  if (a == NULL || a->mod == NULL || receiver == NULL || name == NULL) {
    return 0;
  }
  const LangType *recv = own_expr_static_type(a, receiver);
  if (recv == NULL) {
    return 0;
  }
  int best_spec = -1;
  int best_mut = 0;
  for (size_t i = 0; i < a->mod->n_items; i++) {
    const LangItem *it = a->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_IMPL || it->name == NULL ||
        strcmp(it->name, "From") == 0) {
      continue;
    }
    int blanket = own_impl_is_blanket(it);
    if (!blanket &&
        !own_receiver_type_matches(it->as.methods.for_type, recv)) {
      continue;
    }
    int spec = blanket ? 0 : (it->n_generics == 0 ? 2 : 1);
    const LangItem *method = NULL;
    for (size_t m = 0; m < it->as.methods.n_methods; m++) {
      const LangItem *cand = it->as.methods.methods[m];
      if (cand != NULL && cand->kind == LANG_ITEM_FN &&
          cand->name != NULL && strcmp(cand->name, name) == 0) {
        method = cand;
        break;
      }
    }
    if (method == NULL) {
      for (size_t t = 0; t < a->mod->n_items; t++) {
        const LangItem *tr = a->mod->items[t];
        if (tr == NULL || tr->kind != LANG_ITEM_TRAIT ||
            tr->name == NULL || strcmp(tr->name, it->name) != 0) {
          continue;
        }
        for (size_t m = 0; m < tr->as.methods.n_methods; m++) {
          const LangItem *tm = tr->as.methods.methods[m];
          if (tm != NULL && tm->kind == LANG_ITEM_FN &&
              tm->name != NULL && strcmp(tm->name, name) == 0 &&
              tm->as.fn.body != NULL) {
            method = tm;
            break;
          }
        }
        break;
      }
    }
    if (method == NULL || spec < best_spec) {
      continue;
    }
    int is_mut = method->as.fn.n_params > 0 &&
                 method->as.fn.params != NULL &&
                 method->as.fn.params[0].name != NULL &&
                 strcmp(method->as.fn.params[0].name, "self") == 0 &&
                 method->as.fn.params[0].is_mut;
    best_spec = spec;
    best_mut = is_mut;
  }
  return best_mut;
}

static int own_name_is_guard_acquire(const char *n) {
  return n != NULL &&
         (strcmp(n, "mutex_guard_lock") == 0 ||
          strcmp(n, "rwlock_read_guard") == 0 ||
          strcmp(n, "rwlock_write_guard") == 0);
}

static int own_name_is_guard_access(const char *n) {
  return n != NULL &&
         (strcmp(n, "mutex_guard_get") == 0 ||
          strcmp(n, "mutex_guard_set") == 0 ||
          strcmp(n, "rwlock_guard_get") == 0 ||
          strcmp(n, "rwlock_guard_set") == 0);
}

static int own_name_is_guard_unlock(const char *n) {
  return n != NULL &&
         (strcmp(n, "mutex_guard_unlock") == 0 ||
          strcmp(n, "rwlock_guard_unlock") == 0);
}

static int own_expr_is_guard_acquire_call(const LangExpr *e) {
  return e != NULL && e->kind == LANG_EXPR_CALL &&
         e->as.call.callee != NULL &&
         e->as.call.callee->kind == LANG_EXPR_IDENT &&
         own_name_is_guard_acquire(e->as.call.callee->as.ident.name);
}

static int own_expr_is_guard_expr(Analysis *a, const LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  if (own_expr_is_guard_acquire_call(e)) {
    return 1;
  }
  const LangType *t = own_expr_static_type(a, e);
  return t != NULL && type_is_guard(t);
}

static VarInfo *own_guard_operand(Analysis *a, State *st, const LangExpr *arg,
                                  const char *op) {
  if (arg == NULL || arg->kind != LANG_EXPR_IDENT) {
    if (arg != NULL) {
      diag_at(a, "E0200", arg->span,
              "'%s' requires a guard local variable", op);
    }
    return NULL;
  }
  VarInfo *v = lookup_var(a, arg->as.ident.name);
  if (v == NULL || !type_is_guard(v->type)) {
    diag_at(a, "E0200", arg->span,
            "'%s' requires a guard local variable, found '%s'", op,
            arg->as.ident.name != NULL ? arg->as.ident.name : "?");
    return NULL;
  }
  VState *vs = state_get(st, v->id);
  if (vs == NULL) {
    return NULL;
  }
  if (vs->moved_may) {
    diag_at(a, "E0304", arg->span,
            vs->moved_must
                ? "linear guard '%s' is consumed more than once"
                : "linear guard '%s' may already have been consumed",
            v->name);
    return NULL;
  }
  if (!vs->init_must) {
    diag_at(a, "E0306", arg->span,
            vs->init_may ? "use of possibly-uninitialized guard '%s'"
                         : "use of uninitialized guard '%s'",
            v->name);
    return NULL;
  }
  return v;
}

static int own_type_field_index(const Analysis *a, const LangType *base,
                                const char *name, uint32_t *out_idx,
                                const LangType **out_type);
static int own_collect_field_path(Analysis *a, const LangExpr *raw,
                                  VarInfo **out_v, uint32_t *out_path,
                                  uint32_t *out_len, int *out_has_index,
                                  const LangType **out_leaf);
static int own_field_masks(const Analysis *a, const LangType *root_type,
                           const uint32_t *path, uint32_t len,
                           uint64_t *out_bit, uint64_t *out_anc,
                           uint64_t *out_sub, const LangType **out_type);
static int own_path_has_own_drop(const Analysis *a, const LangType *root,
                                 uint32_t *path, uint32_t len);

static ExprInfo analyze_expr_flags(Analysis *a, State *st, const LangExpr *e,
                                   int suppress_temp) {
  ExprInfo info = kEmptyExprInfo;
  if (e == NULL || st == NULL) {
    return info;
  }
  switch (e->kind) {
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_PATH:
      return info;
    case LANG_EXPR_IDENT: {
      VarInfo *v = lookup_var(a, e->as.ident.name);
      if (v != NULL) {
        if (type_is_guard(v->type)) {
          diag_at(a, "E0307", e->span,
                  "linear guard '%s' cannot be copied or used as a value",
                  v->name);
          return info;
        }
        return read_var_ident(a, st, v, e->span.offset, e->span);
      }
      return info;
    }
    case LANG_EXPR_UNARY: {
      switch (e->as.unary.op) {
        case LANG_UN_ADDR:
          return check_addr_expr(a, st, e, 0, suppress_temp);
        case LANG_UN_ADDR_MUT:
          return check_addr_expr(a, st, e, 1, suppress_temp);
        case LANG_UN_MUT:
          analyze_mut_borrow(a, st, e);
          return info;
        case LANG_UN_MOVE:
          if (own_expr_is_guard_expr(a, e->as.unary.operand)) {
            diag_at(a, "E0307", e->span,
                    "linear guard cannot be moved or discarded; use "
                    "mutex_guard_unlock/rwlock_guard_unlock or let scope "
                    "drop it");
            return info;
          }
          return consume_operand(a, st, e->as.unary.operand);
        case LANG_UN_DEREF: {
          (void)analyze_expr_flags(a, st, e->as.unary.operand, 0);
          return info;
        }
        case LANG_UN_NEG:
        case LANG_UN_NOT:
        case LANG_UN_BITNOT:
        default:
          (void)analyze_expr_flags(a, st, e->as.unary.operand, 0);
          return info;
      }
    }
    case LANG_EXPR_BINARY: {
      (void)analyze_expr_flags(a, st, e->as.binary.lhs, 0);
      if (e->as.binary.op == LANG_BIN_AND || e->as.binary.op == LANG_BIN_OR) {
        size_t boundary = a->n_vars;
        (void)state_ensure(st, boundary);
        State rhs;
        if (!state_clone(&rhs, st)) {
          return info;
        }
        (void)analyze_expr_flags(a, &rhs, e->as.binary.rhs, 0);
        state_merge_into(st, &rhs, boundary);
        state_free(&rhs);
      } else {
        (void)analyze_expr_flags(a, st, e->as.binary.rhs, 0);
      }
      return info;
    }
    case LANG_EXPR_ASSIGN: {
      const LangExpr *target = e->as.assign.target;
      const LangExpr *value = e->as.assign.value;
      if (target != NULL && target->kind == LANG_EXPR_IDENT) {
        VarInfo *tv0 = lookup_var(a, target->as.ident.name);
        if (tv0 != NULL && type_is_guard(tv0->type)) {
          diag_at(a, "E0307", target->span,
                  "linear guard '%s' cannot be reassigned; consume it with "
                  "mutex_guard_unlock/rwlock_guard_unlock",
                  tv0->name);
          return info;
        }
      }
      if (own_expr_is_guard_expr(a, value)) {
        diag_at(a, "E0307", value != NULL ? value->span : e->span,
                "linear guard cannot be copied or assigned");
        return info;
      }
      ExprInfo vi;
      memset(&vi, 0, sizeof(vi));
      vi.origin_id = -1;
      if (value != NULL) {
        if (value->kind == LANG_EXPR_UNARY &&
            value->as.unary.op == LANG_UN_MOVE) {
          vi = consume_operand(a, st, value->as.unary.operand);
        } else if (value->kind == LANG_EXPR_IDENT) {
          VarInfo *sv = lookup_var(a, value->as.ident.name);
          if (sv != NULL && !sv->is_copy) {
            vi = info_from_var(a, st, sv);
            consume_var(a, st, sv, value->span);
          } else {
            vi = analyze_expr_flags(a, st, value, 0);
          }
        } else if (value->kind == LANG_EXPR_FIELD ||
                   value->kind == LANG_EXPR_INDEX) {
          const LangType *vt = own_expr_static_type(a, value);
          if (vt != NULL && !type_is_copy(a, vt)) {
            vi = consume_operand(a, st, value);
          } else {
            vi = analyze_expr_flags(a, st, value, 0);
          }
        } else {
          vi = analyze_expr_flags(a, st, value, 0);
        }
      }
      if (target == NULL) {
        return info;
      }
      if (target->kind == LANG_EXPR_IDENT) {
        VarInfo *tv = lookup_var(a, target->as.ident.name);
        if (tv == NULL) {
          return info;
        }
        if (tv->is_drop_self) {
          diag_at(a, "E0200", target->span,
                  "cannot overwrite the drop receiver 'self'");
          return info;
        }
        if (tv->is_pattern_binding) {
          diag_at(a, "E0302", target->span,
                  "cannot assign to immutable pattern binding '%s'",
                  tv->name);
          return info;
        }
        VState *vs = state_get(st, tv->id);
        if (vs == NULL) {
          return info;
        }
        if (tv->is_view) {
          if (vi.is_view && vi.origin_kind == ORIGIN_LOCAL &&
              vi.origin_depth > tv->scope_depth) {
            diag_at(a, "E0305",
                    value != NULL ? value->span : target->span,
                    "view of local origin escaped into outer view '%s'",
                    tv->name);
          }
          vs->init_may = 1;
          vs->init_must = 1;
          vs->moved_may = 0;
          vs->moved_must = 0;
          if (vi.is_view) {
            vs->has_origin = 1;
            vs->origin_id = vi.origin_id;
            vs->origin_kind = vi.origin_kind;
            vs->origin_depth = vi.origin_depth;
            vs->creation_off =
                value != NULL ? value->span.offset : target->span.offset;
          } else {
            vs->has_origin = 0;
            vs->origin_id = -1;
            vs->origin_kind = ORIGIN_UNKNOWN;
            vs->origin_depth = 0;
            vs->creation_off = 0;
          }
          return info;
        }
        if (tv->is_linear && vs->init_may && !vs->moved_must) {
          diag_at(a, "E0303", tv->span,
                  "linear value '%s' is overwritten before being consumed",
                  tv->name);
        }
        check_mutate_conflict(a, st, tv, target->span.offset, target->span,
                              "cannot assign to");
        vs->init_may = 1;
        vs->init_must = 1;
        vs->moved_may = 0;
        vs->moved_must = 0;
        vs->moved_fields_may = 0;
        vs->moved_fields_must = 0;
        vs->moved_dynamic_may = 0;
        vs->moved_dynamic_must = 0;
        return info;
      }
      if (vi.is_view && vi.origin_kind == ORIGIN_LOCAL) {
        const LangExpr *root = target;
        while (root != NULL && (root->kind == LANG_EXPR_FIELD ||
                                root->kind == LANG_EXPR_INDEX)) {
          root = root->kind == LANG_EXPR_FIELD ? root->as.field.base
                                               : root->as.index.base;
        }
        if (root != NULL && root->kind == LANG_EXPR_IDENT) {
          VarInfo *rv = lookup_var(a, root->as.ident.name);
          if (rv != NULL && vi.origin_depth > rv->scope_depth) {
            diag_at(a, "E0305",
                    value != NULL ? value->span : target->span,
                    "view of local origin escaped into outer place '%s'",
                    rv->name);
          }
        }
      }
      if (!own_assign_local_path(a, st, target, target->span.offset)) {
        mutate_place(a, st, target, target->span.offset);
      }
      return info;
    }
    case LANG_EXPR_CALL: {
      const LangExpr *callee = e->as.call.callee;
      if (callee != NULL && callee->kind == LANG_EXPR_IDENT &&
          callee->as.ident.name != NULL &&
          find_fn_info(a, callee->as.ident.name) == NULL) {
        const char *gn = callee->as.ident.name;
        if (own_name_is_guard_acquire(gn)) {
          for (size_t gi = 0; gi < e->as.call.n_args; gi++) {
            if (e->as.call.args[gi] != NULL) {
              (void)analyze_expr_flags(a, st, e->as.call.args[gi], 0);
            }
          }
          return info;
        }
        if (own_name_is_guard_access(gn)) {
          if (e->as.call.n_args == 2) {
            VarInfo *gv =
                own_guard_operand(a, st, e->as.call.args[0], gn);
            if (gv != NULL && e->as.call.args[1] != NULL) {
              (void)analyze_expr_flags(a, st, e->as.call.args[1], 0);
            }
          }
          return info;
        }
        if (own_name_is_guard_unlock(gn)) {
          if (e->as.call.n_args == 1) {
            VarInfo *gv =
                own_guard_operand(a, st, e->as.call.args[0], gn);
            if (gv != NULL) {
              VState *gvs = state_get(st, gv->id);
              if (gvs != NULL) {
                gvs->moved_may = 1;
                gvs->moved_must = 1;
              }
            }
          }
          return info;
        }
      }
      if (callee != NULL && callee->kind == LANG_EXPR_FIELD &&
          callee->as.field.base != NULL &&
          own_expr_is_guard_expr(a, callee->as.field.base)) {
        diag_at(a, "E0307", callee->as.field.base->span,
                "linear guard cannot be used as a method receiver");
        return info;
      }
      const FnInfo *fi = NULL;
      size_t param_offset = 0;
      const LangItem *ctor_struct = NULL;
      const LangVariant *ctor_variant = NULL;
      if (callee != NULL && callee->kind == LANG_EXPR_IDENT &&
          callee->as.ident.name != NULL) {
        for (size_t ci = 0; ci < a->mod->n_items; ci++) {
          const LangItem *it = a->mod->items[ci];
          if (it != NULL && it->kind == LANG_ITEM_STRUCT &&
              it->name != NULL &&
              strcmp(it->name, callee->as.ident.name) == 0) {
            ctor_struct = it;
            break;
          }
        }
      } else if (callee != NULL && callee->kind == LANG_EXPR_PATH &&
                 callee->as.path.path.count >= 2 &&
                 callee->as.path.path.parts != NULL) {
        const LangNamePath *p = &callee->as.path.path;
        const char *en = p->parts[p->count - 2u];
        const char *vn = p->parts[p->count - 1u];
        for (size_t ci = 0; ci < a->mod->n_items; ci++) {
          const LangItem *it = a->mod->items[ci];
          if (it == NULL || it->kind != LANG_ITEM_ENUM || it->name == NULL ||
              en == NULL || strcmp(it->name, en) != 0) {
            continue;
          }
          for (size_t vi = 0; vi < it->as.enum_decl.n_variants; vi++) {
            const LangVariant *var = &it->as.enum_decl.variants[vi];
            if (var->name != NULL && vn != NULL &&
                strcmp(var->name, vn) == 0) {
              ctor_variant = var;
              break;
            }
          }
          break;
        }
      }
      if (callee != NULL && callee->kind == LANG_EXPR_IDENT) {
        const char *cname = callee->as.ident.name;
        if (find_fn_info(a, cname) != NULL) {
          /* User function shadows the built-in box/box_free names. */
        } else if (cname != NULL && strcmp(cname, "box") == 0 &&
                   e->as.call.n_args == 1) {
          const LangExpr *arg = e->as.call.args[0];
          if (own_expr_is_guard_expr(a, arg)) {
            diag_at(a, "E0307", arg->span,
                    "linear guard cannot be stored in Box");
            return info;
          }
          if (arg != NULL && arg->kind == LANG_EXPR_IDENT) {
            VarInfo *av = lookup_var(a, arg->as.ident.name);
            if (av != NULL && !av->is_copy) {
              (void)consume_operand(a, st, arg);
            } else {
              (void)analyze_expr_flags(a, st, arg, 0);
            }
          } else if (arg != NULL) {
            (void)analyze_expr_flags(a, st, arg, 0);
          }
          return info;
        }
        if (find_fn_info(a, cname) == NULL && cname != NULL &&
            strcmp(cname, "box_free") == 0 &&
            e->as.call.n_args == 1) {
          const LangExpr *arg = e->as.call.args[0];
          if (arg != NULL &&
              (arg->kind == LANG_EXPR_IDENT ||
               arg->kind == LANG_EXPR_FIELD ||
               arg->kind == LANG_EXPR_INDEX ||
               (arg->kind == LANG_EXPR_UNARY &&
                arg->as.unary.op == LANG_UN_DEREF))) {
            (void)consume_operand(a, st, arg);
          } else if (arg != NULL) {
            (void)analyze_expr_flags(a, st, arg, 0);
          }
          return info;
        }
        fi = find_fn_info(a, callee->as.ident.name);
      }
      const LangExpr *method_recv = NULL;
      if (callee != NULL && callee->kind == LANG_EXPR_FIELD) {
        method_recv = callee->as.field.base;
        if (own_method_receiver_is_mut(a, method_recv,
                                       callee->as.field.field)) {
          (void)check_borrow_operand(a, st, method_recv, method_recv->span,
                                     method_recv->span.offset, 1, 0);
        } else {
          (void)analyze_expr_flags(a, st, callee, 0);
        }
      } else if (fi == NULL && callee != NULL) {
        (void)analyze_expr_flags(a, st, callee, 0);
      }
      if (callee != NULL && callee->kind == LANG_EXPR_FIELD) {
        fi = find_fn_info(a, callee->as.field.field);
        if (fi != NULL && fi->n_params > 0 && fi->params != NULL &&
            fi->params[0].name != NULL &&
            strcmp(fi->params[0].name, "self") == 0) {
          param_offset = 1;
        }
      }
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        const LangExpr *arg = e->as.call.args[i];
        if (arg == NULL) {
          continue;
        }
        if (own_expr_is_guard_expr(a, arg)) {
          diag_at(a, "E0307", arg->span,
                  "linear guard cannot escape through a function call");
          continue;
        }
        const LangParam *param =
            (fi != NULL && i + param_offset < fi->n_params)
                ? &fi->params[i + param_offset]
                : NULL;
        int param_move = param != NULL && param->is_move;
        int param_mut = param != NULL && param->is_mut;
        const LangType *ctor_field_type = NULL;
        if (ctor_struct != NULL &&
            i < ctor_struct->as.struct_decl.n_fields) {
          ctor_field_type = ctor_struct->as.struct_decl.fields[i].type;
        } else if (ctor_variant != NULL && i < ctor_variant->n_payload) {
          ctor_field_type = ctor_variant->payload[i];
        }
        if (ctor_field_type != NULL) {
          (void)own_reject_unmoved_drop_aggregate_arg(a, arg,
                                                      ctor_field_type);
        }
        int arg_is_place =
            arg->kind == LANG_EXPR_IDENT || arg->kind == LANG_EXPR_FIELD ||
            arg->kind == LANG_EXPR_INDEX ||
            (arg->kind == LANG_EXPR_UNARY &&
             arg->as.unary.op == LANG_UN_DEREF);
        if (param != NULL && !param_move && !arg_is_place &&
            own_type_needs_drop(a, arg->type, 0u)) {
          diag_at(a, "E0200", arg->span,
                  "temporary drop value cannot be passed to a borrowed "
                  "parameter; bind it to a local or use a move parameter");
          continue;
        }
        if (arg->kind == LANG_EXPR_UNARY &&
            arg->as.unary.op == LANG_UN_MOVE) {
          (void)consume_operand(a, st, arg->as.unary.operand);
        } else if (arg->kind == LANG_EXPR_UNARY &&
                   arg->as.unary.op == LANG_UN_MUT) {
          analyze_mut_borrow(a, st, arg);
        } else if (param_move) {
          if (arg->kind == LANG_EXPR_IDENT ||
              arg->kind == LANG_EXPR_FIELD ||
              arg->kind == LANG_EXPR_INDEX ||
              (arg->kind == LANG_EXPR_UNARY &&
               arg->as.unary.op == LANG_UN_DEREF)) {
            (void)consume_operand(a, st, arg);
          } else {
            (void)analyze_expr_flags(a, st, arg, 0);
          }
        } else if (param_mut && arg->kind == LANG_EXPR_IDENT) {
          /* Plain identifier passed to a `mut` parameter: treat as an
           * exclusive borrow of the caller's place. */
          (void)check_borrow_operand(a, st, arg, arg->span, arg->span.offset,
                                     1, 0);
        } else if (arg->kind == LANG_EXPR_IDENT) {
          VarInfo *av = lookup_var(a, arg->as.ident.name);
          if (av != NULL) {
            (void)read_var_ident(a, st, av, arg->span.offset, arg->span);
          }
        } else {
          (void)analyze_expr_flags(a, st, arg, 0);
        }
      }
      if (fi != NULL && fi->ret != NULL && fi->ret->is_view) {
        info.is_view = 1;
        info.view_mut = fi->ret->view_mut;
        info.origin_id = -1;
        info.origin_kind = ORIGIN_EXTERNAL;
      }
      return info;
    }
    case LANG_EXPR_INDEX: {
      VarInfo *rv = NULL;
      uint32_t path[OWN_MAX_FIELD_DEPTH];
      uint32_t plen = 0;
      int has_index = 0;
      const LangType *leaf = NULL;
      int local = own_collect_field_path(a, e, &rv, path, &plen,
                                         &has_index, &leaf);
      if (local && rv != NULL && !rv->is_view &&
          own_type_needs_drop(a, rv->type, 0u)) {
        VState *vs = state_get(st, rv->id);
        if (vs != NULL) {
          if (vs->moved_may) {
            diag_at(a, "E0301", e->span,
                    vs->moved_must ? "use of moved value '%s'"
                                   : "use of possibly-moved value '%s'",
                    rv->name);
            return info;
          }
          if (!vs->init_must) {
            diag_at(a, "E0306", e->span,
                    vs->init_may
                        ? "use of possibly-uninitialized value '%s'"
                        : "use of uninitialized value '%s'",
                    rv->name);
            return info;
          }
          if (vs->moved_dynamic_may) {
            diag_at(a, "E0301", e->span,
                    "use of partially-moved array '%s'", rv->name);
            return info;
          }
          if (has_index) {
            if (vs->moved_fields_may != 0) {
              diag_at(a, "E0301", e->span,
                      "use of partially-moved array '%s' with a non-constant "
                      "index",
                      rv->name);
              return info;
            }
          } else if (plen > 0) {
            uint64_t bit = 0, anc = 0, sub = 0;
            int mrc = own_field_masks(a, rv->type, path, plen, &bit, &anc,
                                      &sub, NULL);
            if (mrc < 0) {
              diag_at(a, "E0200", e->span,
                      "aggregate '%s' has too many nested fields for partial "
                      "move tracking",
                      rv->name);
              return info;
            }
            if (mrc > 0 && (vs->moved_fields_may & (anc | sub))) {
              diag_at(a, "E0301", e->span,
                      "use of moved field of '%s'", rv->name);
              return info;
            }
          }
          check_read_conflict(a, st, rv, e->span.offset, e->span,
                              "cannot read");
        }
      }
      (void)analyze_expr_flags(a, st, e->as.index.base, 0);
      (void)analyze_expr_flags(a, st, e->as.index.index, 0);
      return info;
    }
    case LANG_EXPR_FIELD: {
      if (own_expr_is_guard_expr(a, e->as.field.base)) {
        diag_at(a, "E0307", e->span,
                "linear guard value has no accessible fields");
        return info;
      }
      VarInfo *fv = NULL;
      uint32_t fpath[OWN_MAX_FIELD_DEPTH];
      uint32_t flen = 0;
      int fhas_index = 0;
      const LangType *fleaf = NULL;
      int flocal = own_collect_field_path(a, e, &fv, fpath, &flen,
                                          &fhas_index, &fleaf);
      if (flocal && fv != NULL && !fv->is_view && !fhas_index && flen > 0 &&
          own_type_needs_drop(a, fv->type, 0u)) {
        VState *vs = state_get(st, fv->id);
        if (vs != NULL) {
          if (vs->moved_may) {
            diag_at(a, "E0301", e->span,
                    vs->moved_must ? "use of moved value '%s'"
                                   : "use of possibly-moved value '%s'",
                    fv->name);
            return info;
          }
          if (!vs->init_must) {
            diag_at(a, "E0306", e->span,
                    vs->init_may
                        ? "use of possibly-uninitialized value '%s'"
                        : "use of uninitialized value '%s'",
                    fv->name);
            return info;
          }
          if (vs->moved_dynamic_may) {
            diag_at(a, "E0301", e->span,
                    "use of partially-moved value '%s'", fv->name);
            return info;
          }
          uint64_t bit = 0, anc = 0, sub = 0;
          int mrc = own_field_masks(a, fv->type, fpath, flen, &bit, &anc,
                                    &sub, NULL);
          if (mrc < 0) {
            diag_at(a, "E0200", e->span,
                    "aggregate '%s' has too many nested fields for partial "
                    "move tracking",
                    fv->name);
            return info;
          }
          if (mrc > 0 && (vs->moved_fields_may & (anc | sub))) {
            diag_at(a, "E0301", e->span,
                    "use of moved field of '%s'", fv->name);
            return info;
          }
          check_read_conflict(a, st, fv, e->span.offset, e->span,
                              "cannot read");
          return info;
        }
      }
      (void)analyze_expr_flags(a, st, e->as.field.base, 0);
      return info;
    }
    case LANG_EXPR_ARRAY: {
      for (size_t i = 0; i < e->as.array.count; i++) {
        const LangExpr *el = e->as.array.elems[i];
        if (el != NULL && own_expr_is_place(el) &&
            !(el->kind == LANG_EXPR_UNARY &&
              el->as.unary.op == LANG_UN_MOVE)) {
          const LangType *et = own_expr_static_type(a, el);
          (void)own_reject_unmoved_drop_aggregate_arg(a, el, et);
        }
        (void)analyze_expr_flags(a, st, el, 0);
      }
      return info;
    }
    case LANG_EXPR_TUPLE: {
      LangType **elems = NULL;
      size_t nelems = 0;
      (void)lang_tuple_type_elements(e->type, &elems, &nelems);
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        const LangExpr *el = e->as.tuple.elems[i];
        const LangType *et = elems != NULL && i < nelems
                                 ? elems[i]
                                 : own_expr_static_type(a, el);
        if (el != NULL && own_expr_is_place(el) &&
            !(el->kind == LANG_EXPR_UNARY &&
              el->as.unary.op == LANG_UN_MOVE)) {
          (void)own_reject_unmoved_drop_aggregate_arg(a, el, et);
        }
        (void)analyze_expr_flags(a, st, el, 0);
      }
      return info;
    }
    case LANG_EXPR_BLOCK: {
      int reach = 1;
      analyze_block_forward(a, st, e->as.block.block, 1, &reach);
      (void)reach;
      return info;
    }
    case LANG_EXPR_CAST:
      (void)analyze_expr_flags(a, st, e->as.cast.operand, 0);
      return info;
    case LANG_EXPR_TRY:
      (void)analyze_expr_flags(a, st, e->as.try_expr.operand, 0);
      return info;
    case LANG_EXPR_COALESCE:
      (void)analyze_expr_flags(a, st, e->as.coalesce.lhs, 0);
      (void)analyze_expr_flags(a, st, e->as.coalesce.rhs, 0);
      return info;
    case LANG_EXPR_SPAWN:
      (void)analyze_expr_flags(a, st, e->as.spawn.delay, 0);
      (void)analyze_expr_flags(a, st, e->as.spawn.call, 0);
      return info;
    case LANG_EXPR_TIMER:
      (void)analyze_expr_flags(a, st, e->as.timer.call, 0);
      return info;
  }
  return info;
}

/* ------------------------------------------------------------------ */
/* Statement analysis                                                 */
/* ------------------------------------------------------------------ */

static void add_defer(Analysis *a, const LangStmt *st) {
  DeferEntry *grown = (DeferEntry *)own_realloc_array(
      a->defers, &a->cap_defers, a->n_defers + 1u, sizeof(DeferEntry));
  if (grown == NULL) {
    return;
  }
  a->defers = grown;
  DeferEntry *d = &a->defers[a->n_defers++];
  d->body = st->as.defer_stmt.body;
  d->scope_depth = a->depth;
  d->is_errdefer = st->as.defer_stmt.is_errdefer;
  d->span = st->span;
}

static void check_linear_exit(Analysis *a, State *st, int depth,
                              int all_deeper, LangSpan span) {
  (void)span;
  for (size_t i = 0; i < a->n_vars; i++) {
    VarInfo *v = a->vars[i];
    if (v == NULL || !v->active || !v->is_linear ||
        type_is_guard(v->type)) {
      continue;
    }
    if (all_deeper) {
      if (v->scope_depth < depth) {
        continue;
      }
    } else if (v->scope_depth != depth) {
      continue;
    }
    VState *vs = state_get(st, v->id);
    if (vs == NULL) {
      continue;
    }
    if (!vs->init_may && !vs->moved_may) {
      continue;
    }
    if (!vs->moved_must) {
      diag_at(a, "E0303", v->span,
              "linear value '%s' is not consumed on every exit path",
              v->name);
    }
  }
}

static void run_defers_for_exit(Analysis *a, State *st, int min_depth) {
  if (a->executing_defer > 0) {
    return;
  }
  /* Execute in reverse declaration order; non-destructive pop (the lexical
   * scope cleanup restores the defer stack). */
  for (size_t i = a->n_defers; i > 0; i--) {
    DeferEntry d = a->defers[i - 1u];
    if (d.scope_depth < min_depth) {
      continue;
    }
    if (d.is_errdefer) {
      continue;
    }
    if (d.body == NULL) {
      continue;
    }
    a->executing_defer++;
    int reach = 1;
    analyze_block_forward(a, st, d.body, 1, &reach);
    a->executing_defer--;
  }
}

static void analyze_block_forward(Analysis *a, State *st, const LangBlock *blk,
                                  int new_scope, int *out_reachable) {
  int reach = 1;
  if (blk == NULL) {
    if (out_reachable != NULL) {
      *out_reachable = 1;
    }
    return;
  }
  size_t bind_mark = a->n_binds;
  size_t defer_mark = a->n_defers;
  if (new_scope) {
    a->depth++;
  }
  for (size_t i = 0; i < blk->count && reach; i++) {
    analyze_stmt_into(a, st, blk->stmts[i], &reach);
  }
  if (reach) {
    run_defers_for_exit(a, st, a->depth);
    check_linear_exit(a, st, a->depth, 0, blk->span);
  }
  pop_binds_to(a, bind_mark);
  if (a->n_defers > defer_mark) {
    a->n_defers = defer_mark;
  }
  if (new_scope && a->depth > 0) {
    a->depth--;
  }
  if (out_reachable != NULL) {
    *out_reachable = reach;
  }
}


/* ------------------------------------------------------------------ */
/* Full statement analysis (reachability-aware)                       */
/* ------------------------------------------------------------------ */

static int analyze_if(Analysis *a, State *st, const LangStmt *st_if);

static int analyze_if(Analysis *a, State *st, const LangStmt *stm) {
  const LangStmt *ifs = stm;
  size_t boundary = a->n_vars;
  (void)state_ensure(st, boundary);
  uint32_t saved_end = a->cur_stmt_end;
  if (ifs->as.if_stmt.cond != NULL) {
    a->cur_stmt_end =
        ifs->as.if_stmt.cond->span.offset +
        ifs->as.if_stmt.cond->span.length;
    (void)analyze_expr(a, st, ifs->as.if_stmt.cond);
  }
  a->cur_stmt_end = saved_end;
  State then_s;
  if (!state_clone(&then_s, st)) {
    return 1;
  }
  int then_r = 1;
  analyze_block_forward(a, &then_s, ifs->as.if_stmt.then_block, 1, &then_r);

  State else_s;
  if (!state_clone(&else_s, st)) {
    state_free(&then_s);
    return 1;
  }
  int else_r = 1;
  if (ifs->as.if_stmt.else_if != NULL) {
    else_r = analyze_if(a, &else_s, ifs->as.if_stmt.else_if);
  } else if (ifs->as.if_stmt.else_block != NULL) {
    analyze_block_forward(a, &else_s, ifs->as.if_stmt.else_block, 1, &else_r);
  }
  int reach = 1;
  if (then_r && else_r) {
    state_merge_into(&then_s, &else_s, boundary);
    state_free(&else_s);
    state_free(st);
    *st = then_s;
  } else if (then_r) {
    state_trim(&then_s, boundary);
    state_free(&else_s);
    state_free(st);
    *st = then_s;
  } else if (else_r) {
    state_trim(&else_s, boundary);
    state_free(&then_s);
    state_free(st);
    *st = else_s;
  } else {
    state_free(&then_s);
    state_free(&else_s);
    state_free(st);
    state_init(st);
    (void)state_ensure(st, boundary);
    reach = 0;
  }
  return reach;
}

static void append_loop_state(State **arr, size_t *n, size_t *cap,
                              const State *st) {
  State *grown = (State *)own_realloc_array(*arr, cap, *n + 1u, sizeof(State));
  if (grown == NULL) {
    return;
  }
  *arr = grown;
  State *slot = &grown[*n];
  if (state_clone(slot, st)) {
    (*n)++;
  }
}

static void free_loop_states(State *arr, size_t n) {
  for (size_t i = 0; i < n; i++) {
    state_free(&arr[i]);
  }
}

static void loop_ctx_push(Analysis *a, int target_depth, LoopCtx **out) {
  LoopCtx *grown = (LoopCtx *)own_realloc_array(
      a->loops, &a->cap_loops, a->n_loops + 1u, sizeof(LoopCtx));
  if (grown == NULL) {
    *out = NULL;
    return;
  }
  a->loops = grown;
  LoopCtx *lc = &a->loops[a->n_loops++];
  memset(lc, 0, sizeof(*lc));
  lc->target_depth = target_depth;
  *out = lc;
}

static void loop_ctx_pop(Analysis *a, LoopCtx *lc) {
  if (lc == NULL) {
    return;
  }
  free_loop_states(lc->breaks, lc->n_breaks);
  free(lc->breaks);
  free_loop_states(lc->conts, lc->n_conts);
  free(lc->conts);
  if (a->n_loops > 0) {
    a->n_loops--;
  }
}

static void merge_list_into(Analysis *a, State *acc, int *have_acc, State *arr,
                            size_t n, size_t boundary) {
  for (size_t i = 0; i < n; i++) {
    if (!*have_acc) {
      if (state_clone(acc, &arr[i])) {
        state_trim(acc, boundary);
        *have_acc = 1;
      }
    } else {
      state_merge_into(acc, &arr[i], boundary);
    }
  }
  (void)a;
}

/* Analyze body once for a loop iteration; record break/continue states. */
static int loop_iteration(Analysis *a, State *cur, const LangBlock *body,
                          LoopCtx *lc, size_t boundary, int declare_for_var,
                          const LangStmt *for_stmt, State *out_body_end) {
  size_t bind_mark = a->n_binds;
  size_t defer_mark = a->n_defers;
  size_t n_vars_mark = a->n_vars;
  if (declare_for_var && for_stmt != NULL) {
    a->depth++;
    LangType *vt = NULL; /* loop element is treated as a Copy value */
    VarInfo *fv = add_var(a, for_stmt->as.for_stmt.var,
                          for_stmt->as.for_stmt.var_span, vt, 0, 1, 0, 0, 1,
                          0, for_stmt->as.for_stmt.var_span.offset);
    if (fv != NULL) {
      push_bind(a, fv->name, fv);
      (void)state_ensure(cur, (size_t)fv->id + 1u);
      VState *vs = state_get(cur, fv->id);
      if (vs != NULL) {
        vs->init_may = 1;
        vs->init_must = 1;
        vs->origin_id = -1;
      }
    }
  }
  State body_s;
  if (!state_clone(&body_s, cur)) {
    if (declare_for_var) {
      pop_binds_to(a, bind_mark);
      if (a->depth > 0) {
        a->depth--;
      }
    }
    return 0;
  }
  int reach = 1;
  if (declare_for_var) {
    /* For-loop body shares the loop variable scope. */
    analyze_block_forward(a, &body_s, body, 0, &reach);
  } else {
    analyze_block_forward(a, &body_s, body, 1, &reach);
  }
  if (out_body_end != NULL) {
    state_free(out_body_end);
    if (reach) {
      if (!state_clone(out_body_end, &body_s)) {
        state_init(out_body_end);
      }
    } else {
      state_init(out_body_end);
    }
  }
  state_free(&body_s);
  pop_binds_to(a, bind_mark);
  if (a->n_defers > defer_mark) {
    a->n_defers = defer_mark;
  }
  if (declare_for_var && a->depth > 0) {
    a->depth--;
  }
  /* Discard loop-local vars from state? caller handles trimming. */
  (void)n_vars_mark;
  (void)lc;
  (void)boundary;
  return reach;
}

static int analyze_while_loop(Analysis *a, State *st, const LangStmt *st_loop,
                              int is_while, int is_for) {
  const LangBlock *body = NULL;
  if (is_while) {
    body = st_loop->as.while_stmt.body;
  } else if (is_for) {
    body = st_loop->as.for_stmt.body;
  } else {
    body = st_loop->as.loop_stmt.body;
  }
  if (is_while && st_loop->as.while_stmt.cond != NULL) {
    uint32_t saved = a->cur_stmt_end;
    a->cur_stmt_end = st_loop->as.while_stmt.cond->span.offset +
                      st_loop->as.while_stmt.cond->span.length;
    (void)analyze_expr(a, st, st_loop->as.while_stmt.cond);
    a->cur_stmt_end = saved;
  }
  if (is_for && st_loop->as.for_stmt.iter != NULL) {
    uint32_t saved = a->cur_stmt_end;
    a->cur_stmt_end = st_loop->as.for_stmt.iter->span.offset +
                      st_loop->as.for_stmt.iter->span.length;
    (void)analyze_expr(a, st, st_loop->as.for_stmt.iter);
    a->cur_stmt_end = saved;
  }
  size_t boundary = a->n_vars;
  (void)state_ensure(st, boundary);
  State cur;
  if (!state_clone(&cur, st)) {
    return 1;
  }
  int target_depth = a->depth + 1;
  LoopCtx *lc = NULL;
  loop_ctx_push(a, target_depth, &lc);
  if (lc == NULL) {
    state_free(&cur);
    return 1;
  }
  State body_end;
  state_init(&body_end);
  State next;
  state_init(&next);
  for (int iter = 0; iter < LANG_OWN_MAX_LOOP_ITERS; iter++) {
    /* Reset recorded exits for this iteration. */
    free_loop_states(lc->breaks, lc->n_breaks);
    lc->n_breaks = 0;
    free_loop_states(lc->conts, lc->n_conts);
    lc->n_conts = 0;
    state_free(&body_end);
    state_init(&body_end);
    (void)loop_iteration(a, &cur, body, lc, boundary, is_for, st_loop,
                         &body_end);
    int back_any = (body_end.count > 0) || lc->n_conts > 0;
    state_free(&next);
    if (!state_clone(&next, &cur)) {
      break;
    }
    if (body_end.count > 0) {
      state_merge_into(&next, &body_end, boundary);
    }
    for (size_t i = 0; i < lc->n_conts; i++) {
      state_merge_into(&next, &lc->conts[i], boundary);
    }
    state_trim(&next, boundary);
    if (!back_any || state_equal_prefix(&cur, &next, boundary)) {
      state_free(&next);
      state_init(&next);
      break;
    }
    state_free(&cur);
    cur = next;
    state_init(&next);
  }
  state_free(&body_end);
  state_free(&next);

  int reach = 1;
  if (is_while || is_for) {
    /* zero-iteration path exists */
    State exit_s;
    if (!state_clone(&exit_s, &cur)) {
      return 1;
    }
    int have = 1;
    merge_list_into(a, &exit_s, &have, lc->breaks, lc->n_breaks, boundary);
    state_trim(&exit_s, boundary);
    state_free(st);
    *st = exit_s;
    reach = 1;
  } else {
    if (lc->n_breaks == 0) {
      state_free(&cur);
      state_free(st);
      state_init(st);
      (void)state_ensure(st, boundary);
      reach = 0;
    } else {
      State exit_s;
      state_init(&exit_s);
      int have = 0;
      merge_list_into(a, &exit_s, &have, lc->breaks, lc->n_breaks, boundary);
      state_trim(&exit_s, boundary);
      state_free(st);
      *st = exit_s;
      reach = have ? 1 : 0;
    }
  }
  state_free(&cur);
  loop_ctx_pop(a, lc);
  return reach;
}

static int analyze_match(Analysis *a, State *st, const LangStmt *stm) {
  const LangStmt *ms = stm;
  size_t boundary = a->n_vars;
  (void)state_ensure(st, boundary);
  LangType *scrut_type = NULL;
  if (ms->as.match_stmt.scrutinee != NULL) {
    scrut_type = expr_static_type(a, ms->as.match_stmt.scrutinee);
    uint32_t saved = a->cur_stmt_end;
    a->cur_stmt_end = ms->as.match_stmt.scrutinee->span.offset +
                      ms->as.match_stmt.scrutinee->span.length;
    if (scrut_type != NULL && own_type_needs_drop(a, scrut_type, 0u)) {
      const LangExpr *se = own_strip_move(ms->as.match_stmt.scrutinee);
      if (se != NULL &&
          (se->kind == LANG_EXPR_FIELD || se->kind == LANG_EXPR_INDEX ||
           (se->kind == LANG_EXPR_UNARY &&
            se->as.unary.op == LANG_UN_DEREF))) {
        diag_at(a, "E0200", se->span,
                "matching a drop-typed field or element by value is not "
                "supported; match the whole value");
      } else if (ms->as.match_stmt.scrutinee->kind == LANG_EXPR_IDENT) {
        (void)consume_operand(a, st, ms->as.match_stmt.scrutinee);
      } else {
        (void)analyze_expr(a, st, ms->as.match_stmt.scrutinee);
      }
    } else {
      (void)analyze_expr(a, st, ms->as.match_stmt.scrutinee);
    }
    a->cur_stmt_end = saved;
  }
  if (ms->as.match_stmt.n_arms == 0) {
    return 1;
  }
  State acc;
  state_init(&acc);
  int have = 0;
  for (size_t i = 0; i < ms->as.match_stmt.n_arms; i++) {
    const LangMatchArm *arm = &ms->as.match_stmt.arms[i];
    State arm_s;
    if (!state_clone(&arm_s, st)) {
      continue;
    }
    size_t bind_mark = a->n_binds;
    a->depth++;
    pattern_bindings(a, &arm_s, &arm->pattern, scrut_type);
    if (arm->guard != NULL) {
      uint32_t saved = a->cur_stmt_end;
      a->cur_stmt_end =
          arm->guard->span.offset + arm->guard->span.length;
      (void)analyze_expr(a, &arm_s, arm->guard);
      a->cur_stmt_end = saved;
    }
    int arm_r = 1;
    if (arm->block != NULL) {
      analyze_block_forward(a, &arm_s, arm->block, 1, &arm_r);
    } else if (arm->expr != NULL) {
      uint32_t saved = a->cur_stmt_end;
      a->cur_stmt_end = arm->expr->span.offset + arm->expr->span.length;
      (void)analyze_expr(a, &arm_s, arm->expr);
      a->cur_stmt_end = saved;
      arm_r = 1;
    }
    if (arm_r) {
      check_linear_exit(a, &arm_s, a->depth, 0, arm->span);
    }
    pop_binds_to(a, bind_mark);
    if (a->depth > 0) {
      a->depth--;
    }
    /* Pattern bindings are trimmed before merging arm states. */
    if (arm_r) {
      state_trim(&arm_s, boundary);
      if (!have) {
        acc = arm_s;
        state_init(&arm_s);
        have = 1;
      } else {
        state_merge_into(&acc, &arm_s, boundary);
      }
    }
    state_free(&arm_s);
  }
  if (have) {
    state_free(st);
    *st = acc;
    return 1;
  }
  state_free(&acc);
  state_free(st);
  state_init(st);
  (void)state_ensure(st, boundary);
  return 0;
}

static void analyze_stmt_into(Analysis *a, State *st, const LangStmt *stm,
                              int *reachable) {
  if (stm == NULL) {
    return;
  }
  if (reachable != NULL && !*reachable) {
    return;
  }
  uint32_t saved_end = a->cur_stmt_end;
  a->cur_stmt_end = stm->span.offset + stm->span.length;
  int reach = 1;
  switch (stm->kind) {
    case LANG_STMT_LOCAL: {
      const LangStmt *ls = stm;
      LangType *ty = ls->as.local.type;
      int is_view = ty != NULL && ty->is_view;
      int target_linear = type_is_linear(a, ty);
      int target_copy = type_is_copy(a, ty);
      ExprInfo vi;
      memset(&vi, 0, sizeof(vi));
      vi.origin_id = -1;
      const LangExpr *init = ls->as.local.init;
      int guard_decl = type_is_guard(ty);
      if (init != NULL && guard_decl &&
          !own_expr_is_guard_acquire_call(init)) {
        diag_at(a, "E0307", init->span,
                "linear guard '%s' must be initialized directly by a guard "
                "acquisition call",
                ls->as.local.name != NULL ? ls->as.local.name : "?");
      } else if (init != NULL) {
        if (init->kind == LANG_EXPR_UNARY &&
            init->as.unary.op == LANG_UN_MOVE) {
          vi = consume_operand(a, st, init->as.unary.operand);
        } else if (init->kind == LANG_EXPR_IDENT) {
          VarInfo *sv = lookup_var(a, init->as.ident.name);
          if (sv != NULL && !sv->is_copy) {
            vi = info_from_var(a, st, sv);
            consume_var(a, st, sv, init->span);
          } else if (sv != NULL) {
            vi = read_var_ident(a, st, sv, init->span.offset, init->span);
          }
        } else if ((init->kind == LANG_EXPR_FIELD ||
                    init->kind == LANG_EXPR_INDEX) &&
                   own_expr_static_type(a, init) != NULL &&
                   !type_is_copy(a, own_expr_static_type(a, init))) {
          vi = consume_operand(a, st, init);
        } else if (is_view && init->kind == LANG_EXPR_UNARY &&
                   (init->as.unary.op == LANG_UN_ADDR ||
                    init->as.unary.op == LANG_UN_ADDR_MUT)) {
          vi = analyze_expr_flags(a, st, init, 1);
        } else {
          vi = analyze_expr_flags(a, st, init, 0);
        }
      }
      VarInfo *v = add_var(a, ls->as.local.name, ls->as.local.name_span, ty,
                           target_linear, target_copy, is_view,
                           ty != NULL ? ty->view_mut : 0, 1, 0,
                           ls->as.local.name_span.offset);
      if (v != NULL) {
        /* View escape when initialized in outer scope from an inner origin
         * isn't possible for a local declared now (origin must be in scope);
         * still check temporary/local origin-depth semantics below. */
        push_bind(a, v->name, v);
        (void)state_ensure(st, (size_t)v->id + 1u);
        VState *vs = state_get(st, v->id);
        if (vs != NULL) {
          memset(vs, 0, sizeof(*vs));
          vs->origin_id = -1;
          if (init != NULL) {
            vs->init_may = 1;
            vs->init_must = 1;
          }
          if (v->is_view && init != NULL) {
            vs->has_origin = 1;
            vs->origin_id = vi.origin_id;
            vs->origin_kind = vi.origin_kind;
            vs->origin_depth = vi.origin_depth;
            vs->creation_off = init->span.offset;
            if (vi.is_view && vi.origin_kind == ORIGIN_LOCAL &&
                vi.origin_id < 0) {
              diag_at(a, "E0305", init->span,
                      "view '%s' borrows a temporary value", v->name);
            } else if (vi.is_view && vi.origin_kind == ORIGIN_LOCAL &&
                       vi.origin_depth > v->scope_depth) {
              diag_at(a, "E0305", init->span,
                      "view of local origin escaped into outer view '%s'",
                      v->name);
            }
          }
        }
      }
      reach = 1;
      break;
    }
    case LANG_STMT_EXPR:
      if (own_expr_is_guard_expr(a, stm->as.expr_stmt.expr)) {
        diag_at(a, "E0307", stm->as.expr_stmt.expr->span,
                "guard result must be bound to a local variable");
      } else {
        (void)analyze_expr(a, st, stm->as.expr_stmt.expr);
      }
      reach = 1;
      break;
    case LANG_STMT_IF:
      reach = analyze_if(a, st, stm);
      break;
    case LANG_STMT_WHILE:
      reach = analyze_while_loop(a, st, stm, 1, 0);
      break;
    case LANG_STMT_FOR:
      reach = analyze_while_loop(a, st, stm, 0, 1);
      break;
    case LANG_STMT_LOOP:
      reach = analyze_while_loop(a, st, stm, 0, 0);
      break;
    case LANG_STMT_RETURN: {
      const LangExpr *val = stm->as.return_stmt.value;
      ExprInfo vi;
      memset(&vi, 0, sizeof(vi));
      vi.origin_id = -1;
      if (val != NULL && own_expr_is_guard_expr(a, val)) {
        diag_at(a, "E0307", val->span,
                "linear guard value cannot escape through return; consume it "
                "before returning");
      } else if (val != NULL) {
        if (val->kind == LANG_EXPR_UNARY &&
            val->as.unary.op == LANG_UN_MOVE) {
          vi = consume_operand(a, st, val->as.unary.operand);
        } else if (val->kind == LANG_EXPR_IDENT) {
          VarInfo *sv = lookup_var(a, val->as.ident.name);
          if (sv != NULL) {
            if (!sv->is_copy) {
              vi = info_from_var(a, st, sv);
              consume_var(a, st, sv, val->span);
            } else {
              vi = read_var_ident(a, st, sv, val->span.offset, val->span);
            }
          }
        } else if ((val->kind == LANG_EXPR_FIELD ||
                    val->kind == LANG_EXPR_INDEX) &&
                   own_expr_static_type(a, val) != NULL &&
                   !type_is_copy(a, own_expr_static_type(a, val))) {
          vi = consume_operand(a, st, val);
        } else {
          vi = analyze_expr(a, st, val);
        }
        if (vi.is_view) {
          int escape = 0;
          if (vi.origin_kind == ORIGIN_LOCAL) {
            escape = 1;
          } else if (vi.origin_id >= 0 &&
                     (size_t)vi.origin_id < a->n_vars &&
                     a->vars[vi.origin_id] != NULL &&
                     !a->vars[vi.origin_id]->is_param) {
            escape = 1;
          }
          if (escape) {
            const char *oname = "local";
            if (vi.origin_id >= 0 && (size_t)vi.origin_id < a->n_vars &&
                a->vars[vi.origin_id] != NULL &&
                a->vars[vi.origin_id]->name != NULL) {
              oname = a->vars[vi.origin_id]->name;
            }
            diag_at(a, "E0305", val->span,
                    "returned view escapes its origin '%s'", oname);
          }
        }
      }
      if (a->executing_defer == 0) {
        run_defers_for_exit(a, st, 1);
        check_linear_exit(a, st, 1, 1, stm->span);
      }
      reach = 0;
      break;
    }
    case LANG_STMT_BREAK:
    case LANG_STMT_CONTINUE: {
      if (a->executing_defer == 0 && a->n_loops > 0) {
        LoopCtx *lc = &a->loops[a->n_loops - 1u];
        run_defers_for_exit(a, st, lc->target_depth);
        check_linear_exit(a, st, lc->target_depth, 1, stm->span);
        if (stm->kind == LANG_STMT_BREAK) {
          append_loop_state(&lc->breaks, &lc->n_breaks, &lc->cap_breaks, st);
        } else {
          append_loop_state(&lc->conts, &lc->n_conts, &lc->cap_conts, st);
        }
      }
      reach = 0;
      break;
    }
    case LANG_STMT_DEFER:
      add_defer(a, stm);
      reach = 1;
      break;
    case LANG_STMT_UNCHECKED: {
      const LangExpr *req = stm->as.unchecked_stmt.requires;
      if (req != NULL) {
        uint32_t saved = a->cur_stmt_end;
        a->cur_stmt_end = req->span.offset + req->span.length;
        (void)analyze_expr(a, st, req);
        a->cur_stmt_end = saved;
      }
      analyze_block_forward(a, st, stm->as.unchecked_stmt.body, 1, &reach);
      reach = 1;
      break;
    }
    case LANG_STMT_SCOPE:
      analyze_block_forward(a, st, stm->as.scope_stmt.body, 1, &reach);
      break;
    case LANG_STMT_MATCH:
      reach = analyze_match(a, st, stm);
      break;
  }
  a->cur_stmt_end = saved_end;
  a->n_temps = 0;
  if (reachable != NULL) {
    *reachable = reach;
  }
  a->cur_stmt_end = saved_end;
}

static ExprInfo analyze_expr(Analysis *a, State *st, const LangExpr *e) {
  return analyze_expr_flags(a, st, e, 0);
}

/* ------------------------------------------------------------------ */
/* Function analysis                                                  */
/* ------------------------------------------------------------------ */

static void analyze_function_body(Analysis *a, const LangParam *params,
                                  size_t n_params, const LangBlock *body) {
  prepass_function(a, params, n_params, body);
  a->depth = 1;
  a->n_binds = 0;
  a->n_defers = 0;
  a->n_loops = 0;
  a->n_temps = 0;
  a->executing_defer = 0;
  a->cur_stmt_end = 0;
  State st;
  state_init(&st);
  for (size_t i = 0; i < n_params; i++) {
    const LangParam *p = &params[i];
    LangType *ty = p->type;
    int lin = type_is_linear(a, ty);
    int cp = type_is_copy(a, ty);
    int is_view = ty != NULL && ty->is_view;
    int vmut = ty != NULL && ty->view_mut;
    int is_drop_self = a->mark_drop_self && i == 0 && p->name != NULL &&
                       strcmp(p->name, "self") == 0;
    int mutb = p->is_mut || p->is_move || is_drop_self;
    VarInfo *v = add_var(a, p->name, p->span, ty, lin, cp, is_view, vmut,
                         mutb, 1, p->span.offset);
    if (v == NULL) {
      continue;
    }
    v->is_drop_self = is_drop_self;
    push_bind(a, v->name, v);
    (void)state_ensure(&st, (size_t)v->id + 1u);
    VState *vs = state_get(&st, v->id);
    if (vs != NULL) {
      memset(vs, 0, sizeof(*vs));
      vs->origin_id = -1;
      vs->init_may = 1;
      vs->init_must = 1;
      if (v->is_view) {
        vs->has_origin = 1;
        vs->origin_id = -1;
        vs->origin_kind = ORIGIN_PARAM;
        vs->creation_off = 0;
      }
    }
  }
  int reach = 1;
  analyze_block_forward(a, &st, body, 0, &reach);
  state_free(&st);
  pop_binds_to(a, 0);
  clear_function_vars(a);
  a->n_binds = 0;
  a->n_defers = 0;
  a->n_loops = 0;
  a->n_temps = 0;
  a->depth = 1;
  use_pass_reset(&a->use);
}

static void analyze_item_fn(Analysis *a, LangItem *it) {
  if (it->kind == LANG_ITEM_FN) {
    if (it->as.fn.body != NULL) {
      analyze_function_body(a, it->as.fn.params, it->as.fn.n_params,
                            it->as.fn.body);
    }
  } else if (it->kind == LANG_ITEM_TEST) {
    if (it->as.test_decl.body != NULL) {
      analyze_function_body(a, it->as.test_decl.params,
                            it->as.test_decl.n_params,
                            it->as.test_decl.body);
    }
  } else if (it->kind == LANG_ITEM_IMPL || it->kind == LANG_ITEM_TRAIT) {
    for (size_t i = 0; i < it->as.methods.n_methods; i++) {
      LangItem *m = it->as.methods.methods[i];
      if (m != NULL && m->kind == LANG_ITEM_FN &&
          m->as.fn.body != NULL) {
        analyze_function_body(a, m->as.fn.params, m->as.fn.n_params,
                              m->as.fn.body);
      }
    }
  } else if (it->kind == LANG_ITEM_DROP && it->as.drop_decl.body != NULL &&
             it->as.drop_decl.type != NULL) {
    LangParam selfp;
    memset(&selfp, 0, sizeof(selfp));
    selfp.name = "self";
    selfp.span = it->span;
    selfp.type = it->as.drop_decl.type;
    a->mark_drop_self = 1;
    analyze_function_body(a, &selfp, 1, it->as.drop_decl.body);
    a->mark_drop_self = 0;
  }
}

static void analyze_module(Analysis *a) {
  if (a->mod == NULL) {
    return;
  }
  build_type_table(a);
  build_fn_table(a);
  for (size_t i = 0; i < a->mod->n_items; i++) {
    analyze_item_fn(a, a->mod->items[i]);
  }
}

/* ------------------------------------------------------------------ */
/* Public pipeline                                                    */
/* ------------------------------------------------------------------ */

static int read_whole_file_own(const char *path, char **out_buf,
                               size_t *out_len, int *out_errno) {
  *out_buf = NULL;
  *out_len = 0;
  if (out_errno != NULL) {
    *out_errno = 0;
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    if (out_errno != NULL) {
      *out_errno = errno;
    }
    return 2;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return 2;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return 2;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return 2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return 2;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return 2;
  }
  size_t got = 0;
  if (len > 0) {
    got = fread(buf, 1, len, f);
  }
  if (got != len || ferror(f)) {
    free(buf);
    fclose(f);
    return 2;
  }
  fclose(f);
  buf[len] = '\0';
  *out_buf = buf;
  *out_len = len;
  return 0;
}

int lang_own_check_file(const char *path, int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file\n");
    return 2;
  }
  char *buf = NULL;
  size_t len = 0;
  int err = 0;
  int rr = read_whole_file_own(path, &buf, &len, &err);
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            err != 0 ? strerror(err) : "I/O error");
    return 2;
  }
  LangOwnResult res;
  lang_own_result_init(&res);
  int rc = lang_own_check_source(path, buf, len, &res);
  if (rc == 2) {
    free(buf);
    return 2;
  }
  if (json) {
    lang_own_render_json(stdout, &res);
  } else if (rc != 0) {
    lang_own_render_human(stderr, &res, buf, len);
  }
  free(buf);
  return rc;
}

int lang_own_check_source(const char *path, const char *src, size_t len,
                          LangOwnResult *out) {
  LangOwnResult local;
  LangOwnResult *res = out != NULL ? out : &local;
  lang_own_result_init(res);
  if (src == NULL && len != 0) {
    return 2;
  }
  const char *p = path != NULL ? path : "<input>";
  Analysis a;
  analysis_init(&a, res, p, src, len);
  scan_directives(&a);

  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  LangDiag ldiag;
  lang_diag_init(&ldiag);
  if (lang_lex_buffer(src != NULL ? src : "", len, p, &tokens, &n_tokens,
                      &ldiag) != 0) {
    if (ldiag.has_error) {
      own_add_diag(res, p, ldiag.code, ldiag.span, "%s", ldiag.message);
    }
    analysis_free(&a);
    if (out == NULL) {
      lang_own_result_init(res);
    }
    return 1;
  }
  LangModule *mod = NULL;
  LangDiag pdiag;
  lang_diag_init(&pdiag);
  int prc = lang_parse_tokens(p, src != NULL ? src : "", tokens, n_tokens,
                              &mod, &pdiag);
  lang_tokens_free(tokens);
  if (prc != 0) {
    if (pdiag.has_error) {
      own_add_diag(res, p, pdiag.code, pdiag.span, "%s", pdiag.message);
    }
    analysis_free(&a);
    if (out == NULL) {
      lang_own_result_init(res);
    }
    return 1;
  }
  a.mod = mod;
  analyze_module(&a);
  int rc = res->count > 0 ? 1 : 0;
  lang_module_free(mod);
  analysis_free(&a);
  if (out == NULL) {
    lang_own_result_init(res);
  }
  return rc;
}

int lang_own_check_module(const LangModule *mod, const char *path,
                          const char *src, size_t len, LangOwnResult *out) {
  LangOwnResult local;
  LangOwnResult *res = out != NULL ? out : &local;
  lang_own_result_init(res);
  if (mod == NULL) {
    return 2;
  }
  const char *p = path != NULL ? path : (mod->path != NULL ? mod->path
                                                            : "<input>");
  Analysis a;
  analysis_init(&a, res, p, src, len);
  scan_directives(&a);
  a.mod = mod;
  analyze_module(&a);
  int rc = res->count > 0 ? 1 : 0;
  analysis_free(&a);
  if (out == NULL) {
    lang_own_result_init(res);
  }
  return rc;
}
