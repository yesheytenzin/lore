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
typedef struct Loader Loader;
struct LangProgram {
  LangModule *module;
  LangModule **owned;
  size_t n_owned;
  ModuleRec *root;
  char *root_path;
  int root_has_imports;
  size_t *edge_from;
  size_t *edge_to;
  size_t n_edges;
};

typedef struct ImportLink {
  char *alias; /* NULL for wildcard imports */
  ModuleRec *target;
  char *display; /* normalized source spelling for diagnostics */
  LangSpan span;
  int is_wildcard;
  int is_pub;
  int is_use;
  int alias_collision;
} ImportLink;

typedef struct Rename {
  const char *old_name;
  const char *new_name;
} Rename;

typedef struct ExportItem {
  const char *name; /* original declaration name in owner */
  ModuleRec *owner;
  LangItem *item;
} ExportItem;

typedef struct ExportNs {
  const char *name;
  ModuleRec *target;
} ExportNs;

typedef struct ExportTable {
  ExportItem *items;
  size_t n_items;
  ExportNs *nss;
  size_t n_nss;
  int built;
  int building;
} ExportTable;

typedef struct ScopeItem {
  const char *name;
  ModuleRec *owner;
  LangItem *item;
  ImportLink *via;
} ScopeItem;

typedef struct ScopeNs {
  const char *name;
  ModuleRec *target;
  ImportLink *via;
} ScopeNs;

struct ModuleRec {
  char *path;
  char *name;
  LangModule *mod;
  ImportLink *links;
  size_t n_links;
  Rename *renames;
  size_t n_renames;
  ExportTable exports;
  ScopeItem *wild_items;
  size_t n_wild_items;
  ScopeNs *wild_nss;
  size_t n_wild_nss;
  int scope_ready;
  int visiting;
  int loaded;
  Loader *loader;
};

struct Loader {
  ModuleRec **recs;
  size_t n_recs;
  size_t cap_recs;
  LangDiag *diag;
  int failed;
  unsigned depth;
};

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
static char *join_lore_parts(const char *const *parts, size_t start,
                             size_t n) {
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

static char *try_under_dir(const char *dir, const char *const *parts,
                           size_t start, size_t n) {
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

static char *build_import_display(const LangImport *imp) {
  if (imp == NULL || imp->path.parts == NULL || imp->path.count == 0) {
    return xstrdup("");
  }
  size_t total = 1u;
  for (size_t i = 0; i < imp->path.count; i++) {
    total += strlen(imp->path.parts[i]) + 2u;
  }
  if (imp->is_wildcard) {
    total += 2u;
  }
  char *out = (char *)malloc(total + 1u);
  if (out == NULL) {
    return NULL;
  }
  size_t pos = 0;
  for (size_t i = 0; i < imp->path.count; i++) {
    if (i > 0) {
      out[pos++] = ':';
      out[pos++] = ':';
    }
    size_t pn = strlen(imp->path.parts[i]);
    memcpy(out + pos, imp->path.parts[i], pn);
    pos += pn;
  }
  if (imp->is_wildcard) {
    out[pos++] = ':';
    out[pos++] = ':';
    out[pos++] = '*';
  }
  out[pos] = '\0';
  return out;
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

/* Resolve an import declaration from module `from_path`. Returns the canonical
 * module file path or NULL. `*out_alias_default` receives the final module
 * path segment (used when no explicit `as` alias is present), and
 * `*out_display` receives a diagnostic spelling. Leading `self::` and
 * `super::` segments are resolved relative to the importing file's directory
 * (`super` moves up one directory per occurrence) and do not participate in
 * module-root search. */
static char *resolve_import(const char *from_path, const LangImport *imp,
                            const char **out_alias_default,
                            char **out_display) {
  *out_alias_default = NULL;
  *out_display = NULL;
  if (imp == NULL || imp->path.parts == NULL || imp->path.count == 0) {
    return NULL;
  }
  *out_display = build_import_display(imp);
  const char *const *parts = imp->path.parts;
  size_t n = imp->path.count;
  size_t idx = 0;
  int relative = 0;
  int last_self = 0;
  int last_super = 0;
  char *base = dirname_dup(from_path);
  if (base == NULL) {
    return NULL;
  }
  while (idx < n) {
    if (strcmp(parts[idx], "self") == 0) {
      relative = 1;
      last_self = 1;
      last_super = 0;
      idx++;
      continue;
    }
    if (strcmp(parts[idx], "super") == 0) {
      relative = 1;
      last_self = 0;
      last_super = 1;
      idx++;
      char *parent = dirname_dup(base);
      free(base);
      base = parent;
      if (base == NULL) {
        return NULL;
      }
      continue;
    }
    break;
  }
  if (idx >= n) {
    if (last_self) {
      /* `import self;` / `import self::*;`: current file (self-import cycle). */
      *out_alias_default = parts[n - 1u];
      char *found = canonical_dup(from_path);
      free(base);
      return found;
    }
    (void)last_super;
    free(base);
    return NULL;
  }
  *out_alias_default = parts[n - 1u];
  char *found = NULL;
  if (relative) {
    found = try_under_dir(base, parts, idx, n);
  } else {
    found = try_under_dir(base, parts, 0, n);
    if (found == NULL && n > 1) {
      found = try_under_dir(base, parts, 0, 1);
    }
    if (found == NULL) {
      char *srcdir = join2(base, "src");
      if (srcdir != NULL) {
        found = try_under_dir(srcdir, parts, 0, n);
        if (found == NULL && n > 1) {
          found = try_under_dir(srcdir, parts, 0, 1);
        }
        free(srcdir);
      }
    }
  }
  if (found == NULL && !relative && strcmp(parts[0], "std") == 0 &&
      n >= 2) {
    const char *env = getenv("LANG_STDLIB");
    if (env != NULL && env[0] != '\0') {
      found = try_under_dir(env, parts, 1, n);
    }
    if (found == NULL) {
      char *lib = exe_stdlib_dir();
      if (lib != NULL) {
        found = try_under_dir(lib, parts, 1, n);
        free(lib);
      }
    }
    if (found == NULL) {
      found = try_under_dir("stdlib", parts, 1, n);
    }
    if (found == NULL) {
      char *up = join2(base, "..");
      if (up != NULL) {
        char *parent = join2(up, "..");
        free(up);
        if (parent != NULL) {
          char *lib = join2(parent, "stdlib");
          free(parent);
          if (lib != NULL) {
            found = try_under_dir(lib, parts, 1, n);
            free(lib);
          }
        }
      }
    }
  }
  free(base);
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

/* ---- visibility, exports, and import scopes --------------------------- */

static void loader_error(Loader *L, const char *code, const char *file,
                         LangSpan span, const char *msg);
static const char *rename_lookup(const ModuleRec *rec, const char *old);
static void rewrite_block(ModuleRec *rec, LangBlock *blk);
static void rewrite_if_stmt(ModuleRec *rec, LangStmt *st);

static const char *mangled_for(ModuleRec *owner, const char *name) {
  if (owner == NULL || name == NULL) {
    return name;
  }
  if (owner->name == NULL || owner->renames == NULL) {
    return name;
  }
  const char *rn = rename_lookup(owner, name);
  return rn != NULL ? rn : name;
}

static int item_is_exportable_kind(LangItemKind kind) {
  switch (kind) {
    case LANG_ITEM_FN:
    case LANG_ITEM_STRUCT:
    case LANG_ITEM_ENUM:
    case LANG_ITEM_TRAIT:
    case LANG_ITEM_TYPE:
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
    case LANG_ITEM_EXTERN:
      return 1;
    default:
      return 0;
  }
}

static int item_is_test(const LangItem *it) {
  return it != NULL && it->kind == LANG_ITEM_TEST;
}

/* Find a module's own declaration by its original (pre-mangle) name. */
static LangItem *rec_find_own_item(ModuleRec *rec, const char *orig) {
  if (rec == NULL || rec->mod == NULL || orig == NULL) {
    return NULL;
  }
  int renamed = rec->name != NULL && rec->renames != NULL;
  const char *target = renamed ? rename_lookup(rec, orig) : NULL;
  for (size_t i = 0; i < rec->mod->n_items; i++) {
    LangItem *it = rec->mod->items[i];
    if (it == NULL || it->name == NULL || item_is_test(it)) {
      continue;
    }
    if (target != NULL) {
      if (strcmp(it->name, target) == 0) {
        return it;
      }
    } else if (strcmp(it->name, orig) == 0) {
      return it;
    }
  }
  return NULL;
}

static ExportItem *export_find_item(ModuleRec *rec, const char *name) {
  if (rec == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < rec->exports.n_items; i++) {
    if (rec->exports.items[i].name != NULL &&
        strcmp(rec->exports.items[i].name, name) == 0) {
      return &rec->exports.items[i];
    }
  }
  return NULL;
}

static ModuleRec *export_find_ns(ModuleRec *rec, const char *name) {
  if (rec == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < rec->exports.n_nss; i++) {
    if (rec->exports.nss[i].name != NULL &&
        strcmp(rec->exports.nss[i].name, name) == 0) {
      return rec->exports.nss[i].target;
    }
  }
  return NULL;
}

static const char *rec_display_name(const ModuleRec *rec) {
  if (rec == NULL) {
    return "<unknown>";
  }
  if (rec->name != NULL && rec->name[0] != '\0') {
    return rec->name;
  }
  const char *slash = rec->path != NULL ? strrchr(rec->path, '/') : NULL;
  return slash != NULL ? slash + 1 : (rec->path != NULL ? rec->path : "?");
}

static int export_add_item(Loader *L, ModuleRec *rec, const char *name,
                           ModuleRec *owner, LangItem *item, LangSpan span,
                           int report_collision) {
  ExportItem *ex = export_find_item(rec, name);
  if (ex != NULL) {
    if (ex->owner == owner && ex->item == item) {
      return 0;
    }
    if (!report_collision) {
      return 0;
    }
    char msg[256];
    (void)snprintf(msg, sizeof(msg),
                   "re-exported name '%s' collides with another export in "
                   "module '%s'",
                   name, rec_display_name(rec));
    loader_error(L, "E0100", rec->path, span, msg);
    return -1;
  }
  ExportItem *grown = (ExportItem *)realloc(
      rec->exports.items, (rec->exports.n_items + 1u) * sizeof(ExportItem));
  if (grown == NULL) {
    return -1;
  }
  rec->exports.items = grown;
  ExportItem *dst = &rec->exports.items[rec->exports.n_items++];
  dst->name = name;
  dst->owner = owner;
  dst->item = item;
  return 0;
}

static int export_add_ns(Loader *L, ModuleRec *rec, const char *name,
                         ModuleRec *target, LangSpan span,
                         int report_collision) {
  for (size_t i = 0; i < rec->exports.n_nss; i++) {
    const ExportNs *ns = &rec->exports.nss[i];
    if (ns->name != NULL && strcmp(ns->name, name) == 0) {
      if (ns->target == target) {
        return 0;
      }
      if (!report_collision) {
        return 0;
      }
      char msg[256];
      (void)snprintf(msg, sizeof(msg),
                     "re-exported namespace '%s' collides with another "
                     "re-export in module '%s'",
                     name, rec_display_name(rec));
      loader_error(L, "E0100", rec->path, span, msg);
      return -1;
    }
  }
  if (report_collision && export_find_item(rec, name) != NULL) {
    char msg[256];
    (void)snprintf(msg, sizeof(msg),
                   "re-exported namespace '%s' collides with an item in "
                   "module '%s'",
                   name, rec_display_name(rec));
    loader_error(L, "E0100", rec->path, span, msg);
    return -1;
  }
  ExportNs *grown = (ExportNs *)realloc(
      rec->exports.nss, (rec->exports.n_nss + 1u) * sizeof(ExportNs));
  if (grown == NULL) {
    return -1;
  }
  rec->exports.nss = grown;
  ExportNs *dst = &rec->exports.nss[rec->exports.n_nss++];
  dst->name = name;
  dst->target = target;
  return 0;
}

/* Build a module's public export table (own pub items plus `pub` re-exports)
 * from its dependency exports. */
static int build_exports_rec(Loader *L, ModuleRec *rec) {
  if (rec == NULL || rec->exports.built) {
    return 0;
  }
  if (rec->exports.building) {
    return 0;
  }
  rec->exports.building = 1;
  if (rec->mod != NULL) {
    for (size_t i = 0; i < rec->mod->n_items; i++) {
      LangItem *it = rec->mod->items[i];
      if (it == NULL || it->name == NULL || !it->is_pub ||
          !item_is_exportable_kind(it->kind)) {
        continue;
      }
      if (export_add_item(L, rec, it->name, rec, it, it->name_span, 0) != 0) {
        rec->exports.building = 0;
        return -1;
      }
    }
  }
  for (size_t i = 0; i < rec->n_links; i++) {
    ImportLink *link = &rec->links[i];
    ModuleRec *target = link->target;
    if (build_exports_rec(L, target) != 0) {
      rec->exports.building = 0;
      return -1;
    }
    if (!link->is_pub) {
      continue;
    }
    if (link->is_wildcard) {
      for (size_t k = 0; k < target->exports.n_items; k++) {
        const ExportItem *e = &target->exports.items[k];
        if (export_add_item(L, rec, e->name, e->owner, e->item, link->span,
                            1) != 0) {
          rec->exports.building = 0;
          return -1;
        }
      }
      for (size_t k = 0; k < target->exports.n_nss; k++) {
        const ExportNs *ns = &target->exports.nss[k];
        if (export_add_ns(L, rec, ns->name, ns->target, link->span, 1) != 0) {
          rec->exports.building = 0;
          return -1;
        }
      }
    } else if (link->alias != NULL) {
      if (export_add_ns(L, rec, link->alias, target, link->span, 1) != 0) {
        rec->exports.building = 0;
        return -1;
      }
    }
  }
  rec->exports.building = 0;
  rec->exports.built = 1;
  return 0;
}

static ImportLink *rec_find_link_alias(ModuleRec *rec, const char *alias) {
  if (rec == NULL || alias == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < rec->n_links; i++) {
    ImportLink *link = &rec->links[i];
    if (!link->is_wildcard && link->alias != NULL &&
        strcmp(link->alias, alias) == 0) {
      return link;
    }
  }
  return NULL;
}

static ScopeItem *wild_item_find(ModuleRec *rec, const char *name) {
  if (rec == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < rec->n_wild_items; i++) {
    if (rec->wild_items[i].name != NULL &&
        strcmp(rec->wild_items[i].name, name) == 0) {
      return &rec->wild_items[i];
    }
  }
  return NULL;
}

static ScopeNs *wild_ns_find(ModuleRec *rec, const char *name) {
  if (rec == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < rec->n_wild_nss; i++) {
    if (rec->wild_nss[i].name != NULL &&
        strcmp(rec->wild_nss[i].name, name) == 0) {
      return &rec->wild_nss[i];
    }
  }
  return NULL;
}

static int wildcard_has_private_name(ModuleRec *rec, const char *name,
                                     const char **module_out) {
  if (rec == NULL || name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < rec->n_links; i++) {
    ImportLink *link = &rec->links[i];
    if (!link->is_wildcard || link->target == NULL ||
        link->target->mod == NULL) {
      continue;
    }
    ModuleRec *target = link->target;
    for (size_t k = 0; k < target->mod->n_items; k++) {
      LangItem *it = target->mod->items[k];
      if (it == NULL || it->name == NULL || item_is_test(it) ||
          !item_is_exportable_kind(it->kind) || it->is_pub) {
        continue;
      }
      if (strcmp(it->name, name) == 0) {
        if (module_out != NULL) {
          *module_out = rec_display_name(target);
        }
        return 1;
      }
    }
  }
  return 0;
}

/* Prepare per-module import bindings: detect alias collisions, build
 * wildcard-imported item/namespace scopes, and verify namespace/exports. */
static int prepare_scopes(Loader *L, ModuleRec *rec) {
  if (rec == NULL || rec->scope_ready) {
    return 0;
  }
  for (size_t i = 0; i < rec->n_links; i++) {
    ImportLink *link = &rec->links[i];
    if (link->is_wildcard || link->alias == NULL) {
      continue;
    }
    for (size_t j = 0; j < i; j++) {
      ImportLink *prev = &rec->links[j];
      if (!prev->is_wildcard && prev->alias != NULL &&
          strcmp(prev->alias, link->alias) == 0) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg),
                       "import alias '%s' collides with an earlier import",
                       link->alias);
        loader_error(L, "E0100", rec->path, link->span, msg);
        return -1;
      }
    }
    if (rec_find_own_item(rec, link->alias) != NULL) {
      char msg[256];
      (void)snprintf(msg, sizeof(msg),
                     "import alias '%s' collides with a declaration in this "
                     "module",
                     link->alias);
      loader_error(L, "E0100", rec->path, link->span, msg);
      return -1;
    }
  }
  for (size_t i = 0; i < rec->n_links; i++) {
    ImportLink *link = &rec->links[i];
    if (!link->is_wildcard || link->target == NULL) {
      continue;
    }
    ModuleRec *target = link->target;
    for (size_t k = 0; k < target->exports.n_items; k++) {
      const ExportItem *e = &target->exports.items[k];
      if (rec_find_own_item(rec, e->name) != NULL) {
        continue; /* local declarations shadow wildcard imports */
      }
      if (rec_find_link_alias(rec, e->name) != NULL) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg),
                       "wildcard-imported name '%s' collides with an import "
                       "alias",
                       e->name);
        loader_error(L, "E0100", rec->path, link->span, msg);
        return -1;
      }
      ScopeItem *ex = wild_item_find(rec, e->name);
      if (ex != NULL) {
        if (ex->owner == e->owner && ex->item == e->item) {
          continue;
        }
        char msg[256];
        (void)snprintf(msg, sizeof(msg),
                       "wildcard-imported name '%s' is ambiguous between "
                       "multiple imports",
                       e->name);
        loader_error(L, "E0100", rec->path, link->span, msg);
        return -1;
      }
      if (wild_ns_find(rec, e->name) != NULL) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg),
                       "wildcard-imported name '%s' collides with an imported "
                       "namespace",
                       e->name);
        loader_error(L, "E0100", rec->path, link->span, msg);
        return -1;
      }
      ScopeItem *grown = (ScopeItem *)realloc(
          rec->wild_items,
          (rec->n_wild_items + 1u) * sizeof(ScopeItem));
      if (grown == NULL) {
        return -1;
      }
      rec->wild_items = grown;
      ScopeItem *dst = &rec->wild_items[rec->n_wild_items++];
      dst->name = e->name;
      dst->owner = e->owner;
      dst->item = e->item;
      dst->via = link;
    }
    for (size_t k = 0; k < target->exports.n_nss; k++) {
      const ExportNs *ns = &target->exports.nss[k];
      if (rec_find_own_item(rec, ns->name) != NULL) {
        continue;
      }
      if (rec_find_link_alias(rec, ns->name) != NULL) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg),
                       "wildcard-imported namespace '%s' collides with an "
                       "import alias",
                       ns->name);
        loader_error(L, "E0100", rec->path, link->span, msg);
        return -1;
      }
      ScopeNs *ex = wild_ns_find(rec, ns->name);
      if (ex != NULL) {
        if (ex->target == ns->target) {
          continue;
        }
        char msg[256];
        (void)snprintf(msg, sizeof(msg),
                       "wildcard-imported namespace '%s' collides with "
                       "another import",
                       ns->name);
        loader_error(L, "E0100", rec->path, link->span, msg);
        return -1;
      }
      if (wild_item_find(rec, ns->name) != NULL) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg),
                       "wildcard-imported namespace '%s' collides with an "
                       "imported item",
                       ns->name);
        loader_error(L, "E0100", rec->path, link->span, msg);
        return -1;
      }
      ScopeNs *grown = (ScopeNs *)realloc(
          rec->wild_nss, (rec->n_wild_nss + 1u) * sizeof(ScopeNs));
      if (grown == NULL) {
        return -1;
      }
      rec->wild_nss = grown;
      ScopeNs *dst = &rec->wild_nss[rec->n_wild_nss++];
      dst->name = ns->name;
      dst->target = ns->target;
      dst->via = link;
    }
  }
  rec->scope_ready = 1;
  return 0;
}

typedef struct RefResult {
  ModuleRec *owner;
  LangItem *item;
  const char *item_name;
  const char *variant;
} RefResult;

/* True when `m` privately wildcard-imported a name that its own importers
 * cannot reach (the private wildcard import is not re-exported). */
static int private_wildcard_exports(ModuleRec *m, const char *name) {
  if (m == NULL || name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < m->n_links; i++) {
    ImportLink *link = &m->links[i];
    if (!link->is_wildcard || link->is_pub || link->target == NULL) {
      continue;
    }
    if (export_find_item(link->target, name) != NULL) {
      return 1;
    }
  }
  return 0;
}

/* Resolve `parts` inside module `base` through its public exports. When
 * `allow_private_own` is set, the base module's own private declarations are
 * accepted (used for `self::` lookups in the defining module). On failure,
 * *priv_owner and *priv_name are set when a matching private item or private
 * import alias was found so callers can emit E0371 rather than E0100. */
static int module_resolve(ModuleRec *base, const char *const *parts,
                          size_t count, int allow_private_own,
                          RefResult *out, ModuleRec **priv_owner,
                          const char **priv_name) {
  memset(out, 0, sizeof(*out));
  *priv_owner = NULL;
  *priv_name = NULL;
  if (base == NULL || parts == NULL || count == 0) {
    return 0;
  }
  ModuleRec *m = base;
  size_t i = 0;
  while (i < count) {
    const char *seg = parts[i];
    int last = (i + 1u == count);
    if (!last) {
      ModuleRec *ns = export_find_ns(m, seg);
      if (ns != NULL) {
        m = ns;
        i++;
        continue;
      }
      ExportItem *e = export_find_item(m, seg);
      if (e != NULL) {
        if (count - i == 2u && e->item != NULL &&
            e->item->kind == LANG_ITEM_ENUM) {
          out->owner = e->owner;
          out->item = e->item;
          out->item_name = e->name;
          out->variant = parts[i + 1u];
          return 1;
        }
        return 0;
      }
      if (allow_private_own) {
        LangItem *own = rec_find_own_item(m, seg);
        if (own != NULL) {
          if (count - i == 2u && own->kind == LANG_ITEM_ENUM) {
            out->owner = m;
            out->item = own;
            out->item_name = seg;
            out->variant = parts[i + 1u];
            return 1;
          }
          return 0;
        }
      } else if (priv_owner != NULL) {
        LangItem *own = rec_find_own_item(m, seg);
        if (own != NULL) {
          *priv_owner = m;
          *priv_name = seg;
          return 0;
        }
        ImportLink *nl = rec_find_link_alias(m, seg);
        if (nl != NULL && !nl->is_pub) {
          *priv_owner = m;
          *priv_name = seg;
          return 0;
        }
        if (private_wildcard_exports(m, seg)) {
          *priv_owner = m;
          *priv_name = seg;
        }
      }
      return 0;
    }
    ExportItem *e = export_find_item(m, seg);
    if (e != NULL) {
      out->owner = e->owner;
      out->item = e->item;
      out->item_name = e->name;
      return 1;
    }
    if (allow_private_own) {
      LangItem *own = rec_find_own_item(m, seg);
      if (own != NULL) {
        out->owner = m;
        out->item = own;
        out->item_name = seg;
        return 1;
      }
    } else if (priv_owner != NULL) {
      LangItem *own = rec_find_own_item(m, seg);
      if (own != NULL) {
        *priv_owner = m;
        *priv_name = seg;
        return 0;
      }
      ImportLink *nl = rec_find_link_alias(m, seg);
      if (nl != NULL && !nl->is_pub) {
        *priv_owner = m;
        *priv_name = seg;
        return 0;
      }
      if (private_wildcard_exports(m, seg)) {
        *priv_owner = m;
        *priv_name = seg;
      }
    }
    return 0;
  }
  return 0;
}

static int resolve_current(ModuleRec *rec, const char *const *parts,
                           size_t count, RefResult *out,
                           ModuleRec **priv_owner, const char **priv_name) {
  memset(out, 0, sizeof(*out));
  *priv_owner = NULL;
  *priv_name = NULL;
  if (rec == NULL || parts == NULL || count == 0) {
    return 0;
  }
  const char *first = parts[0];
  if (count == 1) {
    LangItem *own = rec_find_own_item(rec, first);
    if (own != NULL) {
      out->owner = rec;
      out->item = own;
      out->item_name = first;
      return 1;
    }
    ScopeItem *wi = wild_item_find(rec, first);
    if (wi != NULL) {
      out->owner = wi->owner;
      out->item = wi->item;
      out->item_name = wi->name;
      return 1;
    }
    return 0;
  }
  ImportLink *link = rec_find_link_alias(rec, first);
  if (link != NULL) {
    return module_resolve(link->target, parts + 1, count - 1u, 0, out,
                          priv_owner, priv_name);
  }
  ScopeNs *wns = wild_ns_find(rec, first);
  if (wns != NULL) {
    return module_resolve(wns->target, parts + 1, count - 1u, 0, out,
                          priv_owner, priv_name);
  }
  LangItem *own = rec_find_own_item(rec, first);
  if (own != NULL && count == 2u && own->kind == LANG_ITEM_ENUM) {
    out->owner = rec;
    out->item = own;
    out->item_name = first;
    out->variant = parts[1];
    return 1;
  }
  return 0;
}

/* Parent module of `path` follows the file/directory convention: module
 * `a/b.lore` has parent `a.lore`. Returns NULL when the convention does not
 * identify a file. */
static char *parent_module_path(const char *path) {
  if (path == NULL) {
    return NULL;
  }
  char *dir = dirname_dup(path);
  if (dir == NULL) {
    return NULL;
  }
  const char *slash = strrchr(dir, '/');
  if (slash == NULL || slash == dir) {
    free(dir);
    return NULL;
  }
  const char *base = slash + 1;
  if (base[0] == '\0') {
    free(dir);
    return NULL;
  }
  size_t parent_len = (size_t)(slash - dir);
  size_t base_len = strlen(base);
  char *out = (char *)malloc(parent_len + 1u + base_len + 5u + 1u);
  if (out == NULL) {
    free(dir);
    return NULL;
  }
  memcpy(out, dir, parent_len);
  out[parent_len] = '/';
  memcpy(out + parent_len + 1u, base, base_len);
  memcpy(out + parent_len + 1u + base_len, ".lore", 6u);
  free(dir);
  return out;
}

static ModuleRec *find_parent_rec(ModuleRec *rec, unsigned levels) {
  if (rec == NULL || rec->loader == NULL) {
    return NULL;
  }
  ModuleRec *cur = rec;
  for (unsigned i = 0; i < levels; i++) {
    char *cand = parent_module_path(cur->path);
    if (cand == NULL) {
      return NULL;
    }
    char *canon = canonical_dup(cand);
    free(cand);
    if (canon == NULL) {
      return NULL;
    }
    ModuleRec *parent = find_rec(rec->loader, canon);
    free(canon);
    if (parent == NULL) {
      return NULL;
    }
    cur = parent;
  }
  return cur;
}

static int resolve_path(ModuleRec *rec, const LangNamePath *path,
                        RefResult *out, ModuleRec **priv_owner,
                        const char **priv_name) {
  memset(out, 0, sizeof(*out));
  *priv_owner = NULL;
  *priv_name = NULL;
  if (path == NULL || path->parts == NULL || path->count == 0) {
    return 0;
  }
  const char *first = path->parts[0];
  if (strcmp(first, "self") == 0) {
    if (path->count < 2u) {
      return 0;
    }
    return resolve_current(rec, path->parts + 1, path->count - 1u, out,
                           priv_owner, priv_name);
  }
  if (strcmp(first, "super") == 0) {
    size_t levels = 0;
    while (levels < path->count &&
           strcmp(path->parts[levels], "super") == 0) {
      levels++;
    }
    if (levels >= path->count) {
      return 0;
    }
    ModuleRec *parent = find_parent_rec(rec, (unsigned)levels);
    if (parent == NULL) {
      return 0;
    }
    return module_resolve(parent, path->parts + levels,
                          path->count - levels, 0, out, priv_owner,
                          priv_name);
  }
  return resolve_current(rec, path->parts, path->count, out, priv_owner,
                         priv_name);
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

static void apply_ref(LangNamePath *path, const RefResult *r) {
  if (path == NULL || path->parts == NULL || path->count == 0 ||
      r == NULL || r->owner == NULL) {
    return;
  }
  const char *mapped = mangled_for(r->owner, r->item_name);
  if (mapped == NULL) {
    return;
  }
  if (r->variant != NULL) {
    path->parts[0] = mapped;
    if (path->count >= 2u) {
      path->parts[1] = r->variant;
    }
    path->count = 2u;
  } else {
    path->parts[0] = mapped;
    path->count = 1u;
  }
}

static void rewrite_named_path(ModuleRec *rec, LangNamePath *path,
                               RewriteCtx ctx) {
  (void)ctx;
  if (rec == NULL || path == NULL || path->parts == NULL ||
      path->count == 0) {
    return;
  }
  RefResult r;
  ModuleRec *priv_owner = NULL;
  const char *priv_name = NULL;
  if (resolve_path(rec, path, &r, &priv_owner, &priv_name)) {
    apply_ref(path, &r);
    return;
  }
  if (priv_owner != NULL) {
    char msg[256];
    (void)snprintf(msg, sizeof(msg), "item '%s' is private in module '%s'",
                   priv_name != NULL ? priv_name : "?",
                   rec_display_name(priv_owner));
    loader_error(rec->loader, "E0371", rec->path, path->span, msg);
  }
}

/* Check a public declaration's exposed types do not leak module-private types.
 * `ctx` supplies generic parameter names when checking a generic item. */
static int is_generic_name(const LangItem *ctx, const char *name) {
  if (ctx == NULL || name == NULL) {
    return 0;
  }
  for (size_t i = 0; i < ctx->n_generics; i++) {
    if (ctx->generics[i].name != NULL &&
        strcmp(ctx->generics[i].name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int check_pub_type_refs(ModuleRec *rec, LangType *t,
                               const LangItem *ctx) {
  if (t == NULL) {
    return 0;
  }
  if (t->kind == LANG_TYPE_NAMED) {
    LangNamePath *path = &t->path;
    if (path->parts != NULL && path->count == 1u) {
      LangTypeKind bk;
      const char *name = path->parts[0];
      if (name != NULL && !lang_builtin_type_kind(name, &bk) &&
          !is_generic_name(ctx, name)) {
        LangItem *own = rec_find_own_item(rec, name);
        if (own != NULL && item_is_exportable_kind(own->kind) &&
            !own->is_pub) {
          char msg[256];
          (void)snprintf(msg, sizeof(msg),
                         "public interface exposes private type '%s'", name);
          loader_error(rec->loader, "E0371", rec->path, path->span, msg);
          return -1;
        }
        const char *modname = NULL;
        if (own == NULL &&
            wildcard_has_private_name(rec, name, &modname)) {
          char msg[256];
          (void)snprintf(msg, sizeof(msg),
                         "public interface exposes private type '%s' from "
                         "module '%s'",
                         name, modname != NULL ? modname : "?");
          loader_error(rec->loader, "E0371", rec->path, path->span, msg);
          return -1;
        }
      }
    } else if (path->parts != NULL && path->count >= 2u) {
      RefResult r;
      ModuleRec *priv_owner = NULL;
      const char *priv_name = NULL;
      if (!resolve_path(rec, path, &r, &priv_owner, &priv_name) &&
          priv_owner != NULL) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg),
                       "public interface exposes private item '%s' from "
                       "module '%s'",
                       priv_name != NULL ? priv_name : "?",
                       rec_display_name(priv_owner));
        loader_error(rec->loader, "E0371", rec->path, path->span, msg);
        return -1;
      }
    }
  }
  if (t->elem != NULL && check_pub_type_refs(rec, t->elem, ctx) != 0) {
    return -1;
  }
  for (size_t i = 0; i < t->n_generic_args; i++) {
    if (check_pub_type_refs(rec, t->generic_args[i], ctx) != 0) {
      return -1;
    }
  }
  for (size_t i = 0; i < t->n_param_types; i++) {
    if (check_pub_type_refs(rec, t->param_types[i], ctx) != 0) {
      return -1;
    }
  }
  if (t->return_type != NULL &&
      check_pub_type_refs(rec, t->return_type, ctx) != 0) {
    return -1;
  }
  return 0;
}

static int validate_pub_item(ModuleRec *rec, const LangItem *it) {
  if (it == NULL || !it->is_pub) {
    return 0;
  }
  switch (it->kind) {
    case LANG_ITEM_FN:
      for (size_t i = 0; i < it->as.fn.n_params; i++) {
        if (check_pub_type_refs(rec, it->as.fn.params[i].type, it) != 0) {
          return -1;
        }
      }
      if (check_pub_type_refs(rec, it->as.fn.return_type, it) != 0) {
        return -1;
      }
      break;
    case LANG_ITEM_EXTERN:
      for (size_t i = 0; i < it->as.extern_decl.n_params; i++) {
        if (check_pub_type_refs(rec, it->as.extern_decl.params[i].type,
                                it) != 0) {
          return -1;
        }
      }
      if (check_pub_type_refs(rec, it->as.extern_decl.return_type, it) !=
          0) {
        return -1;
      }
      break;
    case LANG_ITEM_STRUCT:
      for (size_t i = 0; i < it->as.struct_decl.n_fields; i++) {
        if (check_pub_type_refs(rec, it->as.struct_decl.fields[i].type,
                                it) != 0) {
          return -1;
        }
      }
      break;
    case LANG_ITEM_ENUM:
      for (size_t i = 0; i < it->as.enum_decl.n_variants; i++) {
        const LangVariant *v = &it->as.enum_decl.variants[i];
        for (size_t k = 0; k < v->n_payload; k++) {
          if (check_pub_type_refs(rec, v->payload[k], it) != 0) {
            return -1;
          }
        }
      }
      break;
    case LANG_ITEM_TYPE:
      if (check_pub_type_refs(rec, it->as.type_decl.type, it) != 0) {
        return -1;
      }
      break;
    case LANG_ITEM_CONST:
    case LANG_ITEM_GLOBAL:
      if (check_pub_type_refs(rec, it->as.const_decl.type, it) != 0) {
        return -1;
      }
      break;
    case LANG_ITEM_TRAIT:
      for (size_t i = 0; i < it->as.methods.n_methods; i++) {
        if (validate_pub_item(rec, it->as.methods.methods[i]) != 0) {
          return -1;
        }
      }
      break;
    default:
      break;
  }
  return 0;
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
  for (size_t i = 0; i < pat->n_subpatterns; i++) {
    rewrite_pattern(rec, &pat->subpatterns[i]);
  }
}

static void rewrite_expr(ModuleRec *rec, LangExpr *e);

static void rewrite_path_expr(ModuleRec *rec, LangExpr *e) {
  LangNamePath *path = &e->as.path.path;
  if (path->parts == NULL || path->count == 0) {
    return;
  }
  rewrite_named_path(rec, path, RW_EXPR);
  if (path->count == 1u && path->parts != NULL) {
    e->kind = LANG_EXPR_IDENT;
    e->as.ident.name = path->parts[0];
  }
}

static void rewrite_expr(ModuleRec *rec, LangExpr *e) {
  if (e == NULL) {
    return;
  }
  switch (e->kind) {
    case LANG_EXPR_IDENT: {
      const char *name = e->as.ident.name;
      if (name == NULL) {
        break;
      }
      LangItem *own = rec_find_own_item(rec, name);
      if (own != NULL) {
        const char *mapped = mangled_for(rec, name);
        if (mapped != NULL) {
          e->as.ident.name = mapped;
        }
        break;
      }
      ScopeItem *wi = wild_item_find(rec, name);
      if (wi != NULL) {
        const char *mapped = mangled_for(wi->owner, wi->name);
        if (mapped != NULL) {
          e->as.ident.name = mapped;
        }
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
        rewrite_expr(rec, st->as.unchecked_stmt.requires);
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
      if (it->kind == LANG_ITEM_IMPL && it->name != NULL) {
        LangNamePath tp;
        memset(&tp, 0, sizeof(tp));
        const char *one[1];
        one[0] = it->name;
        tp.parts = one;
        tp.count = 1;
        tp.span = it->name_span;
        rewrite_named_path(rec, &tp, RW_TYPE);
        if (tp.count == 1 && tp.parts != NULL && tp.parts[0] != NULL) {
          it->name = tp.parts[0];
        }
      }
      rewrite_type(rec, it->as.methods.for_type);
      for (size_t sb = 0; sb < it->n_supertraits; sb++) {
        rewrite_named_path(rec, &it->supertraits[sb].path, RW_TYPE);
      }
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
                           ModuleRec *target, const LangImport *imp,
                           char *display) {
  ImportLink *grown = (ImportLink *)realloc(
      rec->links, (rec->n_links + 1u) * sizeof(ImportLink));
  if (grown == NULL) {
    return -1;
  }
  rec->links = grown;
  char *a = NULL;
  if (alias != NULL) {
    a = xstrdup(alias);
    if (a == NULL) {
      return -1;
    }
  }
  ImportLink *dst = &rec->links[rec->n_links];
  memset(dst, 0, sizeof(*dst));
  dst->alias = a;
  dst->target = target;
  dst->display = display;
  dst->span = imp->span;
  dst->is_wildcard = imp->is_wildcard;
  dst->is_pub = imp->is_pub;
  dst->is_use = imp->is_use;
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
    const char *alias_default = NULL;
    char *display = NULL;
    char *resolved =
        resolve_import(rec->path, imp, &alias_default, &display);
    if (resolved == NULL) {
      char msg[256];
      (void)snprintf(msg, sizeof(msg), "cannot resolve import '%s'",
                     display != NULL ? display : "");
      loader_error(L, "E0341", rec->path, imp->span, msg);
      free(display);
      return -1;
    }
    const char *alias = imp->alias != NULL ? imp->alias : alias_default;
    ModuleRec *existing = find_rec(L, resolved);
    ModuleRec *target = NULL;
    if (existing != NULL) {
      if (existing->visiting) {
        char msg[256];
        (void)snprintf(msg, sizeof(msg), "import cycle involving '%s'",
                       existing->name != NULL ? existing->name : resolved);
        loader_error(L, "E0340", rec->path, imp->span, msg);
        free(resolved);
        free(display);
        return -1;
      }
      target = existing;
      free(resolved);
    } else {
      target = load_module_rec(L, resolved, alias, NULL, 0, NULL, 0);
      free(resolved);
      if (target == NULL || L->failed) {
        free(display);
        return -1;
      }
    }
    if (add_import_link(rec, imp->is_wildcard ? NULL : alias, target, imp,
                        display) != 0) {
      free(display);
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
  rec->loader = L;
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
      if (rec->mod->uses_interpolation) {
        merged->uses_interpolation = 1;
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
  /* Record private names reachable through wildcard imports so sema can
   * distinguish private (E0371) from undefined (E0100) for unqualified
   * references. */
  size_t n_priv = 0;
  for (size_t r = 0; r < L->n_recs; r++) {
    ModuleRec *rec = L->recs[r];
    for (size_t l = 0; l < rec->n_links; l++) {
      ImportLink *link = &rec->links[l];
      if (!link->is_wildcard || link->target == NULL ||
          link->target->mod == NULL) {
        continue;
      }
      for (size_t k = 0; k < link->target->mod->n_items; k++) {
        LangItem *it = link->target->mod->items[k];
        if (it != NULL && it->name != NULL && !it->is_pub &&
            !item_is_test(it) && item_is_exportable_kind(it->kind)) {
          n_priv++;
        }
      }
    }
  }
  if (n_priv > 0) {
    LangPrivateImport *pimps = (LangPrivateImport *)lang_arena_alloc(
        &merged->arena, n_priv * sizeof(LangPrivateImport));
    if (pimps == NULL) {
      free(items);
      lang_arena_free(&merged->arena);
      free(merged);
      return NULL;
    }
    size_t pi = 0;
    for (size_t r = 0; r < L->n_recs; r++) {
      ModuleRec *rec = L->recs[r];
      for (size_t l = 0; l < rec->n_links; l++) {
        ImportLink *link = &rec->links[l];
        if (!link->is_wildcard || link->target == NULL ||
            link->target->mod == NULL) {
          continue;
        }
        for (size_t k = 0; k < link->target->mod->n_items; k++) {
          LangItem *it = link->target->mod->items[k];
          if (it == NULL || it->name == NULL || it->is_pub ||
              item_is_test(it) || !item_is_exportable_kind(it->kind)) {
            continue;
          }
          const char *pname = it->name;
          ModuleRec *tgt = link->target;
          if (tgt->name != NULL && tgt->renames != NULL) {
            for (size_t z = 0; z < tgt->n_renames; z++) {
              if (strcmp(tgt->renames[z].new_name, it->name) == 0) {
                pname = tgt->renames[z].old_name;
                break;
              }
            }
          }
          pimps[pi].name = lang_arena_strndup(&merged->arena, pname,
                                              strlen(pname));
          const char *mn = rec_display_name(link->target);
          pimps[pi].module = lang_arena_strndup(&merged->arena, mn,
                                                strlen(mn));
          const char *sp = rec->path != NULL ? rec->path : "";
          pimps[pi].src_path = lang_arena_strndup(&merged->arena, sp,
                                                  strlen(sp));
          if (pimps[pi].name == NULL || pimps[pi].module == NULL ||
              pimps[pi].src_path == NULL) {
            free(items);
            lang_arena_free(&merged->arena);
            free(merged);
            return NULL;
          }
          pi++;
        }
      }
    }
    merged->private_imports = pimps;
    merged->n_private_imports = pi;
  }
  return merged;
}

static void free_rec(ModuleRec *rec) {
  if (rec == NULL) {
    return;
  }
  for (size_t i = 0; i < rec->n_links; i++) {
    free(rec->links[i].alias);
    free(rec->links[i].display);
  }
  free(rec->links);
  free(rec->exports.items);
  free(rec->exports.nss);
  free(rec->wild_items);
  free(rec->wild_nss);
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
  /* Compute public export tables (own pub items + pub re-exports). */
  for (size_t i = 0; i < L->n_recs; i++) {
    if (build_exports_rec(L, L->recs[i]) != 0) {
      loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
      free(prog->root_path);
      free(prog);
      return -1;
    }
    if (L->failed) {
      free(prog->root_path);
      free(prog);
      return -1;
    }
  }
  /* Resolve import bindings and reject alias/wildcard collisions. */
  for (size_t i = 0; i < L->n_recs; i++) {
    if (prepare_scopes(L, L->recs[i]) != 0 || L->failed) {
      free(prog->root_path);
      free(prog);
      return -1;
    }
  }
  /* Enforce that public interfaces do not expose private declarations. */
  for (size_t i = 0; i < L->n_recs; i++) {
    ModuleRec *rec = L->recs[i];
    if (rec->mod == NULL) {
      continue;
    }
    for (size_t k = 0; k < rec->mod->n_items; k++) {
      if (validate_pub_item(rec, rec->mod->items[k]) != 0 || L->failed) {
        free(prog->root_path);
        free(prog);
        return -1;
      }
    }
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
    if (rewrite_module(L->recs[i]) != 0 || L->failed) {
      if (!L->failed) {
        loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
      }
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
  size_t n_edges = 0;
  for (size_t i = 0; i < L->n_recs; i++) {
    n_edges += L->recs[i]->n_links;
  }
  if (n_edges > 0) {
    prog->edge_from = (size_t *)calloc(n_edges, sizeof(size_t));
    prog->edge_to = (size_t *)calloc(n_edges, sizeof(size_t));
    if (prog->edge_from == NULL || prog->edge_to == NULL) {
      loader_error(L, "E0001", root->path, (LangSpan){0}, "out of memory");
      lang_program_free(prog);
      return -1;
    }
    size_t e = 0;
    for (size_t i = 0; i < L->n_recs; i++) {
      ModuleRec *rec = L->recs[i];
      for (size_t l = 0; l < rec->n_links; l++) {
        ModuleRec *target = rec->links[l].target;
        if (target == NULL) {
          continue;
        }
        size_t to = L->n_recs;
        for (size_t k = 0; k < L->n_recs; k++) {
          if (L->recs[k] == target) {
            to = k;
            break;
          }
        }
        if (to < L->n_recs) {
          prog->edge_from[e] = i;
          prog->edge_to[e] = to;
          e++;
        }
      }
    }
    prog->n_edges = e;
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
    /* link_program may have freed the root module? Modules remain owned by
     * records until transfer, so free_rec cleans everything up. */
    for (size_t i = 0; i < L.n_recs; i++) {
      free_rec(L.recs[i]);
    }
    free(L.recs);
    return 1;
  }
  /* Free the ModuleRec wrappers (owned LangModule pointers transferred). */
  for (size_t i = 0; i < L.n_recs; i++) {
    free_rec(L.recs[i]);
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

const char *lang_program_module_path(const LangProgram *prog, size_t index) {
  if (prog == NULL || prog->owned == NULL || index >= prog->n_owned ||
      prog->owned[index] == NULL) {
    return NULL;
  }
  return prog->owned[index]->path;
}

size_t lang_program_import_edge_count(const LangProgram *prog) {
  return prog != NULL ? prog->n_edges : 0;
}

int lang_program_import_edge(const LangProgram *prog, size_t index,
                             size_t *from_index, size_t *to_index) {
  if (prog == NULL || index >= prog->n_edges || prog->edge_from == NULL ||
      prog->edge_to == NULL) {
    return -1;
  }
  if (from_index != NULL) {
    *from_index = prog->edge_from[index];
  }
  if (to_index != NULL) {
    *to_index = prog->edge_to[index];
  }
  return 0;
}

void lang_program_free(LangProgram *prog) {
  if (prog == NULL) {
    return;
  }
  free(prog->edge_from);
  free(prog->edge_to);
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
