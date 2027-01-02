#include "pkg/pkg_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

static PkgNode **sorted_external_c(const PkgGraph *g, size_t *out_n) {
  size_t n = 0;
  for (size_t i = 0; i < g->n_nodes; i++) {
    if (!g->nodes[i].is_root && !g->nodes[i].workspace_member) {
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
      if (!g->nodes[i].is_root && !g->nodes[i].workspace_member) {
        arr[k++] = &g->nodes[i];
      }
    }
    qsort(arr, n, sizeof(PkgNode *), cmp_node_ptr_c);
  }
  *out_n = n;
  return arr;
}

static size_t graph_workspace_members_c(const PkgGraph *g) {
  size_t n = 0;
  for (size_t i = 0; i < g->n_nodes; i++) {
    if (g->nodes[i].workspace_member) {
      n++;
    }
  }
  return n;
}

static void print_workspace_members_json(FILE *out, const PkgGraph *g) {
  fputs("[", out);
  int first = 1;
  for (size_t i = 0; i < g->n_nodes; i++) {
    if (!g->nodes[i].workspace_member) {
      continue;
    }
    if (!first) {
      fputc(',', out);
    }
    first = 0;
    pkg_json_string(out, g->nodes[i].name);
  }
  fputs("]", out);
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

static void print_node_source_json(FILE *out, const PkgNode *d) {
  if (d->source_kind == LANG_PKG_DEP_GIT) {
    char ref_norm[300];
    pkg_git_norm_ref(d->git_ref_kind, d->git_ref, ref_norm,
                     sizeof(ref_norm));
    printf("\"source\":\"git\",\"git\":");
    pkg_json_string(out, d->git_url);
    printf(",\"ref\":");
    pkg_json_string(out, ref_norm);
    printf(",\"commit\":");
    pkg_json_string(out, d->git_commit);
    if (d->git_subpath != NULL) {
      printf(",\"subpath\":");
      pkg_json_string(out, d->git_subpath);
    }
  } else if (d->source_kind == LANG_PKG_DEP_REGISTRY) {
    printf("\"source\":\"registry\",\"registry\":");
    pkg_json_string(out, d->registry_name != NULL ? d->registry_name
                                                  : "default");
  } else {
    printf("\"source\":\"path\",\"path\":");
    pkg_json_string(out, d->rel_path);
  }
}

static void print_node_source_text(const PkgNode *d, char *buf, size_t buf_sz) {
  if (d->source_kind == LANG_PKG_DEP_GIT) {
    if (d->git_subpath != NULL) {
      (void)snprintf(buf, buf_sz, "git:%s@%s#%s", d->git_url,
                     d->git_commit != NULL ? d->git_commit : "?",
                     d->git_subpath);
    } else {
      (void)snprintf(buf, buf_sz, "git:%s@%s", d->git_url,
                     d->git_commit != NULL ? d->git_commit : "?");
    }
  } else if (d->source_kind == LANG_PKG_DEP_REGISTRY) {
    (void)snprintf(buf, buf_sz, "registry:%s@%s",
                   d->registry_name != NULL ? d->registry_name : "default",
                   d->version != NULL ? d->version : "?");
  } else {
    (void)snprintf(buf, buf_sz, "%s", d->rel_path);
  }
}

int lang_pkg_tree_opts(const char *dir, int json,
                       const LangPkgOptions *options) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  PkgResolveOpts ropts;
  memset(&ropts, 0, sizeof(ropts));
  ropts.symlink_policy = options != NULL
                             ? options->symlink_policy
                             : LANG_PKG_SYMLINK_DEFAULT;
  PkgGraph g;
  if (!pkg_graph_resolve_ex(dir, &ropts, &g, err, sizeof(err))) {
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
    printf("{\"schema_version\":1,\"command\":\"pkg tree\","
           "\"symlink_policy\":");
    pkg_json_string(stdout, pkg_symlink_policy_name(g.symlink_policy));
    if (g.is_workspace) {
      printf(",\"workspace\":{\"root\":\".\",\"members\":");
      print_workspace_members_json(stdout, &g);
      printf(",\"symlink_policy\":");
      pkg_json_string(stdout, pkg_symlink_policy_name(g.symlink_policy));
      printf("}");
    }
    printf(",\"package\":");
    if (g.root != NULL) {
      printf("{\"name\":");
      pkg_json_string(stdout, g.root->name);
      printf(",\"version\":");
      pkg_json_string(stdout, g.root->version);
      printf(",\"entry\":");
      pkg_json_string(stdout, g.root->entry);
      printf("}");
    } else {
      printf("null");
    }
    printf(",\"lock\":{\"status\":");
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
      printf(",");
      print_node_source_json(stdout, d);
      if (g.is_workspace) {
        printf(",\"workspace_member\":%s",
               d->workspace_member ? "true" : "false");
      }
      printf(",\"tree_sha256\":");
      pkg_json_string(stdout, d->tree_sha);
      printf(",\"dependencies\":");
      print_json_str_array(stdout, d->dep_names, d->n_deps);
      fputc('}', stdout);
    }
    printf("]}\n");
  } else if (g.is_workspace) {
    printf("workspace: %zu member%s (symlink_policy=%s)\n",
           graph_workspace_members_c(&g),
           graph_workspace_members_c(&g) == 1 ? "" : "s",
           pkg_symlink_policy_name(g.symlink_policy));
    for (size_t i = 0; i < n; i++) {
      PkgNode *d = deps[i];
      char src[PKG_PATH_MAX + 128];
      print_node_source_text(d, src, sizeof(src));
      printf("  %s@%s %s%s\n", d->name, d->version, src,
             d->workspace_member ? " [workspace]" : "");
    }
    printf("lock: %s\n", status);
  } else {
    printf("%s@%s %s\n", g.root->name, g.root->version, g.root->rel_path);
    for (size_t i = 0; i < n; i++) {
      PkgNode *d = deps[i];
      char src[PKG_PATH_MAX + 128];
      print_node_source_text(d, src, sizeof(src));
      printf("  %s@%s %s\n", d->name, d->version, src);
    }
    printf("lock: %s\n", status);
  }
  free(deps);
  pkg_graph_free(&g);
  return LANG_PKG_OK;
}

int lang_pkg_tree(const char *dir, int json) {
  return lang_pkg_tree_opts(dir, json, NULL);
}

int pkg_graph_lock_write_opts(const char *dir, int refresh_git,
                              int allow_network, int quiet, int json,
                              int symlink_policy, char *err, size_t err_sz) {
  PkgResolveOpts opts;
  memset(&opts, 0, sizeof(opts));
  opts.refresh_git = refresh_git;
  opts.allow_network = allow_network;
  opts.symlink_policy = symlink_policy;
  PkgGraph g;
  if (!pkg_graph_resolve_ex(dir, &opts, &g, err, err_sz)) {
    return 0;
  }
  char *text = NULL;
  size_t tlen = 0;
  if (!pkg_lock_text(&g, &text, &tlen, err, err_sz)) {
    pkg_graph_free(&g);
    return 0;
  }
  char path[PKG_PATH_MAX];
  if (!pkg_path_join(path, sizeof(path), g.root_dir, "lang.lock")) {
    pkg_err_set(err, err_sz, "lang.lock path too long");
    free(text);
    pkg_graph_free(&g);
    return 0;
  }
  if (!pkg_write_file_atomic(path, text, tlen, err, err_sz)) {
    char detail[PKG_ERR_MAX];
    snprintf(detail, sizeof(detail), "cannot write lang.lock: %s",
             err[0] != '\0' ? err : "write failed");
    pkg_err_set(err, err_sz, "%s", detail);
    free(text);
    pkg_graph_free(&g);
    return 0;
  }
  free(text);
  size_t n = 0;
  for (size_t i = 0; i < g.n_nodes; i++) {
    if (!g.nodes[i].is_root) {
      n++;
    }
  }
  if (!quiet) {
    if (json) {
      printf("{\"schema_version\":1,\"command\":\"pkg lock\",\"ok\":true,"
             "\"lock\":\"lang.lock\",\"packages\":%zu",
             n);
      if (g.is_workspace) {
        printf(",\"workspace\":true,\"members\":%zu",
               graph_workspace_members_c(&g));
      }
      printf("}\n");
    } else if (g.is_workspace) {
      printf("pkg lock: wrote lang.lock (%zu packages, %zu workspace "
             "member%s)\n",
             n, graph_workspace_members_c(&g),
             graph_workspace_members_c(&g) == 1 ? "" : "s");
    } else {
      printf("pkg lock: wrote lang.lock (%zu package%s)\n", n,
             n == 1 ? "" : "s");
    }
  }
  pkg_graph_free(&g);
  return 1;
}

int pkg_graph_lock_write(const char *dir, int refresh_git, int allow_network,
                         int quiet, int json, char *err, size_t err_sz) {
  return pkg_graph_lock_write_opts(dir, refresh_git, allow_network, quiet,
                                   json, LANG_PKG_SYMLINK_DEFAULT, err,
                                   err_sz);
}

int lang_pkg_lock_opts(const char *dir, int write,
                       const LangPkgOptions *options) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  int symlink_policy =
      options != NULL ? options->symlink_policy : LANG_PKG_SYMLINK_DEFAULT;
  if (write) {
    if (!pkg_graph_lock_write_opts(dir, 0, 0, 0, 0, symlink_policy, err,
                                   sizeof(err))) {
      fprintf(stderr, "lang: error: %s\n", err);
      return LANG_PKG_FAIL;
    }
    return LANG_PKG_OK;
  }
  PkgResolveOpts opts;
  memset(&opts, 0, sizeof(opts));
  opts.symlink_policy = symlink_policy;
  PkgGraph g;
  if (!pkg_graph_resolve_ex(dir, &opts, &g, err, sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  char status[16];
  char lerr[PKG_ERR_MAX];
  lerr[0] = '\0';
  if (!pkg_lock_check_file(g.root_dir, &g, 1, status, sizeof(status), lerr,
                           sizeof(lerr))) {
    fprintf(stderr, "lang: error: %s\n", lerr);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  if (g.is_workspace) {
    printf("pkg lock: lang.lock is up to date (workspace, %zu member%s)\n",
           graph_workspace_members_c(&g),
           graph_workspace_members_c(&g) == 1 ? "" : "s");
  } else {
    printf("pkg lock: lang.lock is up to date\n");
  }
  pkg_graph_free(&g);
  return LANG_PKG_OK;
}

int lang_pkg_lock(const char *dir, int write) {
  return lang_pkg_lock_opts(dir, write, NULL);
}

static int fetch_print_json(const PkgGraph *g, PkgNode *const *deps, size_t n,
                            int offline, int locked, size_t fetched,
                            int ok) {
  printf("{\"schema_version\":1,\"command\":\"pkg fetch\",\"ok\":%s,"
         "\"offline\":%s,\"network\":%s,\"locked\":%s,\"fetched\":%zu,"
         "\"packages\":[",
         ok ? "true" : "false", offline ? "true" : "false",
         offline ? "false" : "true", locked ? "true" : "false", fetched);
  for (size_t i = 0; i < n; i++) {
    PkgNode *d = deps[i];
    if (i > 0) {
      fputc(',', stdout);
    }
    printf("{\"name\":");
    pkg_json_string(stdout, d->name);
    printf(",\"version\":");
    pkg_json_string(stdout, d->version);
    printf(",");
    print_node_source_json(stdout, d);
    printf(",\"tree_sha256\":");
    pkg_json_string(stdout, d->tree_sha);
    printf(",\"cached\":%s}", offline ? "true" : (i < fetched ? "true" : "false"));
  }
  printf("],\"root\":");
  if (g->root != NULL) {
    pkg_json_string(stdout, g->root->name);
  } else {
    printf("null");
  }
  if (g->is_workspace) {
    printf(",\"workspace\":{\"members\":");
    print_workspace_members_json(stdout, g);
    printf(",\"symlink_policy\":");
    pkg_json_string(stdout, pkg_symlink_policy_name(g->symlink_policy));
    printf("}");
  }
  printf("}\n");
  return LANG_PKG_OK;
}

static void buf_quoted(char *buf, size_t cap, size_t *len,
                       const char *s) {
  if (*len + 1 >= cap) {
    return;
  }
  buf[(*len)++] = '"';
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    unsigned char c = *p;
    if (c == '"' || c == '\\') {
      if (*len + 2 >= cap) {
        break;
      }
      buf[(*len)++] = '\\';
      buf[(*len)++] = (char)c;
    } else if (c == '\n' || c == '\r' || c == '\t' || c < 0x20u) {
      if (*len + 6 >= cap) {
        break;
      }
      *len += (size_t)snprintf(buf + *len, cap - *len, "\\u%04x",
                               (unsigned)c);
    } else {
      if (*len + 1 >= cap) {
        break;
      }
      buf[(*len)++] = (char)c;
    }
  }
  if (*len + 1 < cap) {
    buf[(*len)++] = '"';
  }
  buf[*len] = '\0';
}

static int write_fetch_manifest(const char *cache_root, PkgNode *const *deps,
                                size_t n, char *err, size_t err_sz) {
  size_t cap = 1024 + n * (PKG_PATH_MAX * 2 + 1024);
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
                            "\n[package.%s]\nversion = ", d->name);
    buf_quoted(buf, cap, &len, d->version);
    if (d->source_kind == LANG_PKG_DEP_GIT) {
      char ref_norm[300];
      pkg_git_norm_ref(d->git_ref_kind, d->git_ref, ref_norm,
                       sizeof(ref_norm));
      len += (size_t)snprintf(buf + len, cap - len, "\nsource = \"git\"\ngit = ");
      buf_quoted(buf, cap, &len, d->git_url);
      len += (size_t)snprintf(buf + len, cap - len, "\nref = ");
      buf_quoted(buf, cap, &len, ref_norm);
      len += (size_t)snprintf(buf + len, cap - len, "\ncommit = ");
      buf_quoted(buf, cap, &len, d->git_commit);
      if (d->git_subpath != NULL) {
        len += (size_t)snprintf(buf + len, cap - len, "\nsubpath = ");
        buf_quoted(buf, cap, &len, d->git_subpath);
      }
    } else if (d->source_kind == LANG_PKG_DEP_REGISTRY) {
      len += (size_t)snprintf(buf + len, cap - len,
                              "\nsource = \"registry\"\nregistry = ");
      buf_quoted(buf, cap, &len,
                 d->registry_name != NULL ? d->registry_name : "default");
    } else {
      len += (size_t)snprintf(buf + len, cap - len,
                              "\nsource = \"path\"\npath = ");
      buf_quoted(buf, cap, &len, d->rel_path);
    }
    len += (size_t)snprintf(buf + len, cap - len, "\ntree_sha256 = ");
    buf_quoted(buf, cap, &len, d->tree_sha);
    len += (size_t)snprintf(buf + len, cap - len, "\n");
  }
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

/* Publish a fully verified staging cache directory at pkg_dir with a
 * same-filesystem rename swap. The previous cache (if any) is restored if the
 * final rename fails; failures before commit leave it untouched. */
static int fetch_cache_commit(const char *pkg_dir, const char *new_dir,
                              char *err, size_t err_sz) {
  struct stat st;
  int exists = 0;
  if (lstat(pkg_dir, &st) == 0) {
    exists = 1;
  } else if (errno != ENOENT) {
    pkg_err_set(err, err_sz, "cannot inspect cache directory .lang/pkg: %s",
                strerror(errno));
    return 0;
  }
  if (!exists) {
    if (rename(new_dir, pkg_dir) != 0) {
      pkg_err_set(err, err_sz, "cannot install cache directory .lang/pkg: %s",
                  strerror(errno));
      return 0;
    }
    return 1;
  }
  char backup[PKG_PATH_MAX];
  int bn = snprintf(backup, sizeof(backup), "%s.old-XXXXXX", pkg_dir);
  if (bn < 0 || (size_t)bn >= sizeof(backup) || mkdtemp(backup) == NULL) {
    pkg_err_set(err, err_sz, "cannot prepare cache backup directory: %s",
                strerror(errno));
    return 0;
  }
  if (rmdir(backup) != 0) {
    pkg_err_set(err, err_sz, "cannot prepare cache backup directory: %s",
                strerror(errno));
    return 0;
  }
  if (rename(pkg_dir, backup) != 0) {
    pkg_err_set(err, err_sz, "cannot replace cache directory .lang/pkg: %s",
                strerror(errno));
    return 0;
  }
  if (rename(new_dir, pkg_dir) != 0) {
    int saved = errno;
    if (rename(backup, pkg_dir) != 0) {
      pkg_err_set(err, err_sz,
                  "cannot install cache directory .lang/pkg: %s (and restoring "
                  "the previous cache from %s failed: %s)", strerror(saved),
                  backup, strerror(errno));
      return 0;
    }
    pkg_err_set(err, err_sz, "cannot install cache directory .lang/pkg: %s",
                strerror(saved));
    return 0;
  }
  (void)pkg_rm_rf(backup);
  return 1;
}

int lang_pkg_fetch_opts(const char *dir, int offline, int locked, int json,
                        const LangPkgOptions *options) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  PkgResolveOpts opts;
  memset(&opts, 0, sizeof(opts));
  opts.offline = offline;
  opts.allow_network = offline ? 0 : 1;
  opts.symlink_policy = options != NULL
                            ? options->symlink_policy
                            : LANG_PKG_SYMLINK_DEFAULT;
  PkgGraph g;
  if (!pkg_graph_resolve_ex(dir, &opts, &g, err, sizeof(err))) {
    if (offline && strstr(err, "offline") == NULL) {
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
  PkgNode **deps = sorted_external_c(&g, &n);
  if (n > 0 && deps == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  size_t n_git = 0;
  for (size_t i = 0; i < n; i++) {
    if (deps[i]->source_kind != LANG_PKG_DEP_PATH) {
      n_git++;
    }
  }
  if (offline) {
    if (json) {
      (void)fetch_print_json(&g, deps, n, 1, locked, 0, 1);
    } else if (n_git == 0) {
      printf("pkg fetch: offline: %zu path dependenc%s verified, 0 fetched\n",
             n, n == 1 ? "y" : "ies");
    } else {
      printf("pkg fetch: offline: %zu dependenc%s verified, 0 fetched\n", n,
             n == 1 ? "y" : "ies");
    }
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_OK;
  }
  char stage_tmpl[PKG_PATH_MAX];
  const char *tmpbase = getenv("TMPDIR");
  if (tmpbase == NULL || tmpbase[0] == '\0') {
    tmpbase = "/tmp";
  }
  if (snprintf(stage_tmpl, sizeof(stage_tmpl), "%s/lang-pkg-stage-XXXXXX",
               tmpbase) < 0 ||
      mkdtemp(stage_tmpl) == NULL) {
    fprintf(stderr, "lang: error: cannot create staging directory\n");
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  int ok = 1;
  for (size_t i = 0; i < n && ok; i++) {
    PkgNode *d = deps[i];
    char dst[PKG_PATH_MAX];
    if (!pkg_path_join(dst, sizeof(dst), stage_tmpl, d->name)) {
      fprintf(stderr, "lang: error: staging path too long\n");
      ok = 0;
      break;
    }
    if (!pkg_copy_tree_policy(d->abs_path, dst, g.symlink_policy, err,
                              sizeof(err))) {
      fprintf(stderr, "lang: error: fetch '%s' failed: %s\n", d->name, err);
      ok = 0;
      break;
    }
    PkgTree tree;
    if (!pkg_tree_hash_policy(dst, g.symlink_policy, &tree, err,
                              sizeof(err))) {
      fprintf(stderr, "lang: error: cannot hash staged '%s': %s\n", d->name,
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
  }
  char lang_dir[PKG_PATH_MAX];
  char pkg_dir[PKG_PATH_MAX];
  char new_dir[PKG_PATH_MAX];
  new_dir[0] = '\0';
  if (ok &&
      (!pkg_path_join(lang_dir, sizeof(lang_dir), g.root_dir, ".lang") ||
       !pkg_path_join(pkg_dir, sizeof(pkg_dir), lang_dir, "pkg"))) {
    fprintf(stderr, "lang: error: cache path too long\n");
    ok = 0;
  }
  if (ok && !pkg_mkdir_p(lang_dir)) {
    fprintf(stderr, "lang: error: cannot prepare .lang directory\n");
    ok = 0;
  }
  if (ok) {
    int nn = snprintf(new_dir, sizeof(new_dir), "%s/pkg-new-XXXXXX",
                      lang_dir);
    if (nn < 0 || (size_t)nn >= sizeof(new_dir) ||
        mkdtemp(new_dir) == NULL) {
      fprintf(stderr, "lang: error: cannot create cache staging directory\n");
      new_dir[0] = '\0';
      ok = 0;
    }
  }
  size_t fetched = 0;
  for (size_t i = 0; i < n && ok; i++) {
    PkgNode *d = deps[i];
    char src[PKG_PATH_MAX];
    char dst[PKG_PATH_MAX];
    if (!pkg_path_join(src, sizeof(src), stage_tmpl, d->name) ||
        !pkg_path_join(dst, sizeof(dst), new_dir, d->name)) {
      fprintf(stderr, "lang: error: cache path too long\n");
      ok = 0;
      break;
    }
    if (!pkg_copy_tree_policy(src, dst, g.symlink_policy, err,
                              sizeof(err))) {
      fprintf(stderr, "lang: error: fetch '%s' failed: %s\n", d->name, err);
      ok = 0;
      break;
    }
    PkgTree tree;
    if (!pkg_tree_hash_policy(dst, g.symlink_policy, &tree, err,
                              sizeof(err))) {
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
  if (ok && !write_fetch_manifest(new_dir, deps, n, err, sizeof(err))) {
    fprintf(stderr, "lang: error: cannot write cache manifest: %s\n", err);
    ok = 0;
  }
  if (ok) {
    char cerr[PKG_ERR_MAX];
    cerr[0] = '\0';
    if (!fetch_cache_commit(pkg_dir, new_dir, cerr, sizeof(cerr))) {
      fprintf(stderr, "lang: error: %s\n", cerr);
      ok = 0;
    }
  }
  if (!ok && new_dir[0] != '\0') {
    (void)pkg_rm_rf(new_dir);
  }
  (void)pkg_rm_rf(stage_tmpl);
  if (!ok) {
    if (json) {
      (void)fetch_print_json(&g, deps, n, 0, locked, fetched, 0);
    }
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  if (json) {
    (void)fetch_print_json(&g, deps, n, 0, locked, fetched, 1);
  } else if (n_git == 0) {
    printf("pkg fetch: fetched %zu path dependenc%s into .lang/pkg\n",
           fetched, fetched == 1 ? "y" : "ies");
  } else {
    printf("pkg fetch: fetched %zu dependenc%s into .lang/pkg\n", fetched,
           fetched == 1 ? "y" : "ies");
  }
  free(deps);
  pkg_graph_free(&g);
  return LANG_PKG_OK;
}

int lang_pkg_fetch(const char *dir, int offline, int locked, int json) {
  return lang_pkg_fetch_opts(dir, offline, locked, json, NULL);
}

static int preflight_dep_present(const char *root, const char *name) {
  char p[PKG_PATH_MAX];
  if (pkg_path_join(p, sizeof(p), root, ".lang/pkg") &&
      pkg_path_join(p, sizeof(p), p, name) && pkg_dir_exists(p)) {
    return 1;
  }
  if (pkg_path_join(p, sizeof(p), root, "vendor") &&
      pkg_path_join(p, sizeof(p), p, name) && pkg_dir_exists(p)) {
    return 1;
  }
  return 0;
}

static int preflight_check_manifest_dir(const char *dir, const char *ws_root,
                                        char *err, size_t err_sz) {
  LangManifest m;
  char merr[PKG_ERR_MAX];
  merr[0] = '\0';
  if (lang_manifest_load(dir, &m, merr, sizeof(merr)) != 0) {
    return 1; /* driver reports manifest syntax errors with spans */
  }
  for (size_t i = 0; i < m.n_deps; i++) {
    const LangPkgDep *d = &m.deps[i];
    if (d->source != LANG_PKG_DEP_GIT &&
        d->source != LANG_PKG_DEP_REGISTRY) {
      continue;
    }
    int present = preflight_dep_present(ws_root, d->name);
    if (!present && strcmp(dir, ws_root) != 0) {
      present = preflight_dep_present(dir, d->name);
    }
    if (!present) {
      pkg_err_set(err, err_sz,
                  "%s dependency '%s' needs fetch: not present in .lang/pkg "
                  "or vendor (build/check/test never access the network; run "
                  "`lang pkg fetch` first)",
                  d->source == LANG_PKG_DEP_REGISTRY ? "registry" : "git",
                  d->name);
      lang_manifest_free(&m);
      return 0;
    }
  }
  lang_manifest_free(&m);
  return 1;
}

int lang_pkg_preflight_path(const char *input_path, char *err,
                            size_t err_sz) {
  if (input_path == NULL || input_path[0] == '\0') {
    return 1;
  }
  char resolved[PATH_MAX];
  if (realpath(input_path, resolved) == NULL) {
    return 1; /* command reports missing input itself */
  }
  struct stat st;
  if (stat(resolved, &st) != 0) {
    return 1;
  }
  char start[PATH_MAX];
  if (S_ISDIR(st.st_mode)) {
    if (strlen(resolved) >= sizeof(start)) {
      return 1;
    }
    strcpy(start, resolved);
  } else {
    char *slash = strrchr(resolved, '/');
    if (slash == NULL) {
      strcpy(start, ".");
    } else if (slash == resolved) {
      strcpy(start, "/");
    } else {
      size_t n = (size_t)(slash - resolved);
      memcpy(start, resolved, n);
      start[n] = '\0';
    }
  }
  char pkg_dir[PATH_MAX];
  pkg_dir[0] = '\0';
  char cur[PATH_MAX];
  if (strlen(start) >= sizeof(cur)) {
    return 1;
  }
  strcpy(cur, start);
  for (;;) {
    char mp[PKG_PATH_MAX];
    if (pkg_path_join(mp, sizeof(mp), cur, "lang.toml") &&
        pkg_file_exists(mp)) {
      strcpy(pkg_dir, cur);
      break;
    }
    if (strcmp(cur, "/") == 0 || cur[0] == '\0') {
      break;
    }
    char *slash = strrchr(cur, '/');
    if (slash == NULL) {
      strcpy(cur, ".");
    } else if (slash == cur) {
      strcpy(cur, "/");
    } else {
      *slash = '\0';
    }
  }
  if (pkg_dir[0] == '\0') {
    return 1; /* single-file mode */
  }
  char ws_root[PATH_MAX];
  int in_ws = 0;
  char werr[PKG_ERR_MAX];
  werr[0] = '\0';
  if (!pkg_find_workspace_root(pkg_dir, ws_root, sizeof(ws_root), &in_ws,
                               werr, sizeof(werr))) {
    return 1;
  }
  if (!in_ws) {
    return preflight_check_manifest_dir(pkg_dir, pkg_dir, err, err_sz);
  }
  char *root_out = NULL;
  int is_ws_root = 0;
  LangPkgMember *members = NULL;
  size_t n_members = 0;
  if (!lang_pkg_workspace_info(pkg_dir, &root_out, &is_ws_root, &members,
                               &n_members, werr, sizeof(werr))) {
    return 1;
  }
  int ok = 1;
  for (size_t i = 0; i < n_members && ok; i++) {
    ok = preflight_check_manifest_dir(members[i].abs_path, root_out, err,
                                      err_sz);
  }
  if (ok && n_members == 0) {
    ok = preflight_check_manifest_dir(pkg_dir, root_out, err, err_sz);
  }
  lang_pkg_workspace_info_free(root_out, members, n_members);
  return ok;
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
           "\"manifest\":\"lang.toml\",\"package\":");
    if (!m.has_package) {
      printf("null");
    } else {
      printf("{\"name\":");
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
      printf("}");
    }
    printf(",\"manifest_keys\":");
    print_json_str_array(stdout, m.keys, m.n_keys);
    printf(",\"features\":");
    print_json_str_array(stdout, m.features, m.n_features);
    printf(",\"symlink_policy\":");
    pkg_json_string(stdout, pkg_symlink_policy_name(m.symlink_policy));
    if (m.is_workspace) {
      printf(",\"workspace\":{\"members\":");
      print_json_str_array(stdout, m.workspace_members,
                           m.n_workspace_members);
      printf(",\"exclude\":");
      print_json_str_array(stdout, m.workspace_exclude,
                           m.n_workspace_exclude);
      printf("}");
    }
    printf(",\"dependencies\":[");
    for (size_t i = 0; i < m.n_deps; i++) {
      if (i > 0) {
        fputc(',', stdout);
      }
      printf("{\"name\":");
      pkg_json_string(stdout, m.deps[i].name);
      if (m.deps[i].workspace) {
        printf(",\"source\":\"workspace\",\"workspace\":true");
      } else if (m.deps[i].source == LANG_PKG_DEP_GIT) {
        printf(",\"source\":\"git\",\"git\":");
        pkg_json_string(stdout, m.deps[i].git);
        printf(",\"ref\":");
        if (m.deps[i].git_ref_kind != NULL) {
          char ref[300];
          pkg_git_norm_ref(m.deps[i].git_ref_kind, m.deps[i].git_ref, ref,
                           sizeof(ref));
          pkg_json_string(stdout, ref);
        } else {
          printf("\"head\"");
        }
        if (m.deps[i].subpath != NULL) {
          printf(",\"subpath\":");
          pkg_json_string(stdout, m.deps[i].subpath);
        }
      } else if (m.deps[i].source == LANG_PKG_DEP_REGISTRY) {
        printf(",\"source\":\"registry\",\"registry\":");
        pkg_json_string(stdout, m.deps[i].registry != NULL
                                    ? m.deps[i].registry
                                    : "default");
        printf(",\"version\":");
        pkg_json_string(stdout, m.deps[i].version_req);
      } else {
        printf(",\"source\":\"path\",\"path\":");
        pkg_json_string(stdout, m.deps[i].path);
      }
      fputc('}', stdout);
    }
    printf("],\"forbidden_keys\":[],\"warnings\":[]}\n");
  } else {
    if (m.is_workspace) {
      printf("pkg audit: workspace ok\n");
      printf("workspace members:");
      for (size_t i = 0; i < m.n_workspace_members; i++) {
        printf("%s%s", i == 0 ? " " : ", ", m.workspace_members[i]);
      }
      if (m.n_workspace_members == 0) {
        printf(" (none)");
      }
      printf("\n");
      if (m.has_package) {
        printf("package: %s@%s\n", m.name, m.version);
      }
    } else {
      printf("pkg audit: ok\n");
      printf("package: %s@%s\n", m.name, m.version);
      printf("entry: %s\n", m.entry);
    }
    printf("symlink policy: %s\n",
           pkg_symlink_policy_name(m.symlink_policy));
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
      if (m.deps[i].workspace) {
        printf("%s%s -> workspace", i == 0 ? " " : ", ", m.deps[i].name);
      } else if (m.deps[i].source == LANG_PKG_DEP_GIT) {
        printf("%s%s -> git:%s", i == 0 ? " " : ", ", m.deps[i].name,
               m.deps[i].git);
        if (m.deps[i].git_ref_kind != NULL) {
          printf(" (%s %s)", m.deps[i].git_ref_kind, m.deps[i].git_ref);
        }
        if (m.deps[i].subpath != NULL) {
          printf(" (subpath %s)", m.deps[i].subpath);
        }
      } else if (m.deps[i].source == LANG_PKG_DEP_REGISTRY) {
        printf("%s%s -> registry:%s@%s", i == 0 ? " " : ", ", m.deps[i].name,
               m.deps[i].registry != NULL ? m.deps[i].registry : "default",
               m.deps[i].version_req);
      } else {
        printf("%s%s -> %s", i == 0 ? " " : ", ", m.deps[i].name,
               m.deps[i].path);
      }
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
          "usage: lang pkg "
          "<tree|lock|vendor|fetch|audit|add|remove|update|publish> "
          "<dir> [options]\n"
          "  tree    <dir> [--json] [--symlink-policy reject|follow]\n"
          "  lock    <dir> [--check] [--symlink-policy reject|follow]\n"
          "  vendor  <dir> --out DIR [--symlink-policy reject|follow]\n"
          "  fetch   <dir> [--offline] [--locked] [--json] "
          "[--symlink-policy reject|follow]\n"
          "  audit   <dir> [--json] [--symlink-policy reject|follow]\n"
          "  add     <dir> <name> --path REL | --git URL "
          "[--rev|--tag|--branch REF] [--subpath REL]\n"
          "          <dir> <name>@<req> [--registry NAME]\n"
          "          <dir> <name> --version <req> [--registry NAME] [--json]\n"
          "  remove  <dir> <name> [--json]\n"
          "  update  <dir> [--json]\n"
          "  publish <dir> [--registry NAME] [--key PEM] [--json]\n");
  return LANG_PKG_USAGE;
}
static int cli_opt_value(const char *arg, const char *name, int argc,
                         char **argv, int *i, const char **out) {
  size_t nl = strlen(name);
  if (strcmp(arg, name) == 0) {
    if (*i + 1 >= argc) {
      fprintf(stderr, "lang: error: %s requires a value\n", name);
      return -1;
    }
    *out = argv[++(*i)];
    return 1;
  }
  if (strncmp(arg, name, nl) == 0 && arg[nl] == '=') {
    *out = arg + nl + 1;
    return 1;
  }
  return 0;
}

int lang_pkg_cli(int argc, char **argv) {
  if (argc < 1) {
    return pkg_usage();
  }
  const char *sub = argv[0];
  const char *out = NULL;
  const char *path = NULL;
  const char *git = NULL;
  const char *ref_kind = NULL;
  const char *ref_val = NULL;
  const char *subpath_opt = NULL;
  const char *version_opt = NULL;
  const char *registry_opt = NULL;
  const char *key_opt = NULL;
  const char *symlink_policy_arg = NULL;
  const char *pos_args[4];
  int npos = 0;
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
    } else {
      int r;
      const char *val = NULL;
      if ((r = cli_opt_value(a, "--out", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        out = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--path", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        path = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--git", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        git = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--rev", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        if (ref_kind != NULL) {
          fprintf(stderr,
                  "lang: error: only one of --rev/--tag/--branch allowed\n");
          return LANG_PKG_USAGE;
        }
        ref_kind = "rev";
        ref_val = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--tag", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        if (ref_kind != NULL) {
          fprintf(stderr,
                  "lang: error: only one of --rev/--tag/--branch allowed\n");
          return LANG_PKG_USAGE;
        }
        ref_kind = "tag";
        ref_val = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--branch", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        if (ref_kind != NULL) {
          fprintf(stderr,
                  "lang: error: only one of --rev/--tag/--branch allowed\n");
          return LANG_PKG_USAGE;
        }
        ref_kind = "branch";
        ref_val = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--subpath", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        subpath_opt = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--version", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        version_opt = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--registry", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        registry_opt = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--key", argc, argv, &i, &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        key_opt = val;
        continue;
      }
      if ((r = cli_opt_value(a, "--symlink-policy", argc, argv, &i,
                             &val)) != 0) {
        if (r < 0) {
          return LANG_PKG_USAGE;
        }
        symlink_policy_arg = val;
        continue;
      }
      if (a[0] == '-' && a[1] != '\0') {
        fprintf(stderr, "lang: error: unknown argument '%s'\n", a);
        return LANG_PKG_USAGE;
      }
      if (npos >= 4) {
        fprintf(stderr, "lang: error: unexpected argument '%s'\n", a);
        return LANG_PKG_USAGE;
      }
      pos_args[npos++] = a;
    }
  }
  LangPkgOptions options;
  options.symlink_policy = LANG_PKG_SYMLINK_DEFAULT;
  if (symlink_policy_arg != NULL) {
    int pol = 0;
    if (!pkg_symlink_policy_parse(symlink_policy_arg, &pol)) {
      fprintf(stderr,
              "lang: error: invalid --symlink-policy '%s' "
              "(expected reject or follow)\n",
              symlink_policy_arg);
      return LANG_PKG_USAGE;
    }
    options.symlink_policy = pol;
  }
  if (strcmp(sub, "add") == 0) {
    if (npos != 2) {
      return pkg_usage();
    }
    if (version_opt != NULL && path != NULL && git != NULL) {
      fprintf(stderr,
              "lang: error: pkg add requires exactly one of --path or "
              "--git\n");
      return LANG_PKG_USAGE;
    }
    const char *add_name = pos_args[1];
    char parsed_name[128];
    const char *req = version_opt;
    const char *at = strchr(add_name, '@');
    if (at != NULL) {
      if (path != NULL || git != NULL || version_opt != NULL ||
          strchr(at + 1, '@') != NULL || at == add_name ||
          at[1] == '\0' || (size_t)(at - add_name) >= sizeof(parsed_name) ||
          strlen(at + 1) > 128) {
        fprintf(stderr,
                "lang: error: malformed package spec '%s' (expected "
                "<name>@<version>)\n", add_name);
        return LANG_PKG_USAGE;
      }
      memcpy(parsed_name, add_name, (size_t)(at - add_name));
      parsed_name[at - add_name] = '\0';
      add_name = parsed_name;
      req = at + 1;
    }
    if (path != NULL && git != NULL) {
      fprintf(stderr,
              "lang: error: pkg add requires exactly one of --path or "
              "--git\n");
      return LANG_PKG_USAGE;
    }
    if ((path != NULL || git != NULL) &&
        (req != NULL || registry_opt != NULL)) {
      fprintf(stderr,
              "lang: error: registry version flags require a registry "
              "dependency\n");
      return LANG_PKG_USAGE;
    }
    if (path != NULL && (ref_kind != NULL || subpath_opt != NULL)) {
      fprintf(stderr,
              "lang: error: --rev/--tag/--branch/--subpath require --git\n");
      return LANG_PKG_USAGE;
    }
    if (git != NULL && req != NULL) {
      fprintf(stderr,
              "lang: error: --version/name@version cannot be combined with "
              "--git\n");
      return LANG_PKG_USAGE;
    }
    if (path == NULL && git == NULL && req == NULL) {
      fprintf(stderr,
              "lang: error: pkg add requires --path, --git, --version, or "
              "<name>@<version>\n");
      return LANG_PKG_USAGE;
    }
    if (registry_opt != NULL && req == NULL) {
      fprintf(stderr,
              "lang: error: --registry requires a version requirement\n");
      return LANG_PKG_USAGE;
    }
    if (key_opt != NULL) {
      fprintf(stderr, "lang: error: --key is only valid with pkg publish\n");
      return LANG_PKG_USAGE;
    }
    LangPkgAddSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.path = path;
    spec.git = git;
    spec.ref_kind = ref_kind;
    spec.ref = ref_val;
    spec.subpath = subpath_opt;
    spec.version = req;
    spec.registry = registry_opt;
    return lang_pkg_add_spec(pos_args[0], add_name, &spec, json, &options);
  }
  if (strcmp(sub, "publish") == 0) {
    if (npos != 1) {
      return pkg_usage();
    }
    if (path != NULL || git != NULL || ref_kind != NULL ||
        subpath_opt != NULL || version_opt != NULL) {
      fprintf(stderr,
              "lang: error: pkg publish accepts only --registry, --key, "
              "--json, and --symlink-policy\n");
      return LANG_PKG_USAGE;
    }
    return lang_pkg_publish_opts(pos_args[0], registry_opt, key_opt, json,
                                 &options);
  }
  if (path != NULL || git != NULL || ref_kind != NULL ||
      subpath_opt != NULL || version_opt != NULL || registry_opt != NULL ||
      key_opt != NULL) {
    fprintf(stderr, "lang: error: option not valid for pkg %s\n", sub);
    return LANG_PKG_USAGE;
  }
  if (strcmp(sub, "remove") == 0) {
    if (npos != 2) {
      return pkg_usage();
    }
    return lang_pkg_remove_opts(pos_args[0], pos_args[1], json, &options);
  }
  if (strcmp(sub, "update") == 0) {
    if (npos != 1) {
      return pkg_usage();
    }
    return lang_pkg_update_opts(pos_args[0], json, &options);
  }
  if (npos != 1) {
    return pkg_usage();
  }
  const char *dir = pos_args[0];
  if (strcmp(sub, "tree") == 0) {
    return lang_pkg_tree_opts(dir, json, &options);
  }
  if (strcmp(sub, "lock") == 0) {
    return lang_pkg_lock_opts(dir, !check, &options);
  }
  if (strcmp(sub, "vendor") == 0) {
    if (out == NULL) {
      fprintf(stderr, "lang: error: pkg vendor requires --out DIR\n");
      return LANG_PKG_USAGE;
    }
    return lang_pkg_vendor_opts(dir, out, &options);
  }
  if (strcmp(sub, "fetch") == 0) {
    return lang_pkg_fetch_opts(dir, offline, locked, json, &options);
  }
  if (strcmp(sub, "audit") == 0) {
    return lang_pkg_audit(dir, json);
  }
  fprintf(stderr, "lang: error: unknown pkg subcommand '%s'\n", sub);
  return pkg_usage();
}
