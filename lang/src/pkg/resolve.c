#include "pkg/pkg_internal.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *dup_str(const char *s) {
  if (s == NULL) {
    return NULL;
  }
  size_t n = strlen(s);
  char *p = (char *)malloc(n + 1);
  if (p != NULL) {
    memcpy(p, s, n + 1);
  }
  return p;
}

static char **dup_strlist(char *const *src, size_t n) {
  if (n == 0) {
    return NULL;
  }
  char **out = (char **)calloc(n, sizeof(char *));
  if (out == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < n; i++) {
    out[i] = dup_str(src[i]);
    if (out[i] == NULL) {
      for (size_t j = 0; j < i; j++) {
        free(out[j]);
      }
      free(out);
      return NULL;
    }
  }
  return out;
}

static void node_free(PkgNode *n) {
  free(n->name);
  free(n->version);
  free(n->entry);
  free(n->compiler);
  for (size_t i = 0; i < n->n_features; i++) {
    free(n->features[i]);
  }
  free(n->features);
  for (size_t i = 0; i < n->n_deps; i++) {
    free(n->dep_names[i]);
  }
  free(n->dep_names);
  free(n->abs_path);
  free(n->rel_path);
  memset(n, 0, sizeof(*n));
}

void pkg_graph_free(PkgGraph *g) {
  if (g == NULL) {
    return;
  }
  for (size_t i = 0; i < g->n_nodes; i++) {
    node_free(&g->nodes[i]);
  }
  free(g->nodes);
  free(g->root_dir);
  free(g->root_input);
  memset(g, 0, sizeof(*g));
}

PkgNode *pkg_graph_find(const PkgGraph *g, const char *name) {
  for (size_t i = 0; i < g->n_nodes; i++) {
    if (strcmp(g->nodes[i].name, name) == 0) {
      return &g->nodes[i];
    }
  }
  return NULL;
}

static int compare_rel_paths(const char *root, const char *target, char *out,
                             size_t out_sz) {
  const char *rp = root;
  const char *tp = target;
  const char *last_common_r = root;
  const char *last_common_t = target;
  while (*rp == '/' && rp[1] != '\0') {
    rp++;
  }
  while (*tp == '/' && tp[1] != '\0') {
    tp++;
  }
  for (;;) {
    const char *re = rp;
    while (*re != '\0' && *re != '/') {
      re++;
    }
    const char *te = tp;
    while (*te != '\0' && *te != '/') {
      te++;
    }
    size_t rl = (size_t)(re - rp);
    size_t tl = (size_t)(te - tp);
    if (rl != tl || memcmp(rp, tp, rl) != 0) {
      break;
    }
    last_common_r = re;
    last_common_t = te;
    if (*re == '\0' || *te == '\0') {
      break;
    }
    rp = re + 1;
    tp = te + 1;
  }
  size_t pos = 0;
  const char *r = last_common_r;
  while (*r != '\0') {
    if (*r == '/') {
      if (pos + 3 >= out_sz) {
        return 0;
      }
      memcpy(out + pos, "../", 3);
      pos += 3;
    }
    r++;
  }
  const char *t = last_common_t;
  while (*t == '/') {
    t++;
  }
  if (*t != '\0') {
    size_t tl = strlen(t);
    if (pos > 0) {
      if (pos + 1 + tl >= out_sz) {
        return 0;
      }
      out[pos++] = '/';
    } else if (tl + 1 > out_sz) {
      return 0;
    }
    memcpy(out + pos, t, tl);
    pos += tl;
  }
  if (pos == 0) {
    if (out_sz < 2) {
      return 0;
    }
    out[0] = '.';
    out[1] = '\0';
    return 1;
  }
  if (pos >= out_sz) {
    return 0;
  }
  out[pos] = '\0';
  /* Normalize redundant slashes/dots defensively. */
  char norm[PKG_PATH_MAX];
  if (!pkg_normalize_rel(out, norm, sizeof(norm), 0)) {
    return 0;
  }
  if (strlen(norm) >= out_sz) {
    return 0;
  }
  strcpy(out, norm);
  return 1;
}

typedef struct {
  PkgNode *stack[PKG_MAX_DEPTH];
  size_t depth;
} ResolveCtx;

static int node_add(PkgGraph *g, const LangManifest *m, const char *abs_path,
                    const char *rel_path, int is_root, PkgNode **out,
                    char *err, size_t err_sz) {
  if (g->n_nodes == g->cap) {
    size_t ncap = g->cap == 0 ? 8 : g->cap * 2;
    PkgNode *nn = (PkgNode *)realloc(g->nodes, ncap * sizeof(PkgNode));
    if (nn == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
    g->nodes = nn;
    g->cap = ncap;
  }
  PkgNode *n = &g->nodes[g->n_nodes];
  memset(n, 0, sizeof(*n));
  n->name = dup_str(m->name);
  n->version = dup_str(m->version);
  n->entry = dup_str(m->entry);
  n->compiler = dup_str(m->compiler);
  n->features = dup_strlist(m->features, m->n_features);
  n->n_features = m->n_features;
  if (m->n_deps > 0) {
    n->dep_names = (char **)calloc(m->n_deps, sizeof(char *));
    if (n->dep_names != NULL) {
      for (size_t i = 0; i < m->n_deps; i++) {
        n->dep_names[i] = dup_str(m->deps[i].name);
      }
      n->n_deps = m->n_deps;
    }
  }
  n->abs_path = dup_str(abs_path);
  n->rel_path = dup_str(rel_path);
  n->is_root = is_root;
  int ok = n->name != NULL && n->version != NULL && n->entry != NULL &&
           (m->compiler == NULL || n->compiler != NULL) &&
           (m->n_features == 0 ||
            (n->features != NULL && n->features[m->n_features - 1] != NULL)) &&
           (m->n_deps == 0 ||
            (n->dep_names != NULL && n->dep_names[m->n_deps - 1] != NULL)) &&
           n->abs_path != NULL && n->rel_path != NULL;
  if (!ok) {
    pkg_err_set(err, err_sz, "out of memory");
    node_free(n);
    return 0;
  }
  g->n_nodes++;
  *out = n;
  return 1;
}

static int resolve_node(ResolveCtx *ctx, PkgGraph *g,
                        const LangManifest *m, const char *abs_dir,
                        const char *rel_path, int is_root, PkgNode **out,
                        char *err, size_t err_sz) {
  if (ctx->depth >= PKG_MAX_DEPTH) {
    pkg_err_set(err, err_sz, "dependency graph exceeds depth limit %u",
                PKG_MAX_DEPTH);
    return 0;
  }
  /* Existing node by canonical path? */
  for (size_t i = 0; i < g->n_nodes; i++) {
    PkgNode *n = &g->nodes[i];
    if (strcmp(n->abs_path, abs_dir) == 0) {
      if (strcmp(n->name, m->name) != 0) {
        pkg_err_set(err, err_sz,
                    "package at %s has conflicting names '%s' and '%s'",
                    rel_path, n->name, m->name);
        return 0;
      }
      if (n->visiting) {
        /* Find where cycle starts on stack. */
        size_t start = 0;
        for (size_t j = 0; j < ctx->depth; j++) {
          if (ctx->stack[j] == n) {
            start = j;
            break;
          }
        }
        char path[2048];
        size_t pos = 0;
        for (size_t j = start; j < ctx->depth; j++) {
          const char *nm = ctx->stack[j]->name;
          size_t nl = strlen(nm);
          if (pos + nl + 4 >= sizeof(path)) {
            break;
          }
          memcpy(path + pos, nm, nl);
          pos += nl;
          memcpy(path + pos, " -> ", 4);
          pos += 4;
        }
        size_t nl = strlen(n->name);
        if (pos + nl < sizeof(path)) {
          memcpy(path + pos, n->name, nl);
          pos += nl;
          path[pos] = '\0';
        } else {
          path[0] = '\0';
        }
        pkg_err_set(err, err_sz, "dependency cycle detected: %s", path);
        return 0;
      }
      *out = n;
      return 1;
    }
  }
  for (size_t i = 0; i < g->n_nodes; i++) {
    if (strcmp(g->nodes[i].name, m->name) == 0) {
      pkg_err_set(err, err_sz,
                  "duplicate package name '%s' from different paths (%s vs "
                  "%s)",
                  m->name, g->nodes[i].rel_path, rel_path);
      return 0;
    }
  }
  PkgNode *n = NULL;
  if (!node_add(g, m, abs_dir, rel_path, is_root, &n, err, err_sz)) {
    return 0;
  }
  if (!is_root) {
    PkgTree *tree = (PkgTree *)calloc(1, sizeof(PkgTree));
    if (tree == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
    if (!pkg_tree_hash(abs_dir, tree, err, err_sz)) {
      pkg_tree_free(tree);
      free(tree);
      return 0;
    }
    memcpy(n->tree_sha, tree->tree_sha, sizeof(n->tree_sha));
    pkg_tree_free(tree);
    free(tree);
  }
  n->visiting = 1;
  ctx->stack[ctx->depth++] = n;

  for (size_t i = 0; i < m->n_deps; i++) {
    const LangPkgDep *dep = &m->deps[i];
    char joined[PKG_PATH_MAX];
    if (!pkg_path_join(joined, sizeof(joined), abs_dir, dep->path)) {
      pkg_err_set(err, err_sz, "dependency '%s' path too long", dep->name);
      return 0;
    }
    char resolved[PATH_MAX];
    if (realpath(joined, resolved) == NULL) {
      pkg_err_set(err, err_sz,
                  "dependency '%s' of package '%s': path '%s' does not "
                  "exist (needs fetch; git/registry sources deferred)",
                  dep->name, m->name, dep->path);
      return 0;
    }
    if (!pkg_dir_exists(resolved)) {
      pkg_err_set(err, err_sz,
                  "dependency '%s' of package '%s': path '%s' is not a "
                  "directory",
                  dep->name, m->name, dep->path);
      return 0;
    }
    char manifest_path[PKG_PATH_MAX];
    if (!pkg_path_join(manifest_path, sizeof(manifest_path), resolved,
                       "lang.toml") ||
        !pkg_file_exists(manifest_path)) {
      pkg_err_set(err, err_sz,
                  "dependency '%s' of package '%s': missing lang.toml at "
                  "path '%s'",
                  dep->name, m->name, dep->path);
      return 0;
    }
    char dep_rel[PKG_PATH_MAX];
    if (!compare_rel_paths(g->root_dir, resolved, dep_rel, sizeof(dep_rel))) {
      pkg_err_set(err, err_sz, "dependency '%s' path too long", dep->name);
      return 0;
    }
    LangManifest dm;
    char derr[PKG_ERR_MAX];
    if (lang_manifest_load(resolved, &dm, derr, sizeof(derr)) != 0) {
      pkg_err_set(err, err_sz, "dependency '%s' of package '%s': %s",
                  dep->name, m->name, derr);
      return 0;
    }
    if (strcmp(dm.name, dep->name) != 0) {
      pkg_err_set(err, err_sz,
                  "dependency key '%s' in package '%s' points to manifest "
                  "declaring name '%s'",
                  dep->name, m->name, dm.name);
      lang_manifest_free(&dm);
      return 0;
    }
    PkgNode *child = NULL;
    int ok = resolve_node(ctx, g, &dm, resolved, dep_rel, 0, &child, err,
                          err_sz);
    lang_manifest_free(&dm);
    if (!ok) {
      return 0;
    }
  }
  ctx->depth--;
  n->visiting = 0;
  n->visited = 1;
  *out = n;
  return 1;
}

int pkg_graph_resolve(const char *dir, PkgGraph *g, char *err,
                      size_t err_sz) {
  memset(g, 0, sizeof(*g));
  if (dir == NULL || dir[0] == '\0') {
    pkg_err_set(err, err_sz, "missing package directory");
    return 0;
  }
  char resolved[PATH_MAX];
  if (realpath(dir, resolved) == NULL) {
    pkg_err_set(err, err_sz, "package directory '%s' does not exist", dir);
    return 0;
  }
  if (!pkg_dir_exists(resolved)) {
    pkg_err_set(err, err_sz, "'%s' is not a directory", dir);
    return 0;
  }
  g->root_dir = dup_str(resolved);
  g->root_input = dup_str(dir);
  if (g->root_dir == NULL || g->root_input == NULL) {
    pkg_err_set(err, err_sz, "out of memory");
    pkg_graph_free(g);
    return 0;
  }
  char manifest_path[PKG_PATH_MAX];
  if (!pkg_path_join(manifest_path, sizeof(manifest_path), resolved,
                     "lang.toml") ||
      !pkg_file_exists(manifest_path)) {
    pkg_err_set(err, err_sz, "no lang.toml in '%s'", dir);
    pkg_graph_free(g);
    return 0;
  }
  LangManifest rootm;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (lang_manifest_load(resolved, &rootm, rerr, sizeof(rerr)) != 0) {
    pkg_err_set(err, err_sz, "%s", rerr);
    pkg_graph_free(g);
    return 0;
  }
  ResolveCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  PkgNode *root = NULL;
  int ok = resolve_node(&ctx, g, &rootm, resolved, ".", 1, &root, err, err_sz);
  lang_manifest_free(&rootm);
  if (!ok) {
    pkg_graph_free(g);
    return 0;
  }
  g->root = root;
  return 1;
}

/* ---- lockfile --------------------------------------------------------- */

typedef struct {
  char *buf;
  size_t len;
  size_t cap;
  int oom;
} StrBuf;

static void sb_append(StrBuf *sb, const char *s, size_t n) {
  if (sb->oom) {
    return;
  }
  if (sb->len + n + 1 > sb->cap) {
    size_t ncap = sb->cap == 0 ? 1024 : sb->cap;
    while (ncap < sb->len + n + 1) {
      ncap *= 2;
    }
    char *nb = (char *)realloc(sb->buf, ncap);
    if (nb == NULL) {
      sb->oom = 1;
      return;
    }
    sb->buf = nb;
    sb->cap = ncap;
  }
  memcpy(sb->buf + sb->len, s, n);
  sb->len += n;
  sb->buf[sb->len] = '\0';
}

static void sb_appendf(StrBuf *sb, const char *fmt, ...) {
  if (sb->oom) {
    return;
  }
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (n < 0) {
    va_end(ap2);
    sb->oom = 1;
    return;
  }
  char *tmp = (char *)malloc((size_t)n + 1);
  if (tmp == NULL) {
    va_end(ap2);
    sb->oom = 1;
    return;
  }
  (void)vsnprintf(tmp, (size_t)n + 1, fmt, ap2);
  va_end(ap2);
  sb_append(sb, tmp, (size_t)n);
  free(tmp);
}

static void sb_append_quoted(StrBuf *sb, const char *s) {
  sb_append(sb, "\"", 1);
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    unsigned char c = *p;
    if (c == '"' || c == '\\') {
      char e[2] = {'\\', (char)c};
      sb_append(sb, e, 2);
    } else if (c == '\n') {
      sb_append(sb, "\\n", 2);
    } else if (c == '\t') {
      sb_append(sb, "\\t", 2);
    } else if (c == '\r') {
      sb_append(sb, "\\r", 2);
    } else if (c < 0x20u) {
      sb_appendf(sb, "\\u%04x", (unsigned)c);
    } else {
      char ch = (char)c;
      sb_append(sb, &ch, 1);
    }
  }
  sb_append(sb, "\"", 1);
}

static int cmp_node_ptr(const void *a, const void *b) {
  const PkgNode *const *na = (const PkgNode *const *)a;
  const PkgNode *const *nb = (const PkgNode *const *)b;
  return strcmp((*na)->name, (*nb)->name);
}

int pkg_lock_text(const PkgGraph *g, char **out, size_t *out_len, char *err,
                  size_t err_sz) {
  PkgNode **sorted = NULL;
  size_t n = 0;
  for (size_t i = 0; i < g->n_nodes; i++) {
    if (!g->nodes[i].is_root) {
      n++;
    }
  }
  if (n > 0) {
    sorted = (PkgNode **)calloc(n, sizeof(PkgNode *));
    if (sorted == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
    size_t k = 0;
    for (size_t i = 0; i < g->n_nodes; i++) {
      if (!g->nodes[i].is_root) {
        sorted[k++] = &g->nodes[i];
      }
    }
    qsort(sorted, n, sizeof(PkgNode *), cmp_node_ptr);
  }
  StrBuf sb;
  memset(&sb, 0, sizeof(sb));
  sb_appendf(&sb, "# lang.lock - generated deterministically by "
                  "`lang pkg lock`; do not edit\n"
                  "lock_version = 1\n"
                  "schema_version = 1\n");
  for (size_t i = 0; i < n; i++) {
    PkgNode *node = sorted[i];
    sb_appendf(&sb, "\n[package.%s]\n", node->name);
    sb_append(&sb, "version = ", 10);
    sb_append_quoted(&sb, node->version);
    sb_append(&sb, "\nsource = \"path\"\npath = ", 24);
    sb_append_quoted(&sb, node->rel_path);
    sb_append(&sb, "\ntree_sha256 = ", 15);
    sb_append_quoted(&sb, node->tree_sha);
    sb_append(&sb, "\ndependencies = [", 17);
    for (size_t j = 0; j < node->n_deps; j++) {
      if (j > 0) {
        sb_append(&sb, ", ", 2);
      }
      sb_append(&sb, "\"", 1);
      sb_append(&sb, node->dep_names[j], strlen(node->dep_names[j]));
      sb_append(&sb, "\"", 1);
    }
    sb_append(&sb, "]\n", 2);
  }
  free(sorted);
  if (sb.oom || sb.buf == NULL) {
    free(sb.buf);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  *out = sb.buf;
  if (out_len != NULL) {
    *out_len = sb.len;
  }
  return 1;
}

/* Return 1 if the lockfile is current; 0 otherwise (err + status filled).
 * `status` receives "current", "missing", "stale", or "invalid". */
int pkg_lock_check_file(const char *dir, const PkgGraph *g, int require_present,
                        char *status, size_t status_sz, char *err,
                        size_t err_sz) {
  if (status != NULL && status_sz > 0) {
    status[0] = '\0';
  }
  char *expected = NULL;
  size_t exp_len = 0;
  if (!pkg_lock_text(g, &expected, &exp_len, err, err_sz)) {
    return 0;
  }
  char lockpath[PKG_PATH_MAX];
  if (!pkg_path_join(lockpath, sizeof(lockpath), dir, "lang.lock")) {
    free(expected);
    pkg_err_set(err, err_sz, "path too long");
    return 0;
  }
  char *actual = NULL;
  size_t act_len = 0;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (!pkg_read_file(lockpath, PKG_MAX_LOCK_BYTES, &actual, &act_len, rerr,
                     sizeof(rerr))) {
    if (access(lockpath, F_OK) != 0) {
      if (status != NULL && status_sz > 0) {
        (void)snprintf(status, status_sz, "missing");
      }
      if (require_present) {
        pkg_err_set(err, err_sz,
                    "missing lang.lock (--locked requires a lockfile; run "
                    "`lang pkg lock <dir>`)");
      } else {
        pkg_err_set(err, err_sz,
                    "lang.lock is missing (run `lang pkg lock <dir>`)");
      }
    } else {
      if (status != NULL && status_sz > 0) {
        (void)snprintf(status, status_sz, "invalid");
      }
      pkg_err_set(err, err_sz, "cannot read lang.lock: %s", rerr);
    }
    free(expected);
    return 0;
  }
  /* Check lock_version first for explicit unsupported-version error. */
  const char *lv = strstr(actual, "lock_version = ");
  if (lv == NULL) {
    if (status != NULL && status_sz > 0) {
      (void)snprintf(status, status_sz, "invalid");
    }
    pkg_err_set(err, err_sz,
                "malformed lang.lock: missing lock_version (run `lang pkg "
                "lock <dir>`)");
    free(actual);
    free(expected);
    return 0;
  }
  lv += strlen("lock_version = ");
  const char *lve = lv;
  while (*lve != '\0' && *lve != '\n' && *lve != '\r' && *lve != ' ') {
    lve++;
  }
  if (!(lve - lv == 1 && lv[0] == '1')) {
    char ver[64];
    size_t vl = (size_t)(lve - lv);
    if (vl >= sizeof(ver)) {
      vl = sizeof(ver) - 1;
    }
    memcpy(ver, lv, vl);
    ver[vl] = '\0';
    if (status != NULL && status_sz > 0) {
      (void)snprintf(status, status_sz, "invalid");
    }
    pkg_err_set(err, err_sz,
                "unsupported lockfile version '%s' (supported: 1); "
                "regenerate with `lang pkg lock <dir>`",
                ver);
    free(actual);
    free(expected);
    return 0;
  }
  if (act_len != exp_len || memcmp(actual, expected, exp_len) != 0) {
    if (status != NULL && status_sz > 0) {
      (void)snprintf(status, status_sz, "stale");
    }
    pkg_err_set(err, err_sz,
                "lang.lock is out of date with the manifest/dependencies "
                "(run `lang pkg lock <dir>`)");
    free(actual);
    free(expected);
    return 0;
  }
  if (status != NULL && status_sz > 0) {
    (void)snprintf(status, status_sz, "current");
  }
  free(actual);
  free(expected);
  return 1;
}
