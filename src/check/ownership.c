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

static int type_is_linear_raw(const Analysis *a, const LangType *t) {
  if (t == NULL) {
    return 0;
  }
  if (t->is_view) {
    return 0;
  }
  if (t->is_linear) {
    return 1;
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
  if (t->is_linear) {
    return 0;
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
      pre_expr(u, e->as.spawn.call);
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
  if (pat->kind == LANG_PAT_PATH) {
    for (size_t i = 0; i < pat->n_subpatterns; i++) {
      use_push_pattern(u, &pat->subpatterns[i]);
    }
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
        x->moved_may != y->moved_may || x->moved_must != y->moved_must) {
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
  if (vs->moved_may) {
    if (v->is_linear) {
      diag_at(a, "E0304", span,
              vs->moved_must
                  ? "linear value '%s' is consumed more than once"
                  : "linear value '%s' may already have been consumed",
              v->name);
    } else {
      diag_at(a, "E0301", span,
              vs->moved_must ? "use of moved value '%s'"
                             : "use of possibly-moved value '%s'",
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
    ExprInfo oi = analyze_expr(a, st, op->as.unary.operand);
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
    if (check_uninit_moved_read(a, st, v, root->span)) {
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
    info.origin_kind = v->is_param ? ORIGIN_PARAM : ORIGIN_LOCAL;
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
      mutate_place(a, st, target, target->span.offset);
      return info;
    }
    case LANG_EXPR_CALL: {
      const LangExpr *callee = e->as.call.callee;
      const FnInfo *fi = NULL;
      if (callee != NULL && callee->kind == LANG_EXPR_IDENT) {
        const char *cname = callee->as.ident.name;
        if (find_fn_info(a, cname) != NULL) {
          /* User function shadows the built-in box/box_free names. */
        } else if (cname != NULL && strcmp(cname, "box") == 0 &&
                   e->as.call.n_args == 1) {
          const LangExpr *arg = e->as.call.args[0];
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
      if (fi == NULL && callee != NULL) {
        (void)analyze_expr_flags(a, st, callee, 0);
      }
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        const LangExpr *arg = e->as.call.args[i];
        if (arg == NULL) {
          continue;
        }
        const LangParam *param =
            (fi != NULL && i < fi->n_params) ? &fi->params[i] : NULL;
        int param_move = param != NULL && param->is_move;
        int param_mut = param != NULL && param->is_mut;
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
      (void)analyze_expr_flags(a, st, e->as.index.base, 0);
      (void)analyze_expr_flags(a, st, e->as.index.index, 0);
      return info;
    }
    case LANG_EXPR_FIELD: {
      (void)analyze_expr_flags(a, st, e->as.field.base, 0);
      return info;
    }
    case LANG_EXPR_ARRAY: {
      for (size_t i = 0; i < e->as.array.count; i++) {
        (void)analyze_expr_flags(a, st, e->as.array.elems[i], 0);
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
      (void)analyze_expr_flags(a, st, e->as.spawn.call, 0);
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
    if (v == NULL || !v->active || !v->is_linear) {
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
    (void)analyze_expr(a, st, ms->as.match_stmt.scrutinee);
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
      if (init != NULL) {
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
      (void)analyze_expr(a, st, stm->as.expr_stmt.expr);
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
      if (val != NULL) {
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
    int mutb = p->is_mut || p->is_move;
    VarInfo *v = add_var(a, p->name, p->span, ty, lin, cp, is_view, vmut,
                         mutb, 1, p->span.offset);
    if (v == NULL) {
      continue;
    }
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
