#include "pkg/pkg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cmp_node_ptr_c(const void *a, const void *b) {
  const PkgNode *const *na = (const PkgNode *const *)a;
  const PkgNode *const *nb = (const PkgNode *const *)b;
  return strcmp((*na)->name, (*nb)->name);
}

static PkgNode **sorted_deps_c(const PkgGraph *g, size_t *out_n) {
  size_t n = 0;
  for (size_t i = 0; i < g->n_nodes; i++) {
    if (!g->nodes[i].is_root) {
      n++;
    }
  }
  PkgNode **arr = NULL;
  if (n > 0) {
    arr = (PkgNode **)calloc(n, sizeof(PkgNode *));
    if (arr == NULL) {
      return NULL;
    }
    size_t k = 0;
    for (size_t i = 0; i < g->n_nodes; i++) {
      if (!g->nodes[i].is_root) {
        arr[k++] = &g->nodes[i];
      }
    }
    qsort(arr, n, sizeof(PkgNode *), cmp_node_ptr_c);
  }
  *out_n = n;
  return arr;
}

static void print_json_str_array(FILE *out, char *const *arr, size_t n) {
  fputc('[', out);
  for (size_t i = 0; i < n; i++) {
    if (i > 0) {
      fputc(',', out);
    }
    pkg_json_string(out, arr[i]);
  }
  fputc(']', out);
}

int lang_pkg_tree(const char *dir, int json) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  PkgGraph g;
  if (!pkg_graph_resolve(dir, &g, err, sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  char status[16];
  char lerr[PKG_ERR_MAX];
  lerr[0] = '\0';
  (void)pkg_lock_check_file(g.root_dir, &g, 0, status, sizeof(status), lerr,
                            sizeof(lerr));
  if (status[0] == '\0') {
    (void)snprintf(status, sizeof(status), "invalid");
  }
  size_t n = 0;
  PkgNode **deps = sorted_deps_c(&g, &n);
  if (n > 0 && deps == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  if (json) {
    printf("{\"schema_version\":1,\"command\":\"pkg tree\",\"package\":{");
    printf("\"name\":");
    pkg_json_string(stdout, g.root->name);
    printf(",\"version\":");
    pkg_json_string(stdout, g.root->version);
    printf(",\"entry\":");
    pkg_json_string(stdout, g.root->entry);
    printf("},\"lock\":{\"status\":");
    pkg_json_string(stdout, status);
    printf("},\"packages\":[");
    for (size_t i = 0; i < n; i++) {
      PkgNode *d = deps[i];
      if (i > 0) {
        fputc(',', stdout);
      }
      printf("{\"name\":");
      pkg_json_string(stdout, d->name);
      printf(",\"version\":");
      pkg_json_string(stdout, d->version);
      printf(",\"source\":\"path\",\"path\":");
      pkg_json_string(stdout, d->rel_path);
      printf(",\"tree_sha256\":");
      pkg_json_string(stdout, d->tree_sha);
      printf(",\"dependencies\":");
      print_json_str_array(stdout, d->dep_names, d->n_deps);
      fputc('}', stdout);
    }
    printf("]}\n");
  } else {
    printf("%s@%s %s\n", g.root->name, g.root->version, g.root->rel_path);
    for (size_t i = 0; i < n; i++) {
      PkgNode *d = deps[i];
      printf("  %s@%s %s\n", d->name, d->version, d->rel_path);
    }
    printf("lock: %s\n", status);
  }
  free(deps);
  pkg_graph_free(&g);
  return LANG_PKG_OK;
}

int lang_pkg_lock(const char *dir, int write) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  PkgGraph g;
  if (!pkg_graph_resolve(dir, &g, err, sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  if (!write) {
    char status[16];
    char lerr[PKG_ERR_MAX];
    lerr[0] = '\0';
    if (!pkg_lock_check_file(g.root_dir, &g, 1, status, sizeof(status), lerr,
                             sizeof(lerr))) {
      fprintf(stderr, "lang: error: %s\n", lerr);
      pkg_graph_free(&g);
      return LANG_PKG_FAIL;
    }
    printf("pkg lock: lang.lock is up to date\n");
    pkg_graph_free(&g);
    return LANG_PKG_OK;
  }
  char *text = NULL;
  size_t tlen = 0;
  if (!pkg_lock_text(&g, &text, &tlen, err, sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  char path[PKG_PATH_MAX];
  if (!pkg_path_join(path, sizeof(path), g.root_dir, "lang.lock") ||
      !pkg_write_file_atomic(path, text, tlen, err, sizeof(err))) {
    fprintf(stderr, "lang: error: cannot write lang.lock: %s\n",
            err[0] != '\0' ? err : "path too long");
    free(text);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  free(text);
  size_t n = 0;
  for (size_t i = 0; i < g.n_nodes; i++) {
    if (!g.nodes[i].is_root) {
      n++;
    }
  }
  printf("pkg lock: wrote lang.lock (%zu package%s)\n", n,
         n == 1 ? "" : "s");
  pkg_graph_free(&g);
  return LANG_PKG_OK;
}

static int fetch_print_json(const PkgGraph *g, PkgNode *const *deps, size_t n,
                            int offline, int locked, size_t fetched,
                            int ok) {
  printf("{\"schema_version\":1,\"command\":\"pkg fetch\",\"ok\":%s,"
         "\"offline\":%s,\"locked\":%s,\"fetched\":%zu,\"packages\":[",
         ok ? "true" : "false", offline ? "true" : "false",
         locked ? "true" : "false", fetched);
  for (size_t i = 0; i < n; i++) {
    PkgNode *d = deps[i];
    if (i > 0) {
      fputc(',', stdout);
    }
    printf("{\"name\":");
    pkg_json_string(stdout, d->name);
    printf(",\"version\":");
    pkg_json_string(stdout, d->version);
    printf(",\"source\":\"path\",\"path\":");
    pkg_json_string(stdout, d->rel_path);
    printf(",\"tree_sha256\":");
    pkg_json_string(stdout, d->tree_sha);
    printf(",\"cached\":%s}", offline ? "true" : (i < fetched ? "true" : "false"));
  }
  printf("],\"root\":");
  pkg_json_string(stdout, g->root->name);
  printf("}\n");
  return LANG_PKG_OK;
}

static int write_fetch_manifest(const char *cache_root, PkgNode *const *deps,
                                size_t n, char *err, size_t err_sz) {
  size_t cap = 512 + n * 512;
  char *buf = (char *)malloc(cap);
  if (buf == NULL) {
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  size_t len = 0;
  len += (size_t)snprintf(
      buf + len, cap - len,
      "# .lang/pkg/fetch.toml - cache manifest generated by `lang pkg fetch`\n"
      "fetch_version = 1\nschema_version = 1\n");
  for (size_t i = 0; i < n; i++) {
    PkgNode *d = deps[i];
    len += (size_t)snprintf(buf + len, cap - len,
                            "\n[package.%s]\nversion = \"%s\"\n"
                            "tree_sha256 = \"%s\"\n",
                            d->name, d->version, d->tree_sha);
  }
  (void)cache_root;
  char path[PKG_PATH_MAX];
  if (!pkg_path_join(path, sizeof(path), cache_root, "fetch.toml")) {
    free(buf);
    pkg_err_set(err, err_sz, "cache path too long");
    return 0;
  }
  int ok = pkg_write_file_atomic(path, buf, len, err, err_sz);
  free(buf);
  return ok;
}

int lang_pkg_fetch(const char *dir, int offline, int locked, int json) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  PkgGraph g;
  if (!pkg_graph_resolve(dir, &g, err, sizeof(err))) {
    if (offline) {
      /* Keep the resolver diagnostic, which says "needs fetch". */
      fprintf(stderr, "lang: error: %s (offline)\n", err);
    } else {
      fprintf(stderr, "lang: error: %s\n", err);
    }
    return LANG_PKG_FAIL;
  }
  char status[16];
  char lerr[PKG_ERR_MAX];
  lerr[0] = '\0';
  int lock_ok = pkg_lock_check_file(g.root_dir, &g, locked, status,
                                    sizeof(status), lerr, sizeof(lerr));
  if (locked) {
    if (!lock_ok) {
      fprintf(stderr, "lang: error: %s\n", lerr);
      pkg_graph_free(&g);
      return LANG_PKG_FAIL;
    }
  } else {
    if (!lock_ok && strcmp(status, "missing") != 0) {
      fprintf(stderr, "lang: error: %s\n", lerr);
      pkg_graph_free(&g);
      return LANG_PKG_FAIL;
    }
  }
  size_t n = 0;
  PkgNode **deps = sorted_deps_c(&g, &n);
  if (n > 0 && deps == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  size_t fetched = 0;
  if (offline) {
    /* Resolution verified that every path dependency exists and hashed it;
     * offline performs no writes and no network. */
    if (json) {
      (void)fetch_print_json(&g, deps, n, 1, locked, 0, 1);
    } else {
      printf("pkg fetch: offline: %zu path dependenc%s verified, 0 fetched\n",
             n, n == 1 ? "y" : "ies");
    }
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_OK;
  }
  char lang_dir[PKG_PATH_MAX];
  char pkg_dir[PKG_PATH_MAX];
  if (!pkg_path_join(lang_dir, sizeof(lang_dir), g.root_dir, ".lang") ||
      !pkg_path_join(pkg_dir, sizeof(pkg_dir), lang_dir, "pkg")) {
    fprintf(stderr, "lang: error: cache path too long\n");
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  if (!pkg_rm_rf(pkg_dir) || !pkg_mkdir_p(pkg_dir)) {
    fprintf(stderr, "lang: error: cannot prepare cache directory .lang/pkg\n");
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  int ok = 1;
  for (size_t i = 0; i < n; i++) {
    PkgNode *d = deps[i];
    char dst[PKG_PATH_MAX];
    if (!pkg_path_join(dst, sizeof(dst), pkg_dir, d->name)) {
      fprintf(stderr, "lang: error: cache path too long\n");
      ok = 0;
      break;
    }
    if (!pkg_copy_tree(d->abs_path, dst, err, sizeof(err))) {
      fprintf(stderr, "lang: error: fetch '%s' failed: %s\n", d->name, err);
      ok = 0;
      break;
    }
    PkgTree tree;
    if (!pkg_tree_hash(dst, &tree, err, sizeof(err))) {
      fprintf(stderr, "lang: error: cannot hash cached '%s': %s\n", d->name,
              err);
      ok = 0;
      break;
    }
    if (strcmp(tree.tree_sha, d->tree_sha) != 0) {
      fprintf(stderr, "lang: error: cache integrity error for '%s'\n",
              d->name);
      pkg_tree_free(&tree);
      ok = 0;
      break;
    }
    pkg_tree_free(&tree);
    fetched++;
  }
  if (ok && !write_fetch_manifest(pkg_dir, deps, n, err,
                                  sizeof(err))) {
    fprintf(stderr, "lang: error: cannot write cache manifest: %s\n", err);
    ok = 0;
  }
  if (!ok) {
    if (json) {
      (void)fetch_print_json(&g, deps, n, 0, locked,
                             fetched, 0);
    }
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  if (json) {
    (void)fetch_print_json(&g, deps, n, 0, locked, fetched,
                           1);
  } else {
    printf("pkg fetch: fetched %zu path dependenc%s into .lang/pkg\n",
           fetched, fetched == 1 ? "y" : "ies");
  }
  free(deps);
  pkg_graph_free(&g);
  return LANG_PKG_OK;
}

int lang_pkg_audit(const char *dir, int json) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  LangManifest m;
  if (lang_manifest_load(dir, &m, err, sizeof(err)) != 0) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  if (json) {
    printf("{\"schema_version\":1,\"command\":\"pkg audit\",\"ok\":true,"
           "\"manifest\":\"lang.toml\",\"package\":{\"name\":");
    pkg_json_string(stdout, m.name);
    printf(",\"version\":");
    pkg_json_string(stdout, m.version);
    printf(",\"entry\":");
    pkg_json_string(stdout, m.entry);
    printf(",\"compiler\":");
    if (m.compiler != NULL) {
      pkg_json_string(stdout, m.compiler);
    } else {
      printf("null");
    }
    printf("},\"manifest_keys\":");
    print_json_str_array(stdout, m.keys, m.n_keys);
    printf(",\"features\":");
    print_json_str_array(stdout, m.features, m.n_features);
    printf(",\"dependencies\":[");
    for (size_t i = 0; i < m.n_deps; i++) {
      if (i > 0) {
        fputc(',', stdout);
      }
      printf("{\"name\":");
      pkg_json_string(stdout, m.deps[i].name);
      printf(",\"source\":\"path\",\"path\":");
      pkg_json_string(stdout, m.deps[i].path);
      fputc('}', stdout);
    }
    printf("],\"forbidden_keys\":[],\"warnings\":[]}\n");
  } else {
    printf("pkg audit: ok\n");
    printf("package: %s@%s\n", m.name, m.version);
    printf("entry: %s\n", m.entry);
    printf("manifest keys:");
    for (size_t i = 0; i < m.n_keys; i++) {
      printf("%s%s", i == 0 ? " " : ", ", m.keys[i]);
    }
    if (m.n_keys == 0) {
      printf(" (none)");
    }
    printf("\nfeatures:");
    for (size_t i = 0; i < m.n_features; i++) {
      printf("%s%s", i == 0 ? " " : ", ", m.features[i]);
    }
    if (m.n_features == 0) {
      printf(" (none)");
    }
    printf("\ndependencies:");
    for (size_t i = 0; i < m.n_deps; i++) {
      printf("%s%s -> %s", i == 0 ? " " : ", ", m.deps[i].name,
             m.deps[i].path);
    }
    if (m.n_deps == 0) {
      printf(" (none)");
    }
    printf("\nforbidden keys: none\n");
  }
  lang_manifest_free(&m);
  return LANG_PKG_OK;
}

/* ---- CLI helper ------------------------------------------------------- */

static int pkg_usage(void) {
  fprintf(stderr,
          "usage: lang pkg <tree|lock|vendor|fetch|audit> <dir> [options]\n"
          "  tree   <dir> [--json]\n"
          "  lock   <dir> [--check]\n"
          "  vendor <dir> --out DIR\n"
          "  fetch  <dir> [--offline] [--locked] [--json]\n"
          "  audit  <dir> [--json]\n");
  return LANG_PKG_USAGE;
}

int lang_pkg_cli(int argc, char **argv) {
  if (argc < 1) {
    return pkg_usage();
  }
  const char *sub = argv[0];
  const char *dir = NULL;
  const char *out = NULL;
  int json = 0, check = 0, offline = 0, locked = 0;
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "--json") == 0) {
      json = 1;
    } else if (strcmp(a, "--check") == 0) {
      check = 1;
    } else if (strcmp(a, "--offline") == 0) {
      offline = 1;
    } else if (strcmp(a, "--locked") == 0) {
      locked = 1;
    } else if (strcmp(a, "--out") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "lang: error: --out requires a directory\n");
        return LANG_PKG_USAGE;
      }
      out = argv[++i];
    } else if (strncmp(a, "--out=", 6) == 0) {
      out = a + 6;
    } else if (a[0] == '-' && a[1] != '\0') {
      fprintf(stderr, "lang: error: unknown argument '%s'\n", a);
      return LANG_PKG_USAGE;
    } else if (dir == NULL) {
      dir = a;
    } else {
      fprintf(stderr, "lang: error: unexpected argument '%s'\n", a);
      return LANG_PKG_USAGE;
    }
  }
  if (dir == NULL) {
    return pkg_usage();
  }
  if (strcmp(sub, "tree") == 0) {
    return lang_pkg_tree(dir, json);
  }
  if (strcmp(sub, "lock") == 0) {
    return lang_pkg_lock(dir, !check);
  }
  if (strcmp(sub, "vendor") == 0) {
    if (out == NULL) {
      fprintf(stderr, "lang: error: pkg vendor requires --out DIR\n");
      return LANG_PKG_USAGE;
    }
    return lang_pkg_vendor(dir, out);
  }
  if (strcmp(sub, "fetch") == 0) {
    return lang_pkg_fetch(dir, offline, locked, json);
  }
  if (strcmp(sub, "audit") == 0) {
    return lang_pkg_audit(dir, json);
  }
  fprintf(stderr, "lang: error: unknown pkg subcommand '%s'\n", sub);
  return pkg_usage();
}
