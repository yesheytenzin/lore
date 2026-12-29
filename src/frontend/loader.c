#define _POSIX_C_SOURCE 200809L

#include "loader.h"

#include "frontend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LOADER_MAX_DEPTH 64

typedef struct ModuleRec ModuleRec;
struct LangProgram {
  LangModule *module;
  LangModule **owned;
  size_t n_owned;
  ModuleRec *root;
  char *root_path;
  int root_has_imports;
};

typedef struct ImportLink {
  char *alias;
  ModuleRec *target;
} ImportLink;

typedef struct Rename {
  const char *old_name;
  const char *new_name;
} Rename;

struct ModuleRec {
  char *path;
  char *name;
  LangModule *mod;
  ImportLink *links;
  size_t n_links;
  Rename *renames;
  size_t n_renames;
  int visiting;
  int loaded;
};

typedef struct Loader {
  ModuleRec **recs;
  size_t n_recs;
  size_t cap_recs;
  LangDiag *diag;
  int failed;
  unsigned depth;
} Loader;

static char *xstrdup(const char *s) {
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out != NULL) {
    memcpy(out, s, n + 1u);
  }
  return out;
}

static char *dirname_dup(const char *path) {
  const char *slash = strrchr(path, '/');
  if (slash == NULL) {
    return xstrdup(".");
  }
  if (slash == path) {
    return xstrdup("/");
  }
  size_t n = (size_t)(slash - path);
  char *out = (char *)malloc(n + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, path, n);
  out[n] = '\0';
  return out;
}

static char *join2(const char *a, const char *b) {
  size_t na = strlen(a);
  size_t nb = strlen(b);
  int need_slash = na > 0 && a[na - 1u] != '/';
  char *out = (char *)malloc(na + (size_t)need_slash + nb + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, a, na);
  size_t pos = na;
  if (need_slash) {
    out[pos++] = '/';
  }
  memcpy(out + pos, b, nb);
  out[pos + nb] = '\0';
  return out;
}

static int read_file(const char *path, char **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  if (got != len || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[len] = '\0';
  *out_buf = buf;
  *out_len = len;
  return 0;
}

static char *canonical_dup(const char *path) {
  char *rp = realpath(path, NULL);
  if (rp != NULL) {
    return rp;
  }
  return xstrdup(path);
}

static int is_regular_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return 0;
  }
  fclose(f);
  return 1;
}

static char *try_candidate(const char *candidate) {
  if (candidate == NULL || !is_regular_file(candidate)) {
    return NULL;
  }
  return canonical_dup(candidate);
}

/* Join import segments [start, n) into a relative path with dir separators
 * and a trailing ".lore". */
static char *join_lore_parts(char *const *parts, size_t start, size_t n) {
  size_t total = 6u; /* ".lore" + NUL */
  for (size_t i = start; i < n; i++) {
    total += strlen(parts[i]) + 1u;
  }
  char *out = (char *)malloc(total);
  if (out == NULL) {
    return NULL;
  }
  size_t pos = 0;
  for (size_t i = start; i < n; i++) {
    if (i > start) {
      out[pos++] = '/';
    }
    size_t pn = strlen(parts[i]);
    memcpy(out + pos, parts[i], pn);
    pos += pn;
  }
  memcpy(out + pos, ".lore", 6u);
  return out;
}

static char *try_under_dir(const char *dir, char *const *parts, size_t start,
                           size_t n) {
  char *rel = join_lore_parts(parts, start, n);
  if (rel == NULL) {
    return NULL;
  }
  char *cand = join2(dir, rel);
  free(rel);
  if (cand == NULL) {
    return NULL;
  }
  char *found = try_candidate(cand);
  free(cand);
  return found;
}

/* Split "a::b::c" by mutating a copy. Returns parts array or NULL. */
static char **split_path(const char *path, size_t *out_n) {
  char *copy = xstrdup(path);
  if (copy == NULL) {
    return NULL;
  }
  size_t count = 1;
  for (const char *p = path; p[0] != '\0' && p[1] != '\0'; p++) {
    if (p[0] == ':' && p[1] == ':') {
      count++;
      p++;
    }
  }
  char **parts = (char **)calloc(count, sizeof(char *));
  if (parts == NULL) {
    free(copy);
    return NULL;
  }
  size_t idx = 0;
  char *p = copy;
  while (p != NULL && idx < count) {
    parts[idx++] = p;
    char *sep = strstr(p, "::");
    if (sep != NULL) {
      *sep = '\0';
      p = sep + 2;
    } else {
      p = NULL;
    }
  }
  *out_n = idx;
  return parts;
}

static char *exe_stdlib_dir(void) {
  char buf[4096];
  ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1u);
  if (n <= 0) {
    return NULL;
  }
  buf[n] = '\0';
  char *dir = dirname_dup(buf);
  if (dir == NULL) {
    return NULL;
  }
  char *parent = join2(dir, "..");
  free(dir);
  if (parent == NULL) {
    return NULL;
  }
  char *lib = join2(parent, "stdlib");
  free(parent);
  return lib;
}

/* Resolve an import path from module `from`. Returns canonical path or NULL. */
static char *resolve_import(const char *from_path, const char *imp_path) {
  size_t nparts = 0;
  char **parts = split_path(imp_path, &nparts);
  if (parts == NULL || nparts == 0) {
    free(parts);
    return NULL;
  }
  char *from_dir = dirname_dup(from_path);
  char *found = NULL;

  if (from_dir != NULL) {
    found = try_under_dir(from_dir, parts, 0, nparts);
    if (found == NULL && nparts > 1) {
      found = try_under_dir(from_dir, parts, 0, 1);
    }
    if (found == NULL) {
      char *srcdir = join2(from_dir, "src");
      if (srcdir != NULL) {
        found = try_under_dir(srcdir, parts, 0, nparts);
        if (found == NULL && nparts > 1) {
          found = try_under_dir(srcdir, parts, 0, 1);
        }
        free(srcdir);
      }
    }
  }

  if (found == NULL && strcmp(parts[0], "std") == 0 && nparts >= 2) {
    const char *env = getenv("LANG_STDLIB");
    if (env != NULL && env[0] != '\0') {
      found = try_under_dir(env, parts, 1, nparts);
    }
    if (found == NULL) {
      char *lib = exe_stdlib_dir();
      if (lib != NULL) {
        found = try_under_dir(lib, parts, 1, nparts);
        free(lib);
      }
    }
    if (found == NULL) {
      found = try_under_dir("stdlib", parts, 1, nparts);
    }
    if (found == NULL && from_dir != NULL) {
      char *up = join2(from_dir, "..");
      if (up != NULL) {
        char *parent = join2(up, "..");
        free(up);
        if (parent != NULL) {
          char *lib = join2(parent, "stdlib");
          free(parent);
          if (lib != NULL) {
            found = try_under_dir(lib, parts, 1, nparts);
            free(lib);
          }
        }
      }
    }
  }

  if (found == NULL && from_dir == NULL) {
    found = try_under_dir(".", parts, 0, nparts);
  }

  free(from_dir);
  /* parts[0] points into one allocated copy; free it after use. */
  if (nparts > 0) {
    free(parts[0]);
  }
  free(parts);
  return found;
}

static ModuleRec *find_rec(Loader *L, const char *path) {
  for (size_t i = 0; i < L->n_recs; i++) {
    if (strcmp(L->recs[i]->path, path) == 0) {
      return L->recs[i];
    }
  }
  return NULL;
}

/* ---- path / identifier rewriting ------------------------------------- */

typedef enum RewriteCtx {
  RW_EXPR = 0,
  RW_TYPE,
  RW_PATTERN
} RewriteCtx;

static const char *rename_lookup(const ModuleRec *rec, const char *old) {
  if (rec == NULL || old == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < rec->n_renames; i++) {
    if (strcmp(rec->renames[i].old_name, old) == 0) {
      return rec->renames[i].new_name;
    }
  }
  return NULL;
}

static ModuleRec *link_lookup(const ModuleRec *rec, const char *alias) {
  if (rec == NULL || alias == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < rec->n_links; i++) {
    if (strcmp(rec->links[i].alias, alias) == 0) {
      return rec->links[i].target;
    }
  }
  return NULL;
}

static int rec_item_is_enum(const ModuleRec *rec, const char *name) {
  if (rec == NULL || rec->mod == NULL || name == NULL) {
    return 0;
  }
  const char *mangled = rename_lookup(rec, name);
  for (size_t i = 0; i < rec->mod->n_items; i++) {
    const LangItem *it = rec->mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_ENUM || it->name == NULL) {
      continue;
    }
    if (mangled != NULL ? strcmp(it->name, mangled) == 0
                        : strcmp(it->name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static void set_path(LangNamePath *path, const char *p0, const char *p1,
                     size_t count) {
  if (path->parts == NULL || count == 0) {
    return;
  }
  path->parts[0] = p0;
  if (count > 1u) {
    path->parts[1] = p1;
  }
  path->count = count;
}

static void rewrite_type(ModuleRec *rec, LangType *t);
static void rewrite_block(ModuleRec *rec, LangBlock *blk);
static void rewrite_expr(ModuleRec *rec, LangExpr *e);
static void rewrite_pattern(ModuleRec *rec, LangPattern *pat);
static void rewrite_if_stmt(ModuleRec *rec, LangStmt *st);

static void rewrite_named_path(ModuleRec *rec, LangNamePath *path,
                               RewriteCtx ctx) {
  if (path == NULL || path->parts == NULL || path->count == 0) {
    return;
  }
  const char *first = path->parts[0];
  ModuleRec *target = link_lookup(rec, first);
  if (target != NULL) {
    if (path->count == 2u) {
      const char *item = path->parts[1];
      const char *mangled = rename_lookup(target, item);
      if (mangled != NULL) {
        set_path(path, mangled, NULL, 1u);
      }
      return;
    }
    if (path->count >= 3u) {
      const char *etype = path->parts[1];
      const char *variant = path->parts[2];
      if (rec_item_is_enum(target, etype)) {
        const char *mangled = rename_lookup(target, etype);
        if (mangled != NULL) {
          set_path(path, mangled, variant, 2u);
        }
      }
      return;
    }
    return;
  }
  const char *local = rename_lookup(rec, first);
  if (local != NULL) {
    if (path->count == 1u || ctx == RW_TYPE) {
      set_path(path, local, NULL, 1u);
    } else if (ctx == RW_EXPR && path->count == 2u) {
      /* local enum path: Enum::Variant */
      set_path(path, local, path->parts[1], 2u);
    } else if (ctx == RW_PATTERN && path->count == 2u) {
      set_path(path, local, path->parts[1], 2u);
    }
  }
}

static void rewrite_path_expr(ModuleRec *rec, LangExpr *e) {
  LangNamePath *path = &e->as.path.path;
  if (path->parts == NULL || path->count == 0) {
    return;
  }
  const char *first = path->parts[0];
  ModuleRec *target = link_lookup(rec, first);
  if (target != NULL && path->count == 2u) {
    const char *item = path->parts[1];
    const char *mangled = rename_lookup(target, item);
    if (mangled != NULL) {
      e->kind = LANG_EXPR_IDENT;
      e->as.ident.name = mangled;
      return;
    }
  }
  rewrite_named_path(rec, path, RW_EXPR);
}

static void rewrite_type(ModuleRec *rec, LangType *t) {
  if (t == NULL) {
    return;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    rewrite_named_path(rec, &t->path, RW_TYPE);
  }
  if (t->elem != NULL) {
    rewrite_type(rec, t->elem);
  }
  for (size_t i = 0; i < t->n_generic_args; i++) {
    rewrite_type(rec, t->generic_args[i]);
  }
  for (size_t i = 0; i < t->n_param_types; i++) {
    rewrite_type(rec, t->param_types[i]);
  }
  if (t->return_type != NULL) {
    rewrite_type(rec, t->return_type);
  }
}

static void rewrite_pattern(ModuleRec *rec, LangPattern *pat) {
  if (pat == NULL) {
    return;
  }
  if (pat->kind == LANG_PAT_PATH) {
    rewrite_named_path(rec, &pat->path, RW_PATTERN);
  }
}

static void rewrite_expr(ModuleRec *rec, LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_IDENT: {
      const char *rn = rename_lookup(rec, e->as.ident.name);
      if (rn != NULL) {
        e->as.ident.name = rn;
      }
      break;
    }
    case LANG_EXPR_PATH:
      rewrite_path_expr(rec, e);
      break;
    case LANG_EXPR_UNARY:
      rewrite_expr(rec, e->as.unary.operand);
      break;
    case LANG_EXPR_BINARY:
      rewrite_expr(rec, e->as.binary.lhs);
      rewrite_expr(rec, e->as.binary.rhs);
      break;
    case LANG_EXPR_ASSIGN:
      rewrite_expr(rec, e->as.assign.target);
      rewrite_expr(rec, e->as.assign.value);
      break;
    case LANG_EXPR_CALL:
      rewrite_expr(rec, e->as.call.callee);
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        rewrite_expr(rec, e->as.call.args[i]);
      }
      for (size_t i = 0; i < e->as.call.n_type_args; i++) {
        rewrite_type(rec, e->as.call.type_args[i]);
      }
      break;
    case LANG_EXPR_INDEX:
      rewrite_expr(rec, e->as.index.base);
      rewrite_expr(rec, e->as.index.index);
      break;
    case LANG_EXPR_FIELD:
      rewrite_expr(rec, e->as.field.base);
      break;
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        rewrite_expr(rec, e->as.array.elems[i]);
      }
      break;
    case LANG_EXPR_BLOCK:
      rewrite_block(rec, e->as.block.block);
      break;
    case LANG_EXPR_CAST:
      rewrite_expr(rec, e->as.cast.operand);
      rewrite_type(rec, e->as.cast.type);
      break;
    case LANG_EXPR_TRY:
      rewrite_expr(rec, e->as.try_expr.operand);
      break;
    case LANG_EXPR_COALESCE:
      rewrite_expr(rec, e->as.coalesce.lhs);
      rewrite_expr(rec, e->as.coalesce.rhs);
      break;
    default:
      break;
  }
}

static void rewrite_block(ModuleRec *rec, LangBlock *blk) {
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
        rewrite_type(rec, st->as.local.type);
        rewrite_expr(rec, st->as.local.init);
        break;
      case LANG_STMT_EXPR:
        rewrite_expr(rec, st->as.expr_stmt.expr);
        break;
      case LANG_STMT_IF:
        rewrite_if_stmt(rec, st);
        break;
      case LANG_STMT_WHILE:
        rewrite_expr(rec, st->as.while_stmt.cond);
        rewrite_block(rec, st->as.while_stmt.body);
        break;
      case LANG_STMT_FOR:
        rewrite_expr(rec, st->as.for_stmt.iter);
        rewrite_block(rec, st->as.for_stmt.body);
        break;
      case LANG_STMT_LOOP:
        rewrite_block(rec, st->as.loop_stmt.body);
        break;
      case LANG_STMT_RETURN:
        rewrite_expr(rec, st->as.return_stmt.value);
        break;
      case LANG_STMT_DEFER:
        rewrite_block(rec, st->as.defer_stmt.body);
        break;
      case LANG_STMT_UNCHECKED:
        rewrite_block(rec, st->as.unchecked_stmt.body);
        break;
      case LANG_STMT_MATCH:
        rewrite_expr(rec, st->as.match_stmt.scrutinee);
        for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
          LangMatchArm *arm = &st->as.match_stmt.arms[a];
          rewrite_pattern(rec, &arm->pattern);
          rewrite_expr(rec, arm->guard);
          rewrite_block(rec, arm->block);
          rewrite_expr(rec, arm->expr);
        }
        break;
      default:
        break;
    }
  }
}

static void rewrite_if_stmt(ModuleRec *rec, LangStmt *st) {
  if (st == NULL) {
    return;
  }
  rewrite_expr(rec, st->as.if_stmt.cond);
  rewrite_block(rec, st->as.if_stmt.then_block);
  if (st->as.if_stmt.else_if != NULL) {
    rewrite_if_stmt(rec, st->as.if_stmt.else_if);
  }
  rewrite_block(rec, st->as.if_stmt.else_block);
}

static void rewrite_item(ModuleRec *rec, LangItem *it) {
  if (it == NULL) {
    return;
  }
  for (size_t g = 0; g < it->n_generics; g++) {
    for (size_t b = 0; b < it->generics[g].n_bounds; b++) {
      rewrite_named_path(rec, &it->generics[g].bounds[b].path, RW_TYPE);
    }
  }
  switch (it->kind) {
    case LANG_ITEM_FN:
      for (size_t p = 0; p < it->as.fn.n_params; p++) {
        rewrite_type(rec, it->as.fn.params[p].type);
      }
      rewrite_type(rec, it->as.fn.return_type);
      for (size_t c = 0; c < it->as.fn.n_contracts; c++) {
        rewrite_expr(rec, it->as.fn.contracts[c].expr);
      }
      rewrite_block(rec, it->as.fn.body);
      break;
    case LANG_ITEM_EXTERN:
      for (size_t p = 0; p < it->as.extern_decl.n_params; p++) {
        rewrite_type(rec, it->as.extern_decl.params[p].type);
      }
      rewrite_type(rec, it->as.extern_decl.return_type);
      break;
    case LANG_ITEM_STRUCT:
      for (size_t f = 0; f < it->as.struct_decl.n_fields; f++) {
        rewrite_type(rec, it->as.struct_decl.fields[f].type);
      }
      break;
    case LANG_ITEM_ENUM:
      for (size_t v = 0; v < it->as.enum_decl.n_variants; v++) {
        for (size_t p = 0; p < it->as.enum_decl.variants[v].n_payload; p++) {
          rewrite_type(rec, it->as.enum_decl.variants[v].payload[p]);
        }
      }
      break;
    case LANG_ITEM_TYPE:
      rewrite_type(rec, it->as.type_decl.type);
      break;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      rewrite_type(rec, it->as.const_decl.type);
      rewrite_expr(rec, it->as.const_decl.init);
      break;
    case LANG_ITEM_DROP:
      rewrite_type(rec, it->as.drop_decl.type);
      rewrite_block(rec, it->as.drop_decl.body);
      break;
    case LANG_ITEM_IMPL:
    case LANG_ITEM_TRAIT:
      rewrite_type(rec, it->as.methods.for_type);
      for (size_t m = 0; m < it->as.methods.n_methods; m++) {
        rewrite_item(rec, it->as.methods.methods[m]);
      }
      break;
    case LANG_ITEM_TEST:
      for (size_t p = 0; p < it->as.test_decl.n_params; p++) {
        rewrite_type(rec, it->as.test_decl.params[p].type);
      }
      rewrite_block(rec, it->as.test_decl.body);
      break;
    default:
      break;
  }
}

static const char *mangle_name(LangModule *mod, const char *prefix,
                               const char *name) {
  size_t np = strlen(prefix);
  size_t nn = strlen(name);
  size_t total = np + 2u + nn;
  char *buf = (char *)malloc(total + 1u);
  if (buf == NULL) {
    return NULL;
  }
  memcpy(buf, prefix, np);
  buf[np] = '_';
  buf[np + 1u] = '_';
  memcpy(buf + np + 2u, name, nn);
  buf[total] = '\0';
  const char *out = (const char *)lang_arena_strndup(&mod->arena, buf, total);
  free(buf);
  return out;
}

static int build_renames(ModuleRec *rec) {
  if (rec == NULL || rec->name == NULL || rec->mod == NULL) {
    return 0;
  }
  size_t n = rec->mod->n_items;
  Rename *map = (Rename *)calloc(n == 0 ? 1u : n, sizeof(Rename));
  if (map == NULL) {
    return -1;
  }
  size_t count = 0;
  for (size_t i = 0; i < rec->mod->n_items; i++) {
    LangItem *it = rec->mod->items[i];
    if (it == NULL || it->name == NULL || it->kind == LANG_ITEM_EXTERN) {
      continue;
    }
    const char *mangled = mangle_name(rec->mod, rec->name, it->name);
    if (mangled == NULL) {
      free(map);
      return -1;
    }
    map[count].old_name = it->name;
    map[count].new_name = mangled;
    count++;
  }
  rec->renames = map;
  rec->n_renames = count;
  /* Rename top-level items after recording the old names. */
  for (size_t i = 0; i < rec->mod->n_items; i++) {
    LangItem *it = rec->mod->items[i];
    if (it == NULL || it->name == NULL || it->kind == LANG_ITEM_EXTERN) {
      continue;
    }
    const char *rn = rename_lookup(rec, it->name);
    if (rn != NULL) {
      it->name = rn;
    }
  }
  return 0;
}

static int rewrite_module(ModuleRec *rec) {
  if (rec == NULL || rec->mod == NULL) {
    return 0;
  }
  for (size_t i = 0; i < rec->mod->n_items; i++) {
    rewrite_item(rec, rec->mod->items[i]);
  }
  return 0;
}

/* ---- loading --------------------------------------------------------- */

static int push_rec(Loader *L, ModuleRec *rec) {
  if (L->n_recs == L->cap_recs) {
    size_t ncap = L->cap_recs == 0 ? 8u : L->cap_recs * 2u;
    ModuleRec **grown =
        (ModuleRec **)realloc(L->recs, ncap * sizeof(ModuleRec *));
    if (grown == NULL) {
      return -1;
    }
    L->recs = grown;
    L->cap_recs = ncap;
  }
  L->recs[L->n_recs++] = rec;
  return 0;
}

static void loader_error(Loader *L, const char *code, const char *file,
                         LangSpan span, const char *msg) {
  if (L->failed) {
    return;
  }
  L->failed = 1;
  LangSpan sp = span;
  if (sp.line == 0) {
    sp.line = 1;
    sp.column = 1;
  }
  if (sp.end_line == 0) {
    sp.end_line = sp.line;
    sp.end_column = sp.column + 1u;
  }
  (void)lang_diag_set(L->diag, code, file != NULL ? file : "<input>", sp,
                      "%s", msg);
}

static int add_import_link(ModuleRec *rec, const char *alias,
                           ModuleRec *target) {
  ImportLink *grown = (ImportLink *)realloc(
      rec->links, (rec->n_links + 1u) * sizeof(ImportLink));
  if (grown == NULL) {
    return -1;
  }
  rec->links = grown;
  char *a = xstrdup(alias);
  if (a == NULL) {
    return -1;
  }
  rec->links[rec->n_links].alias = a;
  rec->links[rec->n_links].target = target;
  rec->n_links++;
  return 0;
}

static ModuleRec *load_module_rec(Loader *L, const char *path,
                                  const char *name, char *owned_src,
                                  size_t owned_len, const char *src_override,
                                  size_t override_len);

static int load_imports(Loader *L, ModuleRec *rec) {
  if (rec->mod == NULL || rec->mod->n_imports == 0) {
    return 0;
  }
  for (size_t i = 0; i < rec->mod->n_imports; i++) {
    const LangImport *imp = &rec->mod->imports[i];
    if (imp->path.parts == NULL || imp->path.count == 0) {
      continue;
    }
    const char *alias = imp->path.parts[imp->path.count - 1u];
    /* Build canonical import string. */
    size_t total = 0;
    for (size_t p = 0; p < imp->path.count; p++) {
      total += strlen(imp->path.parts[p]) + 2u;
    }
    char *full = (char *)malloc(total + 1u);
    if (full == NULL) {
      loader_error(L, "E0001", rec->path, imp->span, "out of memory");
      return -1;
    }
    size_t pos = 0;
    for (size_t p = 0; p < imp->path.count; p++) {
      if (p > 0) {
        full[pos++] = ':';
        full[pos++] = ':';
      }
      size_t pn = strlen(imp->path.parts[p]);
      memcpy(full + pos, imp->path.parts[p], pn);
      pos += pn;
    }
    full[pos] = '\0';
    char *resolved = resolve_import(rec->path, full);
    if (resolved == NULL) {
      char msg[256];
      (void)snprintf(msg, sizeof(msg), "cannot resolve import '%s'", full);
      loader_error(L, "E0341", rec->path, imp->span, msg);
      free(full);
      return -1;
    }
    free(full);
    ModuleRec *existing = find_rec(L, resolved);
    ModuleRec *target = NULL;
    if (existing != NULL) {
      if (existing->visiting) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg), "import cycle involving '%s'",
                       existing->name != NULL ? existing->name : resolved);
        loader_error(L, "E0340", rec->path, imp->span, msg);
        free(resolved);
        return -1;
      }
      target = existing;
      free(resolved);
    } else {
      target = load_module_rec(L, resolved, alias, NULL, 0, NULL, 0);
      free(resolved);
      if (target == NULL || L->failed) {
        return -1;
      }
    }
    if (add_import_link(rec, alias, target) != 0) {
      loader_error(L, "E0001", rec->path, imp->span, "out of memory");
      return -1;
    }
  }
  return 0;
}

static ModuleRec *load_module_rec(Loader *L, const char *path,
                                  const char *name, char *owned_src,
                                  size_t owned_len, const char *src_override,
                                  size_t override_len) {
  if (L->failed) {
    free(owned_src);
    return NULL;
  }
  if (L->depth >= LOADER_MAX_DEPTH) {
    loader_error(L, "E0340", path, (LangSpan){0}, "import nesting too deep");
    free(owned_src);
    return NULL;
  }
  char *canon = canonical_dup(path);
  if (canon == NULL) {
    loader_error(L, "E0001", path, (LangSpan){0}, "out of memory");
    free(owned_src);
    return NULL;
  }
  ModuleRec *rec = (ModuleRec *)calloc(1, sizeof(ModuleRec));
  if (rec == NULL) {
    loader_error(L, "E0001", path, (LangSpan){0}, "out of memory");
    free(canon);
    free(owned_src);
    return NULL;
  }
  rec->path = canon;
  rec->name = name != NULL ? xstrdup(name) : NULL;
  if (name != NULL && rec->name == NULL) {
    loader_error(L, "E0001", path, (LangSpan){0}, "out of memory");
    free(canon);
    free(rec);
    free(owned_src);
    return NULL;
  }
  if (push_rec(L, rec) != 0) {
    loader_error(L, "E0001", path, (LangSpan){0}, "out of memory");
    free(rec->name);
    free(canon);
    free(rec);
    free(owned_src);
    return NULL;
  }
  rec->visiting = 1;
  L->depth++;

  const char *src = src_override;
  size_t len = override_len;
  char *file_src = NULL;
  if (src == NULL) {
    if (owned_src != NULL) {
      src = owned_src;
      len = owned_len;
    } else {
      int rr = read_file(canon, &file_src, &len);
      if (rr == -2) {
        loader_error(L, "E0001", canon, (LangSpan){0},
                     "file exceeds maximum size (256 MiB)");
        L->depth--;
        free(owned_src);
        return NULL;
      }
      if (rr != 0) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg), "cannot read '%s': %s", canon,
                       strerror(errno));
        loader_error(L, "E0001", canon, (LangSpan){0}, msg);
        L->depth--;
        free(owned_src);
        return NULL;
      }
      src = file_src;
    }
  }
  LangModule *mod = NULL;
  LangDiag pdiag;
  lang_diag_init(&pdiag);
  int pr = lang_parse_source(canon, src, len, &mod, &pdiag);
  free(file_src);
  free(owned_src);
  if (pr != 0) {
    if (pdiag.has_error) {
      *L->diag = pdiag;
    } else {
      loader_error(L, "E0001", canon, (LangSpan){0}, "parse failed");
    }
    L->failed = 1;
    L->depth--;
    return NULL;
  }
  rec->mod = mod;
  int irc = load_imports(L, rec);
  L->depth--;
  if (irc != 0 || L->failed) {
    return NULL;
  }
  rec->visiting = 0;
  rec->loaded = 1;
  return rec;
}

/* ---- merge ----------------------------------------------------------- */

static int extern_exists(LangItem **items, size_t n, const char *name) {
  if (name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < n; i++) {
    const LangItem *it = items[i];
    if (it != NULL && it->kind == LANG_ITEM_EXTERN && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static LangModule *merge_program(Loader *L, ModuleRec *root) {
  size_t total = 0;
  for (size_t i = 0; i < L->n_recs; i++) {
    if (L->recs[i]->mod != NULL) {
      total += L->recs[i]->mod->n_items;
    }
  }
  LangModule *merged = (LangModule *)calloc(1, sizeof(LangModule));
  if (merged == NULL) {
    return NULL;
  }
  lang_arena_init(&merged->arena);
  merged->path = root->path;
  LangItem **items = (LangItem **)calloc(total == 0 ? 1u : total,
                                         sizeof(LangItem *));
  if (items == NULL) {
    free(merged);
    return NULL;
  }
  size_t count = 0;
  /* Root items first, then imported modules in load order. */
  ModuleRec *order_rec = root;
  for (size_t pass = 0; pass < 2u; pass++) {
    for (size_t r = 0; r < L->n_recs; r++) {
      ModuleRec *rec = L->recs[r];
      if (pass == 0 && rec != order_rec) {
        continue;
      }
      if (pass == 1 && rec == order_rec) {
        continue;
      }
      if (rec->mod == NULL) {
        continue;
      }
      for (size_t i = 0; i < rec->mod->n_items; i++) {
        LangItem *it = rec->mod->items[i];
        if (it == NULL) {
          continue;
        }
        if (it->src_path == NULL) {
          it->src_path = rec->mod->path;
        }
        if (it->kind == LANG_ITEM_EXTERN &&
            extern_exists(items, count, it->name)) {
          continue;
        }
        items[count++] = it;
      }
    }
  }
  merged->items = items;
  merged->n_items = count;
  return merged;
}

static void free_rec(ModuleRec *rec) {
  if (rec == NULL) {
    return;
  }
  for (size_t i = 0; i < rec->n_links; i++) {
    free(rec->links[i].alias);
  }
  free(rec->links);
  free(rec->renames);
  free(rec->name);
  free(rec->path);
  if (rec->mod != NULL) {
    lang_module_free(rec->mod);
  }
  free(rec);
}

static int link_program(Loader *L, ModuleRec *root, LangProgram **out) {
  LangProgram *prog = (LangProgram *)calloc(1, sizeof(LangProgram));
  if (prog == NULL) {
    loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
    return -1;
  }
  prog->root = root;
  prog->root_path = xstrdup(root->path);
  prog->root_has_imports = root->mod != NULL && root->mod->n_imports > 0;
  if (prog->root_path == NULL) {
    free(prog);
    loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
    return -1;
  }
  /* Build rename maps for all non-root modules, then rewrite all modules. */
  for (size_t i = 0; i < L->n_recs; i++) {
    if (L->recs[i] != root && build_renames(L->recs[i]) != 0) {
      loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
      free(prog->root_path);
      free(prog);
      return -1;
    }
  }
  for (size_t i = 0; i < L->n_recs; i++) {
    if (rewrite_module(L->recs[i]) != 0) {
      loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
      free(prog->root_path);
      free(prog);
      return -1;
    }
  }
  prog->module = merge_program(L, root);
  if (prog->module == NULL) {
    loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
    free(prog->root_path);
    free(prog);
    return -1;
  }
  /* ModuleRec paths are freed once loading finishes; point the merged module
   * at the program-owned copy so diagnostics never reference freed memory. */
  prog->module->path = prog->root_path;
  /* Transfer ownership of module records to the program. */
  prog->owned = (LangModule **)calloc(L->n_recs == 0 ? 1u : L->n_recs,
                                      sizeof(LangModule *));
  if (prog->owned == NULL) {
    loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
    lang_module_free(prog->module);
    free(prog->root_path);
    free(prog);
    return -1;
  }
  prog->n_owned = L->n_recs;
  for (size_t i = 0; i < L->n_recs; i++) {
    prog->owned[i] = L->recs[i]->mod;
    L->recs[i]->mod = NULL;
  }
  *out = prog;
  return 0;
}

static int program_load_common(const char *path, const char *src, size_t len,
                               char *owned_src, LangProgram **out,
                               LangDiag *diag) {
  if (out != NULL) {
    *out = NULL;
  }
  LangDiag local;
  LangDiag *d = diag != NULL ? diag : &local;
  lang_diag_init(d);
  if (path == NULL || (src == NULL && len > 0)) {
    free(owned_src);
    return 2;
  }
  Loader L;
  memset(&L, 0, sizeof(L));
  L.diag = d;
  ModuleRec *root = load_module_rec(&L, path, NULL, owned_src, 0, src, len);
  if (root == NULL || L.failed) {
    for (size_t i = 0; i < L.n_recs; i++) {
      free_rec(L.recs[i]);
    }
    free(L.recs);
    return 1;
  }
  LangProgram *prog = NULL;
  if (link_program(&L, root, &prog) != 0) {
    for (size_t i = 0; i < L.n_recs; i++) {
      free_rec(L.recs[i]);
    }
    free(L.recs);
    return 1;
  }
  /* Free the ModuleRec wrappers (owned LangModule pointers transferred). */
  for (size_t i = 0; i < L.n_recs; i++) {
    ModuleRec *rec = L.recs[i];
    for (size_t j = 0; j < rec->n_links; j++) {
      free(rec->links[j].alias);
    }
    free(rec->links);
    free(rec->renames);
    free(rec->name);
    free(rec->path);
    free(rec);
  }
  free(L.recs);
  *out = prog;
  return 0;
}

int lang_program_load_source(const char *path, const char *src, size_t len,
                             LangProgram **out, LangDiag *diag) {
  return program_load_common(path, src, len, NULL, out, diag);
}

int lang_program_load_file(const char *path, LangProgram **out,
                           LangDiag *diag) {
  if (out != NULL) {
    *out = NULL;
  }
  LangDiag local;
  LangDiag *d = diag != NULL ? diag : &local;
  lang_diag_init(d);
  if (path == NULL) {
    return 2;
  }
  char *buf = NULL;
  size_t len = 0;
  int rr = read_file(path, &buf, &len);
  if (rr == -2) {
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 2;
    (void)lang_diag_set(d, "E0001", path, sp,
                        "file exceeds maximum size (256 MiB)");
    return 1;
  }
  if (rr != 0) {
    return 2;
  }
  return program_load_common(path, buf, len, buf, out, d);
}

LangModule *lang_program_module(const LangProgram *prog) {
  return prog != NULL ? prog->module : NULL;
}

const char *lang_program_path(const LangProgram *prog) {
  return prog != NULL ? prog->root_path : NULL;
}

int lang_program_has_imports(const LangProgram *prog) {
  return prog != NULL ? prog->root_has_imports : 0;
}

size_t lang_program_module_count(const LangProgram *prog) {
  return prog != NULL ? prog->n_owned : 0;
}

size_t lang_program_import_count(const LangProgram *prog) {
  if (prog == NULL || prog->owned == NULL) {
    return 0;
  }
  size_t n = 0;
  for (size_t i = 0; i < prog->n_owned; i++) {
    if (prog->owned[i] != NULL) {
      n += prog->owned[i]->n_imports;
    }
  }
  return n;
}

void lang_program_free(LangProgram *prog) {
  if (prog == NULL) {
    return;
  }
  if (prog->module != NULL) {
    lang_module_free(prog->module);
  }
  if (prog->owned != NULL) {
    for (size_t i = 0; i < prog->n_owned; i++) {
      if (prog->owned[i] != NULL) {
        lang_module_free(prog->owned[i]);
      }
    }
    free(prog->owned);
  }
  free(prog->root_path);
  free(prog);
}
