#include "pkg/pkg_internal.h"

#include <dirent.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
  if (n->owns_temp && n->abs_path != NULL) {
    (void)pkg_rm_rf(n->temp_root != NULL ? n->temp_root : n->abs_path);
  }
  free(n->abs_path);
  free(n->rel_path);
  free(n->git_url);
  free(n->git_ref_kind);
  free(n->git_ref);
  free(n->git_commit);
  free(n->git_subpath);
  free(n->temp_root);
  free(n->registry_name);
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
  char *rel_path;
  char *abs_path;
  LangManifest manifest;
} WsMember;

static void ws_members_free(WsMember *members, size_t n) {
  if (members == NULL) {
    return;
  }
  for (size_t i = 0; i < n; i++) {
    free(members[i].rel_path);
    free(members[i].abs_path);
    lang_manifest_free(&members[i].manifest);
  }
  free(members);
}

typedef struct {
  PkgNode *stack[PKG_MAX_DEPTH];
  size_t depth;
  int is_workspace;
  WsMember *ws_members;
  size_t n_ws_members;
} ResolveCtx;

typedef struct {
  char **items;
  size_t n;
  size_t cap;
} StrVec;

static void strvec_free(StrVec *v) {
  for (size_t i = 0; i < v->n; i++) {
    free(v->items[i]);
  }
  free(v->items);
  memset(v, 0, sizeof(*v));
}

static int strvec_push(StrVec *v, const char *s) {
  if (v->n == v->cap) {
    size_t ncap = v->cap == 0 ? 8 : v->cap * 2;
    char **ni = (char **)realloc(v->items, ncap * sizeof(char *));
    if (ni == NULL) {
      return 0;
    }
    v->items = ni;
    v->cap = ncap;
  }
  char *d = dup_str(s);
  if (d == NULL) {
    return 0;
  }
  v->items[v->n++] = d;
  return 1;
}

static int str_cmp_qs(const void *a, const void *b) {
  const char *const *sa = (const char *const *)a;
  const char *const *sb = (const char *const *)b;
  return strcmp(*sa, *sb);
}

static int seg_match_glob(const char *pat, const char *name) {
  size_t pi = 0;
  size_t ni = 0;
  size_t star = (size_t)-1;
  size_t mark = 0;
  while (name[ni] != '\0') {
    if (pat[pi] == '?' || pat[pi] == name[ni]) {
      pi++;
      ni++;
    } else if (pat[pi] == '*') {
      star = pi++;
      mark = ni;
    } else if (star != (size_t)-1) {
      pi = star + 1;
      ni = ++mark;
    } else {
      return 0;
    }
  }
  while (pat[pi] == '*') {
    pi++;
  }
  return pat[pi] == '\0';
}

static int path_has_glob(const char *p) {
  return strchr(p, '*') != NULL || strchr(p, '?') != NULL;
}

/* Match a workspace exclude pattern path-wise (one segment per pattern
 * segment; wildcards do not cross '/'). */
static int path_match_glob(const char *pat, const char *path) {
  const char *pp = pat;
  const char *ps = path;
  for (;;) {
    const char *pe = strchr(pp, '/');
    const char *se = strchr(ps, '/');
    size_t pl = pe != NULL ? (size_t)(pe - pp) : strlen(pp);
    size_t sl = se != NULL ? (size_t)(se - ps) : strlen(ps);
    char *pbuf = (char *)malloc(pl + 1);
    char *sbuf = (char *)malloc(sl + 1);
    if (pbuf == NULL || sbuf == NULL) {
      free(pbuf);
      free(sbuf);
      return 0;
    }
    memcpy(pbuf, pp, pl);
    pbuf[pl] = '\0';
    memcpy(sbuf, ps, sl);
    sbuf[sl] = '\0';
    int m = seg_match_glob(pbuf, sbuf);
    free(pbuf);
    free(sbuf);
    if (!m) {
      return 0;
    }
    if (pe == NULL && se == NULL) {
      return 1;
    }
    if (pe == NULL || se == NULL) {
      return 0;
    }
    pp = pe + 1;
    ps = se + 1;
  }
}

static int ws_path_excluded(const LangManifest *wm, const char *rel) {
  for (size_t i = 0; i < wm->n_workspace_exclude; i++) {
    if (path_match_glob(wm->workspace_exclude[i], rel)) {
      return 1;
    }
  }
  return 0;
}

static int ws_glob_expand(const char *root, const char *prefix,
                          const char *const *segs, size_t nseg, size_t idx,
                          int has_glob, StrVec *out, char *err, size_t err_sz) {
  if (idx == nseg) {
    char full[PKG_PATH_MAX];
    if (prefix[0] == '\0' || strcmp(prefix, ".") == 0) {
      if (!pkg_path_join(full, sizeof(full), root, "lang.toml")) {
        pkg_err_set(err, err_sz, "workspace path too long");
        return 0;
      }
    } else if (!pkg_path_join(full, sizeof(full), root, prefix) ||
               strlen(full) + 10 >= sizeof(full)) {
      pkg_err_set(err, err_sz, "workspace path too long");
      return 0;
    }
    if (prefix[0] != '\0') {
      char mf[PKG_PATH_MAX];
      if (!pkg_path_join(mf, sizeof(mf), root, prefix) ||
          !pkg_path_join(mf, sizeof(mf), mf, "lang.toml")) {
        pkg_err_set(err, err_sz, "workspace path too long");
        return 0;
      }
      if (has_glob && !pkg_file_exists(mf)) {
        return 1;
      }
      if (!pkg_dir_exists(full)) {
        return 1;
      }
    } else if (has_glob) {
      return 1;
    }
    if (!strvec_push(out, prefix[0] == '\0' ? "." : prefix)) {
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
    return 1;
  }
  const char *seg = segs[idx];
  if (!path_has_glob(seg)) {
    char next[PKG_PATH_MAX];
    if (prefix[0] == '\0') {
      if (strlen(seg) >= sizeof(next)) {
        pkg_err_set(err, err_sz, "workspace path too long");
        return 0;
      }
      strcpy(next, seg);
    } else if (!pkg_path_join(next, sizeof(next), prefix, seg)) {
      pkg_err_set(err, err_sz, "workspace path too long");
      return 0;
    }
    char full[PKG_PATH_MAX];
    if (!pkg_path_join(full, sizeof(full), root, next)) {
      pkg_err_set(err, err_sz, "workspace path too long");
      return 0;
    }
    struct stat st;
    if (lstat(full, &st) != 0) {
      return 1;
    }
    if (S_ISLNK(st.st_mode)) {
      pkg_err_set(err, err_sz,
                  "symlinks are not supported in workspace member paths: %s",
                  next);
      return 0;
    }
    if (!S_ISDIR(st.st_mode)) {
      return 1;
    }
    return ws_glob_expand(root, next, segs, nseg, idx + 1, has_glob, out,
                          err, err_sz);
  }
  char dirpath[PKG_PATH_MAX];
  if (prefix[0] == '\0') {
    if (strlen(root) >= sizeof(dirpath)) {
      pkg_err_set(err, err_sz, "workspace path too long");
      return 0;
    }
    strcpy(dirpath, root);
  } else if (!pkg_path_join(dirpath, sizeof(dirpath), root, prefix)) {
    pkg_err_set(err, err_sz, "workspace path too long");
    return 0;
  }
  DIR *d = opendir(dirpath);
  if (d == NULL) {
    return 1;
  }
  StrVec names;
  memset(&names, 0, sizeof(names));
  struct dirent *ent;
  int ok = 1;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
      continue;
    }
    if (strcmp(ent->d_name, ".git") == 0 || strcmp(ent->d_name, ".lang") == 0 ||
        strcmp(ent->d_name, "build") == 0 ||
        strcmp(ent->d_name, "target") == 0) {
      continue;
    }
    if (!seg_match_glob(seg, ent->d_name)) {
      continue;
    }
    if (!strvec_push(&names, ent->d_name)) {
      ok = 0;
      break;
    }
  }
  closedir(d);
  if (!ok) {
    strvec_free(&names);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  if (names.n > 1) {
    qsort(names.items, names.n, sizeof(char *), str_cmp_qs);
  }
  for (size_t i = 0; i < names.n && ok; i++) {
    char next[PKG_PATH_MAX];
    if (prefix[0] == '\0') {
      if (strlen(names.items[i]) >= sizeof(next)) {
        ok = 0;
        break;
      }
      strcpy(next, names.items[i]);
    } else if (!pkg_path_join(next, sizeof(next), prefix, names.items[i])) {
      ok = 0;
      break;
    }
    char full[PKG_PATH_MAX];
    if (!pkg_path_join(full, sizeof(full), root, next)) {
      ok = 0;
      break;
    }
    struct stat st;
    if (lstat(full, &st) != 0 || S_ISLNK(st.st_mode) ||
        !S_ISDIR(st.st_mode)) {
      continue;
    }
    if (!ws_glob_expand(root, next, segs, nseg, idx + 1, has_glob, out, err,
                        err_sz)) {
      ok = 0;
      break;
    }
  }
  strvec_free(&names);
  if (!ok && err[0] == '\0') {
    pkg_err_set(err, err_sz, "out of memory");
  }
  return ok;
}

static int workspace_load_members(const char *root, const LangManifest *wm,
                                  WsMember **out_members, size_t *out_n,
                                  char *err, size_t err_sz) {
  StrVec rels;
  memset(&rels, 0, sizeof(rels));
  if (wm->has_package) {
    if (!strvec_push(&rels, ".")) {
      pkg_err_set(err, err_sz, "out of memory");
      strvec_free(&rels);
      return 0;
    }
  }
  for (size_t i = 0; i < wm->n_workspace_members; i++) {
    const char *pat = wm->workspace_members[i];
    /* split pattern into segments */
    char *copy = dup_str(pat);
    if (copy == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      strvec_free(&rels);
      return 0;
    }
    const char *segs[512];
    size_t nseg = 0;
    char *q = copy;
    while (*q != '\0') {
      while (*q == '/') {
        q++;
      }
      if (*q == '\0') {
        break;
      }
      if (nseg >= 512) {
        free(copy);
        pkg_err_set(err, err_sz, "workspace member pattern too deep");
        strvec_free(&rels);
        return 0;
      }
      segs[nseg++] = q;
      while (*q != '\0' && *q != '/') {
        q++;
      }
      if (*q == '/') {
        *q++ = '\0';
      }
    }
    if (nseg == 0) {
      free(copy);
      continue;
    }
    int has_glob = path_has_glob(pat);
    size_t before = rels.n;
    if (!ws_glob_expand(root, "", segs, nseg, 0, has_glob, &rels, err,
                        err_sz)) {
      free(copy);
      strvec_free(&rels);
      return 0;
    }
    if (has_glob && rels.n == before) {
      free(copy);
      pkg_err_set(err, err_sz,
                  "workspace member pattern '%s' matched no packages", pat);
      strvec_free(&rels);
      return 0;
    }
    free(copy);
  }
  if (rels.n > 1) {
    qsort(rels.items, rels.n, sizeof(char *), str_cmp_qs);
  }
  /* Deduplicate after sorting. */
  size_t w = 0;
  for (size_t i = 0; i < rels.n; i++) {
    if (w > 0 && strcmp(rels.items[w - 1], rels.items[i]) == 0) {
      free(rels.items[i]);
      continue;
    }
    rels.items[w++] = rels.items[i];
  }
  rels.n = w;
  WsMember *members = NULL;
  size_t n = 0;
  for (size_t i = 0; i < rels.n; i++) {
    const char *rel = rels.items[i];
    if (ws_path_excluded(wm, rel)) {
      continue;
    }
    char abs[PKG_PATH_MAX];
    if (strcmp(rel, ".") == 0) {
      if (strlen(root) >= sizeof(abs)) {
        pkg_err_set(err, err_sz, "workspace path too long");
        goto fail;
      }
      strcpy(abs, root);
    } else if (!pkg_path_join(abs, sizeof(abs), root, rel)) {
      pkg_err_set(err, err_sz, "workspace path too long");
      goto fail;
    }
    char canon[PATH_MAX];
    if (realpath(abs, canon) == NULL) {
      pkg_err_set(err, err_sz,
                  "workspace member '%s' does not exist", rel);
      goto fail;
    }
    if (strcmp(rel, ".") != 0) {
      /* Every expanded member must be a directory with lang.toml. */
      char mf[PKG_PATH_MAX];
      if (!pkg_dir_exists(canon) ||
          !pkg_path_join(mf, sizeof(mf), canon, "lang.toml") ||
          !pkg_file_exists(mf)) {
        pkg_err_set(err, err_sz,
                    "workspace member '%s' is missing lang.toml", rel);
        goto fail;
      }
    }
    WsMember *nm = (WsMember *)realloc(members, (n + 1) * sizeof(WsMember));
    if (nm == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      goto fail;
    }
    members = nm;
    memset(&members[n], 0, sizeof(WsMember));
    members[n].rel_path = dup_str(rel);
    members[n].abs_path = dup_str(canon);
    if (members[n].rel_path == NULL || members[n].abs_path == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      n++;
      goto fail;
    }
    char merr[PKG_ERR_MAX];
    merr[0] = '\0';
    if (lang_manifest_load(canon, &members[n].manifest, merr,
                           sizeof(merr)) != 0) {
      pkg_err_set(err, err_sz, "workspace member '%s': %s", rel, merr);
      n++;
      goto fail;
    }
    n++;
    LangManifest *mm = &members[n - 1].manifest;
    if (mm->is_workspace && strcmp(rel, ".") != 0) {
      pkg_err_set(err, err_sz,
                  "nested workspace manifests are not supported: '%s'", rel);
      goto fail;
    }
    if (!mm->has_package || mm->name == NULL || mm->version == NULL) {
      pkg_err_set(err, err_sz,
                  "workspace member '%s' has no [package] table", rel);
      goto fail;
    }
    if (mm->symlink_policy_set &&
        mm->symlink_policy != wm->symlink_policy) {
      pkg_err_set(err, err_sz,
                  "workspace member '%s' symlink_policy '%s' conflicts with "
                  "workspace root policy '%s'",
                  rel, pkg_symlink_policy_name(mm->symlink_policy),
                  pkg_symlink_policy_name(wm->symlink_policy));
      goto fail;
    }
  }
  if (n == 0) {
    pkg_err_set(err, err_sz, "workspace has no member packages");
    goto fail;
  }
  for (size_t i = 0; i < n; i++) {
    for (size_t j = i + 1; j < n; j++) {
      if (strcmp(members[i].manifest.name, members[j].manifest.name) == 0) {
        pkg_err_set(err, err_sz,
                    "duplicate package name '%s' in workspace members '%s' "
                    "and '%s'",
                    members[i].manifest.name, members[i].rel_path,
                    members[j].rel_path);
        goto fail;
      }
    }
  }
  strvec_free(&rels);
  *out_members = members;
  *out_n = n;
  return 1;
fail:
  strvec_free(&rels);
  ws_members_free(members, n);
  return 0;
}

static int find_enclosing_workspace(const char *dir_abs, char *out,
                                    size_t out_sz, char *err, size_t err_sz) {
  char parent[PATH_MAX];
  if (strlen(dir_abs) >= sizeof(parent)) {
    return 0;
  }
  strcpy(parent, dir_abs);
  for (;;) {
    char *slash = strrchr(parent, '/');
    if (slash == NULL) {
      return 0;
    }
    if (slash == parent) {
      if (parent[1] == '\0') {
        return 0;
      }
      parent[1] = '\0';
    } else {
      *slash = '\0';
    }
    char mf[PKG_PATH_MAX];
    if (!pkg_path_join(mf, sizeof(mf), parent, "lang.toml") ||
        !pkg_file_exists(mf)) {
      if (strcmp(parent, "/") == 0) {
        return 0;
      }
      continue;
    }
    LangManifest wm;
    char werr[PKG_ERR_MAX];
    werr[0] = '\0';
    if (lang_manifest_load(parent, &wm, werr, sizeof(werr)) != 0) {
      if (strcmp(parent, "/") == 0) {
        return 0;
      }
      continue;
    }
    if (!wm.is_workspace) {
      lang_manifest_free(&wm);
      if (strcmp(parent, "/") == 0) {
        return 0;
      }
      continue;
    }
    WsMember *members = NULL;
    size_t n = 0;
    char derr[PKG_ERR_MAX];
    derr[0] = '\0';
    int ok = workspace_load_members(parent, &wm, &members, &n, derr,
                                    sizeof(derr));
    lang_manifest_free(&wm);
    if (ok) {
      int found = 0;
      for (size_t i = 0; i < n; i++) {
        if (strcmp(members[i].abs_path, dir_abs) == 0) {
          found = 1;
          break;
        }
      }
      ws_members_free(members, n);
      if (found) {
        if (strlen(parent) >= out_sz) {
          pkg_err_set(err, err_sz, "workspace path too long");
          return -1;
        }
        strcpy(out, parent);
        return 1;
      }
    }
    if (strcmp(parent, "/") == 0) {
      return 0;
    }
  }
}

int pkg_find_workspace_root(const char *dir, char *out_root,
                            size_t out_root_sz, int *out_is_workspace,
                            char *err, size_t err_sz) {
  if (dir == NULL || dir[0] == '\0') {
    pkg_err_set(err, err_sz, "missing package directory");
    return 0;
  }
  char dir_abs[PATH_MAX];
  if (realpath(dir, dir_abs) == NULL || !pkg_dir_exists(dir_abs)) {
    pkg_err_set(err, err_sz, "package directory '%s' does not exist", dir);
    return 0;
  }
  char mf[PKG_PATH_MAX];
  if (pkg_path_join(mf, sizeof(mf), dir_abs, "lang.toml") &&
      pkg_file_exists(mf)) {
    LangManifest m;
    char merr[PKG_ERR_MAX];
    merr[0] = '\0';
    if (lang_manifest_load(dir_abs, &m, merr, sizeof(merr)) == 0) {
      int is_ws = m.is_workspace;
      lang_manifest_free(&m);
      if (is_ws) {
        if (strlen(dir_abs) >= out_root_sz) {
          pkg_err_set(err, err_sz, "workspace path too long");
          return 0;
        }
        strcpy(out_root, dir_abs);
        if (out_is_workspace != NULL) {
          *out_is_workspace = 1;
        }
        return 1;
      }
    }
  }
  char ws[PATH_MAX];
  char ferr[PKG_ERR_MAX];
  ferr[0] = '\0';
  int r = find_enclosing_workspace(dir_abs, ws, sizeof(ws), ferr,
                                   sizeof(ferr));
  if (r < 0) {
    pkg_err_set(err, err_sz, "%s", ferr);
    return 0;
  }
  if (r == 1) {
    if (strlen(ws) >= out_root_sz) {
      pkg_err_set(err, err_sz, "workspace path too long");
      return 0;
    }
    strcpy(out_root, ws);
    if (out_is_workspace != NULL) {
      *out_is_workspace = 1;
    }
    return 1;
  }
  if (strlen(dir_abs) >= out_root_sz) {
    pkg_err_set(err, err_sz, "package path too long");
    return 0;
  }
  strcpy(out_root, dir_abs);
  if (out_is_workspace != NULL) {
    *out_is_workspace = 0;
  }
  return 1;
}

static void hex40_normalize(char *s) {
  for (size_t i = 0; s[i] != '\0'; i++) {
    if (s[i] >= 'A' && s[i] <= 'F') {
      s[i] = (char)(s[i] - 'A' + 'a');
    }
  }
}

static int node_add(PkgGraph *g, const LangManifest *m, const char *abs_path,
                    const char *rel_path, int is_root, int workspace_member,
                    int source_kind, const char *git_url,
                    const char *git_ref_kind, const char *git_ref,
                    const char *git_commit, const char *git_subpath,
                    const char *temp_root, const char *registry_name,
                    int owns_temp, PkgNode **out, char *err, size_t err_sz) {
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
  n->source_kind = source_kind;
  n->git_url = dup_str(git_url);
  n->git_ref_kind = dup_str(git_ref_kind);
  n->git_ref = dup_str(git_ref);
  n->git_commit = dup_str(git_commit);
  n->git_subpath = dup_str(git_subpath);
  n->temp_root = dup_str(temp_root);
  n->registry_name = dup_str(registry_name);
  n->is_root = is_root;
  n->workspace_member = workspace_member;
  int ok = n->name != NULL && n->version != NULL && n->entry != NULL &&
           (m->compiler == NULL || n->compiler != NULL) &&
           (m->n_features == 0 ||
            (n->features != NULL && n->features[m->n_features - 1] != NULL)) &&
           (m->n_deps == 0 ||
            (n->dep_names != NULL && n->dep_names[m->n_deps - 1] != NULL)) &&
           n->abs_path != NULL &&
           (rel_path == NULL || n->rel_path != NULL) &&
           (git_url == NULL || n->git_url != NULL) &&
           (git_ref_kind == NULL || n->git_ref_kind != NULL) &&
           (git_ref == NULL || n->git_ref != NULL) &&
           (git_commit == NULL || n->git_commit != NULL) &&
           (git_subpath == NULL || n->git_subpath != NULL) &&
           (temp_root == NULL || n->temp_root != NULL) &&
           (registry_name == NULL || n->registry_name != NULL);
  if (!ok) {
    pkg_err_set(err, err_sz, "out of memory");
    node_free(n);
    return 0;
  }
  n->owns_temp = owns_temp;
  g->n_nodes++;
  *out = n;
  return 1;
}

static int git_package_dir(const char *checkout_root, const char *subpath,
                           char *out, size_t out_sz, const char *dep_name,
                           const char *pkg_name, const char *commit, char *err,
                           size_t err_sz) {
  if (subpath == NULL) {
    if (strlen(checkout_root) >= out_sz) {
      pkg_err_set(err, err_sz, "git checkout path too long");
      return 0;
    }
    strcpy(out, checkout_root);
    return 1;
  }
  char joined[PKG_PATH_MAX];
  if (!pkg_path_join(joined, sizeof(joined), checkout_root, subpath)) {
    pkg_err_set(err, err_sz, "git subpath path too long");
    return 0;
  }
  char root_real[PATH_MAX];
  char sub_real[PATH_MAX];
  if (realpath(checkout_root, root_real) == NULL ||
      realpath(joined, sub_real) == NULL || !pkg_dir_exists(sub_real)) {
    pkg_err_set(err, err_sz,
                "dependency '%s' of package '%s': git subpath '%s' does not "
                "exist at commit %s", dep_name, pkg_name, subpath, commit);
    return 0;
  }
  size_t rl = strlen(root_real);
  if (strncmp(sub_real, root_real, rl) != 0 ||
      (sub_real[rl] != '\0' && sub_real[rl] != '/')) {
    pkg_err_set(err, err_sz,
                "dependency '%s' of package '%s': git subpath '%s' escapes "
                "the repository", dep_name, pkg_name, subpath);
    return 0;
  }
  if (strlen(sub_real) >= out_sz) {
    pkg_err_set(err, err_sz, "git subpath path too long");
    return 0;
  }
  strcpy(out, sub_real);
  return 1;
}

static int resolve_node(ResolveCtx *ctx, PkgGraph *g,
                        const LangManifest *m, const char *abs_dir,
                        const char *rel_path, int is_root,
                        int workspace_member, int source_kind,
                        const char *git_url, const char *git_ref_kind,
                        const char *git_ref, const char *git_commit,
                        const char *git_subpath, const char *temp_root,
                        const char *registry_name, int owns_temp,
                        const PkgResolveOpts *opts, PkgNode **out, char *err,
                        size_t err_sz) {
  if (ctx->depth >= PKG_MAX_DEPTH) {
    pkg_err_set(err, err_sz, "dependency graph exceeds depth limit %u",
                PKG_MAX_DEPTH);
    return 0;
  }
  /* Existing node by canonical path/tree? */
  for (size_t i = 0; i < g->n_nodes; i++) {
    PkgNode *n = &g->nodes[i];
    if (strcmp(n->abs_path, abs_dir) == 0) {
      int git_conflict =
          source_kind == LANG_PKG_DEP_GIT &&
          (n->git_url == NULL || git_url == NULL ||
           strcmp(n->git_url, git_url) != 0 || n->git_commit == NULL ||
           git_commit == NULL || strcmp(n->git_commit, git_commit) != 0 ||
           strcmp(n->git_subpath != NULL ? n->git_subpath : "",
                  git_subpath != NULL ? git_subpath : "") != 0);
      int reg_conflict =
          source_kind == LANG_PKG_DEP_REGISTRY &&
          (n->registry_name == NULL || registry_name == NULL ||
           strcmp(n->registry_name, registry_name) != 0 ||
           strcmp(n->version, m->version) != 0);
      if (n->source_kind != source_kind || git_conflict || reg_conflict) {
        pkg_err_set(err, err_sz,
                    "package source conflict at %s for '%s'",
                    rel_path != NULL ? rel_path : abs_dir, m->name);
        return 0;
      }
      if (strcmp(n->name, m->name) != 0) {
        pkg_err_set(err, err_sz,
                    "package at %s has conflicting names '%s' and '%s'",
                    rel_path != NULL ? rel_path : abs_dir, n->name, m->name);
        return 0;
      }
      if (workspace_member || ctx->is_workspace) {
        for (size_t wi = 0; wi < ctx->n_ws_members; wi++) {
          if (strcmp(ctx->ws_members[wi].abs_path, abs_dir) == 0) {
            n->workspace_member = 1;
            break;
          }
        }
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
      if (source_kind == LANG_PKG_DEP_GIT &&
          g->nodes[i].source_kind == LANG_PKG_DEP_GIT &&
          g->nodes[i].git_url != NULL && git_url != NULL &&
          strcmp(g->nodes[i].git_url, git_url) == 0 &&
          g->nodes[i].git_commit != NULL && git_commit != NULL &&
          strcmp(g->nodes[i].git_commit, git_commit) == 0 &&
          strcmp(g->nodes[i].git_subpath != NULL ? g->nodes[i].git_subpath
                                                 : "",
                 git_subpath != NULL ? git_subpath : "") == 0) {
        /* Same git identity reached through another checkout directory. */
        *out = &g->nodes[i];
        return 1;
      }
      if (source_kind == LANG_PKG_DEP_REGISTRY &&
          g->nodes[i].source_kind == LANG_PKG_DEP_REGISTRY &&
          g->nodes[i].registry_name != NULL && registry_name != NULL &&
          strcmp(g->nodes[i].registry_name, registry_name) == 0 &&
          strcmp(g->nodes[i].version, m->version) == 0) {
        *out = &g->nodes[i];
        return 1;
      }
      if (source_kind == LANG_PKG_DEP_REGISTRY &&
          g->nodes[i].source_kind == LANG_PKG_DEP_REGISTRY &&
          g->nodes[i].registry_name != NULL && registry_name != NULL &&
          strcmp(g->nodes[i].registry_name, registry_name) == 0 &&
          strcmp(g->nodes[i].version, m->version) != 0) {
        pkg_err_set(err, err_sz,
                    "incompatible registry versions for '%s': %s vs %s "
                    "(multiple versions of one package name in a single "
                    "dependency graph are not supported; use compatible "
                    "SemVer ranges or separate packages)",
                    m->name, g->nodes[i].version, m->version);
        return 0;
      }
      const char *old_src =
          g->nodes[i].source_kind == LANG_PKG_DEP_GIT
              ? (g->nodes[i].git_url != NULL ? g->nodes[i].git_url : "git")
              : g->nodes[i].source_kind == LANG_PKG_DEP_REGISTRY
                    ? (g->nodes[i].registry_name != NULL
                           ? g->nodes[i].registry_name
                           : "registry")
                    : (g->nodes[i].rel_path != NULL ? g->nodes[i].rel_path
                                                    : ".");
      const char *new_src =
          source_kind == LANG_PKG_DEP_GIT
              ? (git_url != NULL ? git_url : "git")
              : source_kind == LANG_PKG_DEP_REGISTRY
                    ? (registry_name != NULL ? registry_name : "registry")
                    : (rel_path != NULL ? rel_path : ".");
      pkg_err_set(err, err_sz,
                  "duplicate package name '%s' from different sources (%s vs "
                  "%s)", m->name, old_src, new_src);
      return 0;
    }
  }
  PkgNode *n = NULL;
  if (!node_add(g, m, abs_dir, rel_path, is_root, workspace_member,
                source_kind, git_url, git_ref_kind, git_ref, git_commit,
                git_subpath, temp_root, registry_name, owns_temp, &n, err,
                err_sz)) {
    return 0;
  }
  if (!is_root || workspace_member) {
    PkgTree *tree = (PkgTree *)calloc(1, sizeof(PkgTree));
    if (tree == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
    int eff_policy = opts->symlink_policy == LANG_PKG_SYMLINK_DEFAULT
                         ? LANG_PKG_SYMLINK_REJECT
                         : opts->symlink_policy;
    if (!pkg_tree_hash_policy(abs_dir, eff_policy, tree, err, err_sz)) {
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
    if (dep->workspace) {
      const WsMember *wm = NULL;
      if (!ctx->is_workspace) {
        pkg_err_set(err, err_sz,
                    "dependency '%s' of package '%s': workspace = true "
                    "requires a workspace manifest",
                    dep->name, m->name);
        return 0;
      }
      for (size_t wi = 0; wi < ctx->n_ws_members; wi++) {
        if (strcmp(ctx->ws_members[wi].manifest.name, dep->name) == 0) {
          wm = &ctx->ws_members[wi];
          break;
        }
      }
      if (wm == NULL) {
        pkg_err_set(err, err_sz,
                    "dependency '%s' of package '%s': workspace member not "
                    "found",
                    dep->name, m->name);
        return 0;
      }
      if (strcmp(wm->manifest.name, dep->name) != 0) {
        pkg_err_set(err, err_sz,
                    "dependency '%s' of package '%s': workspace member name "
                    "mismatch ('%s')",
                    dep->name, m->name, wm->manifest.name);
        return 0;
      }
      PkgNode *child = NULL;
      int ok = resolve_node(ctx, g, &wm->manifest, wm->abs_path,
                            wm->rel_path, 0, 1, LANG_PKG_DEP_PATH, NULL,
                            NULL, NULL, NULL, NULL, NULL, NULL, 0, opts,
                            &child, err, err_sz);
      if (!ok) {
        return 0;
      }
      continue;
    }
    if (dep->source == LANG_PKG_DEP_GIT) {
      char dep_url[PKG_PATH_MAX];
      if (dep->git[0] == '/' || strncmp(dep->git, "file://", 7) == 0 ||
          strstr(dep->git, "://") != NULL || dep->git[0] == '-' ||
          dep->git[0] == '\0') {
        if (strlen(dep->git) >= sizeof(dep_url)) {
          pkg_err_set(err, err_sz, "dependency '%s' git URL too long",
                      dep->name);
          return 0;
        }
        strcpy(dep_url, dep->git);
      } else {
        if (!pkg_path_join(dep_url, sizeof(dep_url), abs_dir, dep->git)) {
          pkg_err_set(err, err_sz, "dependency '%s' git path too long",
                      dep->name);
          return 0;
        }
      }
      /* For local git paths keep the manifest-relative spelling so the lock
       * file is deterministic and portable within the package layout. */
      const char *lock_url = dep->git;
      (void)dep_url;
      char commit[41];
      char ref_norm[300];
      pkg_git_norm_ref(dep->git_ref_kind, dep->git_ref, ref_norm,
                       sizeof(ref_norm));
      char pin_commit[41];
      char pin_tree[65];
      memset(commit, 0, sizeof(commit));
      memset(pin_tree, 0, sizeof(pin_tree));
      int have_pin = 0;
      if (!opts->refresh_git &&
          pkg_lock_lookup_git(g->root_dir, dep->name, lock_url,
                              dep->git_ref_kind, dep->git_ref, dep->subpath,
                              pin_commit, pin_tree, NULL, 0)) {
        int rev_conflict = 0;
        if (dep->git_ref_kind != NULL &&
            strcmp(dep->git_ref_kind, "rev") == 0 &&
            strlen(dep->git_ref) == 40) {
          char lowered[41];
          strcpy(lowered, dep->git_ref);
          hex40_normalize(lowered);
          if (strcmp(lowered, pin_commit) != 0) {
            rev_conflict = 1;
          }
        }
        if (!rev_conflict) {
          strcpy(commit, pin_commit);
          have_pin = 1;
        }
      }
      int dep_owns_temp = 0;
      char checkout_dir[PKG_PATH_MAX];
      checkout_dir[0] = '\0';
      char expected_tree[65];
      expected_tree[0] = '\0';
      if (have_pin && pin_tree[0] != '\0') {
        strcpy(expected_tree, pin_tree);
      }
      /* 1) cached snapshot under .lang/pkg/<name> */
      int resolved = 0;
      int cache_corrupt = 0;
      if (have_pin) {
        char cache_dir[PKG_PATH_MAX];
        if (pkg_path_join(cache_dir, sizeof(cache_dir), g->root_dir,
                          ".lang/pkg") &&
            pkg_path_join(cache_dir, sizeof(cache_dir), cache_dir,
                          dep->name) &&
            pkg_dir_exists(cache_dir)) {
          PkgTree cache_tree;
          if (!pkg_tree_hash_policy(
                  cache_dir,
                  opts->symlink_policy == LANG_PKG_SYMLINK_DEFAULT
                      ? LANG_PKG_SYMLINK_REJECT
                      : opts->symlink_policy,
                  &cache_tree, err, err_sz)) {
            return 0;
          }
          if (expected_tree[0] == '\0' ||
              strcmp(cache_tree.tree_sha, expected_tree) == 0) {
            strcpy(checkout_dir, cache_dir);
            pkg_tree_free(&cache_tree);
            resolved = 1;
          } else {
            pkg_tree_free(&cache_tree);
            cache_corrupt = 1;
          }
        }
        if (!resolved) {
          char vendor_dir[PKG_PATH_MAX];
          if (pkg_path_join(vendor_dir, sizeof(vendor_dir), g->root_dir,
                            "vendor") &&
              pkg_path_join(vendor_dir, sizeof(vendor_dir), vendor_dir,
                            dep->name) &&
              pkg_dir_exists(vendor_dir)) {
            PkgTree vtree;
            if (!pkg_tree_hash_policy(
                    vendor_dir,
                    opts->symlink_policy == LANG_PKG_SYMLINK_DEFAULT
                        ? LANG_PKG_SYMLINK_REJECT
                        : opts->symlink_policy,
                    &vtree, err, err_sz)) {
              return 0;
            }
            if (strcmp(vtree.tree_sha, expected_tree) == 0) {
              strcpy(checkout_dir, vendor_dir);
              pkg_tree_free(&vtree);
              resolved = 1;
            } else {
              pkg_tree_free(&vtree);
              if (opts->offline) {
                pkg_err_set(err, err_sz,
                            "vendor integrity error for git dependency '%s': "
                            "tree hash mismatch (expected %s)",
                            dep->name, expected_tree);
                return 0;
              }
            }
          }
        }
        if (!resolved && opts->offline) {
          if (cache_corrupt) {
            pkg_err_set(err, err_sz,
                        "cache integrity error for git dependency '%s': "
                        "tree hash mismatch (expected %s); run `lang pkg "
                        "fetch`",
                        dep->name, expected_tree);
          } else {
            pkg_err_set(err, err_sz,
                        "git dependency '%s' needs fetch: commit %s is not in "
                        ".lang/pkg or vendor (offline)",
                        dep->name, commit);
          }
          return 0;
        }
        if (!resolved) {
          char tmp[PKG_PATH_MAX];
          if (!pkg_git_checkout(lock_url, abs_dir, commit,
                                opts->allow_network, tmp, sizeof(tmp), err,
                                err_sz)) {
            return 0;
          }
          dep_owns_temp = 1;
          strcpy(checkout_dir, tmp);
          char hash_dir[PKG_PATH_MAX];
          if (!git_package_dir(checkout_dir, dep->subpath, hash_dir,
                               sizeof(hash_dir), dep->name, m->name, commit,
                               err, err_sz)) {
            (void)pkg_rm_rf(checkout_dir);
            return 0;
          }
          PkgTree t;
          if (!pkg_tree_hash_policy(
                  hash_dir,
                  opts->symlink_policy == LANG_PKG_SYMLINK_DEFAULT
                      ? LANG_PKG_SYMLINK_REJECT
                      : opts->symlink_policy,
                  &t, err, err_sz)) {
            (void)pkg_rm_rf(checkout_dir);
            return 0;
          }
          if (expected_tree[0] != '\0' &&
              strcmp(t.tree_sha, expected_tree) != 0) {
            pkg_err_set(err, err_sz,
                        "git dependency '%s' commit %s tree hash mismatch "
                        "(locked %s, got %s)",
                        dep->name, commit, expected_tree, t.tree_sha);
            pkg_tree_free(&t);
            (void)pkg_rm_rf(checkout_dir);
            return 0;
          }
          pkg_tree_free(&t);
          resolved = 1;
        }
      } else {
        if (opts->offline) {
          pkg_err_set(err, err_sz,
                      "git dependency '%s' needs fetch (offline; no pinned "
                      "commit in lang.lock)",
                      dep->name);
          return 0;
        }
        if (!pkg_git_resolve_commit(lock_url, abs_dir, dep->git_ref_kind,
                                    dep->git_ref, opts->allow_network,
                                    commit, err, err_sz)) {
          return 0;
        }
        char tmp[PKG_PATH_MAX];
        if (!pkg_git_checkout(lock_url, abs_dir, commit,
                              opts->allow_network, tmp, sizeof(tmp), err,
                              err_sz)) {
          return 0;
        }
        dep_owns_temp = 1;
        strcpy(checkout_dir, tmp);
        resolved = 1;
      }
      if (!resolved) {
        pkg_err_set(err, err_sz, "cannot resolve git dependency '%s'",
                    dep->name);
        return 0;
      }
      /* For a newly checked-out repository with a package subpath, locate
       * and validate the package directory inside the checkout root. Cached
       * and vendored snapshots already contain only the package tree. */
      char package_dir[PKG_PATH_MAX];
      if (dep_owns_temp && dep->subpath != NULL) {
        if (!git_package_dir(checkout_dir, dep->subpath, package_dir,
                             sizeof(package_dir), dep->name, m->name, commit,
                             err, err_sz)) {
          (void)pkg_rm_rf(checkout_dir);
          return 0;
        }
      } else {
        if (strlen(checkout_dir) >= sizeof(package_dir)) {
          pkg_err_set(err, err_sz, "git checkout path too long");
          if (dep_owns_temp) {
            (void)pkg_rm_rf(checkout_dir);
          }
          return 0;
        }
        strcpy(package_dir, checkout_dir);
      }
      /* Reuse an existing graph node for the same git identity, otherwise
       * discard duplicate temporary checkout. */
      PkgNode *existing_git = NULL;
      for (size_t j = 0; j < g->n_nodes; j++) {
        PkgNode *en = &g->nodes[j];
        if (en->source_kind == LANG_PKG_DEP_GIT && en->git_url != NULL &&
            strcmp(en->git_url, lock_url) == 0 && en->git_commit != NULL &&
            strcmp(en->git_commit, commit) == 0 &&
            strcmp(en->git_subpath != NULL ? en->git_subpath : "",
                   dep->subpath != NULL ? dep->subpath : "") == 0) {
          existing_git = en;
          break;
        }
      }
      const char *use_dir = package_dir;
      if (existing_git != NULL) {
        if (dep_owns_temp) {
          (void)pkg_rm_rf(checkout_dir);
          dep_owns_temp = 0;
        }
        use_dir = existing_git->abs_path;
      }
      char got_static[PKG_PATH_MAX];
      if (strlen(use_dir) >= sizeof(got_static)) {
        pkg_err_set(err, err_sz, "git checkout path too long");
        if (dep_owns_temp) {
          (void)pkg_rm_rf(checkout_dir);
        }
        return 0;
      }
      strcpy(got_static, use_dir);
      const char *owned_root =
          (dep_owns_temp && dep->subpath != NULL) ? checkout_dir : NULL;
      char manifest_path[PKG_PATH_MAX];
      if (!pkg_path_join(manifest_path, sizeof(manifest_path), got_static,
                         "lang.toml") ||
          !pkg_file_exists(manifest_path)) {
        pkg_err_set(err, err_sz,
                    "dependency '%s' of package '%s': missing lang.toml at "
                    "git commit %s",
                    dep->name, m->name, commit);
        if (dep_owns_temp) {
          (void)pkg_rm_rf(checkout_dir);
        }
        return 0;
      }
      LangManifest dm;
      char derr[PKG_ERR_MAX];
      if (lang_manifest_load(got_static, &dm, derr, sizeof(derr)) != 0) {
        pkg_err_set(err, err_sz, "dependency '%s' of package '%s': %s",
                    dep->name, m->name, derr);
        if (dep_owns_temp) {
          (void)pkg_rm_rf(checkout_dir);
        }
        return 0;
      }
      if (strcmp(dm.name, dep->name) != 0) {
        pkg_err_set(err, err_sz,
                    "dependency key '%s' in package '%s' points to manifest "
                    "declaring name '%s'",
                    dep->name, m->name, dm.name);
        lang_manifest_free(&dm);
        if (dep_owns_temp) {
          (void)pkg_rm_rf(checkout_dir);
        }
        return 0;
      }
      PkgNode *child = NULL;
      int ok = resolve_node(ctx, g, &dm, got_static, NULL, 0, 0,
                            LANG_PKG_DEP_GIT, lock_url, dep->git_ref_kind,
                            dep->git_ref, commit, dep->subpath, owned_root,
                            NULL, dep_owns_temp, opts, &child, err, err_sz);
      lang_manifest_free(&dm);
      if (!ok) {
        return 0;
      }
      continue;
    }
    if (dep->source == LANG_PKG_DEP_REGISTRY) {
      PkgRegistryConfig *regs = NULL;
      size_t n_regs = 0;
      const PkgRegistryConfig *cfg = NULL;
      const char *reg_name = dep->registry != NULL ? dep->registry : "default";
      char pin_version[128];
      char pin_tree[65];
      pin_version[0] = '\0';
      pin_tree[0] = '\0';
      int have_pin = 0;
      if (!opts->refresh_git &&
          pkg_lock_lookup_registry(g->root_dir, dep->name, reg_name,
                                   pin_version, sizeof(pin_version), pin_tree,
                                   NULL, 0)) {
        int sat = pkg_semver_satisfies(pin_version, dep->version_req);
        if (sat != 1) {
          pkg_err_set(err, err_sz,
                      "locked version '%s' of registry dependency '%s' does "
                      "not satisfy '%s' (run `lang pkg update`)", pin_version,
                      dep->name, dep->version_req);
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
        have_pin = 1;
      }
      int eff_policy = opts->symlink_policy == LANG_PKG_SYMLINK_DEFAULT
                           ? LANG_PKG_SYMLINK_REJECT
                           : opts->symlink_policy;
      char expected_tree[65];
      expected_tree[0] = '\0';
      if (have_pin && pin_tree[0] != '\0') {
        strcpy(expected_tree, pin_tree);
      }
      int owned_temp = 0;
      char checkout_dir[PKG_PATH_MAX];
      checkout_dir[0] = '\0';
      int resolved = 0;
      int cache_corrupt = 0;
      if (have_pin) {
        char cache_dir[PKG_PATH_MAX];
        if (pkg_path_join(cache_dir, sizeof(cache_dir), g->root_dir,
                          ".lang/pkg") &&
            pkg_path_join(cache_dir, sizeof(cache_dir), cache_dir,
                          dep->name) &&
            pkg_dir_exists(cache_dir)) {
          PkgTree cache_tree;
          if (!pkg_tree_hash_policy(cache_dir, eff_policy, &cache_tree, err,
                                    err_sz)) {
            pkg_registry_config_free(regs, n_regs);
            return 0;
          }
          if (expected_tree[0] == '\0' ||
              strcmp(cache_tree.tree_sha, expected_tree) == 0) {
            strcpy(checkout_dir, cache_dir);
            pkg_tree_free(&cache_tree);
            resolved = 1;
          } else {
            pkg_tree_free(&cache_tree);
            cache_corrupt = 1;
          }
        }
        if (!resolved) {
          char vendor_dir[PKG_PATH_MAX];
          if (pkg_path_join(vendor_dir, sizeof(vendor_dir), g->root_dir,
                            "vendor") &&
              pkg_path_join(vendor_dir, sizeof(vendor_dir), vendor_dir,
                            dep->name) &&
              pkg_dir_exists(vendor_dir)) {
            PkgTree vtree;
            if (!pkg_tree_hash_policy(vendor_dir, eff_policy, &vtree, err,
                                      err_sz)) {
              pkg_registry_config_free(regs, n_regs);
              return 0;
            }
            if (strcmp(vtree.tree_sha, expected_tree) == 0) {
              strcpy(checkout_dir, vendor_dir);
              pkg_tree_free(&vtree);
              resolved = 1;
            } else {
              pkg_tree_free(&vtree);
              if (opts->offline) {
                pkg_err_set(err, err_sz,
                            "vendor integrity error for registry dependency "
                            "'%s': tree hash mismatch (expected %s)",
                            dep->name, expected_tree);
                pkg_registry_config_free(regs, n_regs);
                return 0;
              }
            }
          }
        }
        if (!resolved && opts->offline) {
          if (cache_corrupt) {
            pkg_err_set(err, err_sz,
                        "cache integrity error for registry dependency '%s': "
                        "tree hash mismatch (expected %s); run `lang pkg "
                        "fetch`", dep->name, expected_tree);
          } else {
            pkg_err_set(err, err_sz,
                        "registry dependency '%s' needs fetch: version %s is "
                        "not in .lang/pkg or vendor (offline)", dep->name,
                        pin_version);
          }
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
      } else if (opts->offline) {
        pkg_err_set(err, err_sz,
                    "registry dependency '%s' needs fetch (offline; no pinned "
                    "version in lang.lock)", dep->name);
        pkg_registry_config_free(regs, n_regs);
        return 0;
      }
      char selected_version[128];
      selected_version[0] = '\0';
      if (!resolved) {
        char rcfg_err[PKG_ERR_MAX];
        rcfg_err[0] = '\0';
        if (!pkg_registry_config_load(g->root_dir, &regs, &n_regs, rcfg_err,
                                      sizeof(rcfg_err))) {
          pkg_err_set(err, err_sz,
                      "dependency '%s' of package '%s': %s", dep->name,
                      m->name, rcfg_err);
          return 0;
        }
        cfg = pkg_registry_config_find(regs, n_regs, reg_name);
        if (cfg == NULL) {
          pkg_err_set(err, err_sz,
                      "dependency '%s' of package '%s': registry '%s' is not "
                      "configured in .lang/registries.toml", dep->name,
                      m->name, reg_name);
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
        char sel_version[128];
        char sel_tree[65];
        char store_path[PKG_PATH_MAX];
        int sel_owned = 0;
        sel_version[0] = '\0';
        sel_tree[0] = '\0';
        store_path[0] = '\0';
        if (!pkg_registry_select_version(
                cfg, dep->name, dep->version_req,
                have_pin ? pin_version : NULL, opts->allow_network,
                eff_policy, sel_version, sizeof(sel_version), sel_tree,
                store_path, sizeof(store_path), &sel_owned, err, err_sz)) {
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
        if (have_pin && expected_tree[0] != '\0' &&
            strcmp(sel_tree, expected_tree) != 0) {
          pkg_err_set(err, err_sz,
                      "registry integrity error for '%s': locked tree hash %s "
                      "does not match registry index %s", dep->name,
                      expected_tree, sel_tree);
          if (sel_owned) {
            (void)pkg_rm_rf(store_path);
          }
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
        strcpy(selected_version, sel_version);
        char tmpl[PKG_PATH_MAX];
        const char *tmpbase = getenv("TMPDIR");
        if (tmpbase == NULL || tmpbase[0] == '\0') {
          tmpbase = "/tmp";
        }
        if (snprintf(tmpl, sizeof(tmpl), "%s/lang-pkg-registry-XXXXXX",
                     tmpbase) < 0 ||
            mkdtemp(tmpl) == NULL) {
          if (sel_owned) {
            (void)pkg_rm_rf(store_path);
          }
          pkg_err_set(err, err_sz,
                      "cannot create temporary registry package directory");
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
        if (!pkg_copy_tree_policy(store_path, tmpl, eff_policy, err,
                                  err_sz)) {
          (void)pkg_rm_rf(tmpl);
          if (sel_owned) {
            (void)pkg_rm_rf(store_path);
          }
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
        if (sel_owned) {
          (void)pkg_rm_rf(store_path);
        }
        PkgTree copied;
        if (!pkg_tree_hash_policy(tmpl, eff_policy, &copied, err, err_sz)) {
          (void)pkg_rm_rf(tmpl);
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
        if (strcmp(copied.tree_sha, sel_tree) != 0) {
          pkg_err_set(err, err_sz,
                      "registry integrity error for '%s@%s': copied tree hash "
                      "mismatch (expected %s, got %s)", dep->name, sel_version,
                      sel_tree, copied.tree_sha);
          pkg_tree_free(&copied);
          (void)pkg_rm_rf(tmpl);
          pkg_registry_config_free(regs, n_regs);
          return 0;
        }
        pkg_tree_free(&copied);
        owned_temp = 1;
        strcpy(checkout_dir, tmpl);
        resolved = 1;
      } else if (have_pin) {
        strcpy(selected_version, pin_version);
      }
      pkg_registry_config_free(regs, n_regs);
      if (!resolved) {
        pkg_err_set(err, err_sz,
                    "cannot resolve registry dependency '%s'", dep->name);
        return 0;
      }
      PkgNode *existing_reg = NULL;
      for (size_t j = 0; j < g->n_nodes; j++) {
        PkgNode *en = &g->nodes[j];
        if (en->source_kind == LANG_PKG_DEP_REGISTRY &&
            en->registry_name != NULL &&
            strcmp(en->name, dep->name) == 0 &&
            strcmp(en->registry_name, reg_name) == 0 &&
            strcmp(en->version, selected_version) == 0) {
          existing_reg = en;
          break;
        }
      }
      const char *use_dir = checkout_dir;
      if (existing_reg != NULL) {
        if (owned_temp) {
          (void)pkg_rm_rf(checkout_dir);
        }
        use_dir = existing_reg->abs_path;
        owned_temp = 0;
      }
      if (strlen(use_dir) >= PKG_PATH_MAX) {
        pkg_err_set(err, err_sz, "registry checkout path too long");
        if (owned_temp) {
          (void)pkg_rm_rf(use_dir);
        }
        return 0;
      }
      char reg_dir_static[PKG_PATH_MAX];
      strcpy(reg_dir_static, use_dir);
      char manifest_path[PKG_PATH_MAX];
      if (!pkg_path_join(manifest_path, sizeof(manifest_path),
                         reg_dir_static, "lang.toml") ||
          !pkg_file_exists(manifest_path)) {
        pkg_err_set(err, err_sz,
                    "dependency '%s' of package '%s': missing lang.toml at "
                    "registry package %s@%s", dep->name, m->name, dep->name,
                    selected_version);
        if (owned_temp) {
          (void)pkg_rm_rf(reg_dir_static);
        }
        return 0;
      }
      LangManifest dm;
      char derr[PKG_ERR_MAX];
      if (lang_manifest_load(reg_dir_static, &dm, derr, sizeof(derr)) != 0) {
        pkg_err_set(err, err_sz, "dependency '%s' of package '%s': %s",
                    dep->name, m->name, derr);
        if (owned_temp) {
          (void)pkg_rm_rf(reg_dir_static);
        }
        return 0;
      }
      if (strcmp(dm.name, dep->name) != 0 ||
          strcmp(dm.version, selected_version) != 0) {
        pkg_err_set(err, err_sz,
                    "registry dependency '%s' resolved to %s@%s but its "
                    "manifest declares %s@%s", dep->name,
                    selected_version, selected_version, dm.name, dm.version);
        lang_manifest_free(&dm);
        if (owned_temp) {
          (void)pkg_rm_rf(reg_dir_static);
        }
        return 0;
      }
      PkgNode *child = NULL;
      int ok = resolve_node(ctx, g, &dm, reg_dir_static, NULL, 0, 0,
                            LANG_PKG_DEP_REGISTRY, NULL, NULL, NULL, NULL,
                            NULL, NULL, reg_name, owned_temp, opts, &child,
                            err, err_sz);
      lang_manifest_free(&dm);
      if (!ok) {
        return 0;
      }
      continue;
    }
    char joined[PKG_PATH_MAX];
    if (!pkg_path_join(joined, sizeof(joined), abs_dir, dep->path)) {
      pkg_err_set(err, err_sz, "dependency '%s' path too long", dep->name);
      return 0;
    }
    char resolved_path[PATH_MAX];
    if (realpath(joined, resolved_path) == NULL) {
      pkg_err_set(err, err_sz,
                  "dependency '%s' of package '%s': path '%s' does not "
                  "exist (needs fetch)",
                  dep->name, m->name, dep->path);
      return 0;
    }
    if (!pkg_dir_exists(resolved_path)) {
      pkg_err_set(err, err_sz,
                  "dependency '%s' of package '%s': path '%s' is not a "
                  "directory",
                  dep->name, m->name, dep->path);
      return 0;
    }
    char manifest_path[PKG_PATH_MAX];
    if (!pkg_path_join(manifest_path, sizeof(manifest_path), resolved_path,
                       "lang.toml") ||
        !pkg_file_exists(manifest_path)) {
      pkg_err_set(err, err_sz,
                  "dependency '%s' of package '%s': missing lang.toml at "
                  "path '%s'",
                  dep->name, m->name, dep->path);
      return 0;
    }
    char dep_rel[PKG_PATH_MAX];
    if (!compare_rel_paths(g->root_dir, resolved_path, dep_rel,
                           sizeof(dep_rel))) {
      pkg_err_set(err, err_sz, "dependency '%s' path too long", dep->name);
      return 0;
    }
    LangManifest dm;
    char derr[PKG_ERR_MAX];
    if (lang_manifest_load(resolved_path, &dm, derr, sizeof(derr)) != 0) {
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
    int ws_member = 0;
    for (size_t wi = 0; wi < ctx->n_ws_members; wi++) {
      if (strcmp(ctx->ws_members[wi].abs_path, resolved_path) == 0) {
        ws_member = 1;
        break;
      }
    }
    PkgNode *child = NULL;
    int ok = resolve_node(ctx, g, &dm, resolved_path, dep_rel, 0, ws_member,
                          LANG_PKG_DEP_PATH, NULL, NULL, NULL, NULL, NULL,
                          NULL, NULL, 0, opts, &child, err, err_sz);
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

int pkg_graph_resolve_ex(const char *dir, const PkgResolveOpts *opts_in,
                         PkgGraph *g, char *err, size_t err_sz) {
  PkgResolveOpts opts;
  memset(&opts, 0, sizeof(opts));
  opts.symlink_policy = LANG_PKG_SYMLINK_DEFAULT;
  if (opts_in != NULL) {
    opts = *opts_in;
  }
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
  char manifest_path[PKG_PATH_MAX];
  if (!pkg_path_join(manifest_path, sizeof(manifest_path), resolved,
                     "lang.toml") ||
      !pkg_file_exists(manifest_path)) {
    pkg_err_set(err, err_sz, "no lang.toml in '%s'", dir);
    return 0;
  }
  LangManifest dir_manifest;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (lang_manifest_load(resolved, &dir_manifest, rerr, sizeof(rerr)) != 0) {
    pkg_err_set(err, err_sz, "%s", rerr);
    return 0;
  }
  int is_workspace = dir_manifest.is_workspace;
  char ws_root[PATH_MAX];
  strcpy(ws_root, resolved);
  if (!is_workspace) {
    char found[PATH_MAX];
    char ferr[PKG_ERR_MAX];
    ferr[0] = '\0';
    int fr = find_enclosing_workspace(resolved, found, sizeof(found), ferr,
                                      sizeof(ferr));
    if (fr < 0) {
      lang_manifest_free(&dir_manifest);
      pkg_err_set(err, err_sz, "%s", ferr);
      return 0;
    }
    if (fr == 1) {
      is_workspace = 1;
      strcpy(ws_root, found);
    }
  }
  if (!is_workspace) {
    if (opts.symlink_policy == LANG_PKG_SYMLINK_DEFAULT) {
      opts.symlink_policy = dir_manifest.symlink_policy;
    }
    g->root_dir = dup_str(resolved);
    g->root_input = dup_str(dir);
    if (g->root_dir == NULL || g->root_input == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      lang_manifest_free(&dir_manifest);
      pkg_graph_free(g);
      return 0;
    }
    ResolveCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    PkgNode *root = NULL;
    int ok = resolve_node(&ctx, g, &dir_manifest, resolved, ".", 1, 0,
                          LANG_PKG_DEP_PATH, NULL, NULL, NULL, NULL, NULL,
                          NULL, NULL, 0, &opts, &root, err, err_sz);
    lang_manifest_free(&dir_manifest);
    if (!ok) {
      pkg_graph_free(g);
      return 0;
    }
    g->root = root;
    g->symlink_policy = opts.symlink_policy;
    return 1;
  }
  lang_manifest_free(&dir_manifest);
  LangManifest wm;
  char werr[PKG_ERR_MAX];
  werr[0] = '\0';
  if (lang_manifest_load(ws_root, &wm, werr, sizeof(werr)) != 0) {
    pkg_err_set(err, err_sz, "%s", werr);
    return 0;
  }
  if (!wm.is_workspace) {
    lang_manifest_free(&wm);
    pkg_err_set(err, err_sz, "no workspace manifest in '%s'", ws_root);
    return 0;
  }
  if (opts.symlink_policy == LANG_PKG_SYMLINK_DEFAULT) {
    opts.symlink_policy = wm.symlink_policy;
  }
  WsMember *members = NULL;
  size_t n_members = 0;
  char derr[PKG_ERR_MAX];
  derr[0] = '\0';
  if (!workspace_load_members(ws_root, &wm, &members, &n_members, derr,
                              sizeof(derr))) {
    pkg_err_set(err, err_sz, "%s", derr);
    lang_manifest_free(&wm);
    return 0;
  }
  lang_manifest_free(&wm);
  g->root_dir = dup_str(ws_root);
  g->root_input = dup_str(dir);
  g->is_workspace = 1;
  if (g->root_dir == NULL || g->root_input == NULL) {
    pkg_err_set(err, err_sz, "out of memory");
    ws_members_free(members, n_members);
    pkg_graph_free(g);
    return 0;
  }
  ResolveCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.is_workspace = 1;
  ctx.ws_members = members;
  ctx.n_ws_members = n_members;
  int ok = 1;
  for (size_t i = 0; i < n_members && ok; i++) {
    PkgNode *node = NULL;
    ok = resolve_node(&ctx, g, &members[i].manifest, members[i].abs_path,
                      members[i].rel_path, 0, 1, LANG_PKG_DEP_PATH, NULL, NULL,
                      NULL, NULL, NULL, NULL, NULL, 0, &opts, &node, err,
                      err_sz);
    if (ok && strcmp(members[i].rel_path, ".") == 0) {
      g->root = node;
    }
  }
  ws_members_free(members, n_members);
  if (!ok) {
    pkg_graph_free(g);
    return 0;
  }
  g->symlink_policy = opts.symlink_policy;
  return 1;
}

int pkg_graph_resolve(const char *dir, PkgGraph *g, char *err,
                      size_t err_sz) {
  PkgResolveOpts opts;
  memset(&opts, 0, sizeof(opts));
  return pkg_graph_resolve_ex(dir, &opts, g, err, err_sz);
}

void lang_pkg_workspace_info_free(char *root, LangPkgMember *members,
                                  size_t n_members) {
  free(root);
  if (members != NULL) {
    for (size_t i = 0; i < n_members; i++) {
      free(members[i].name);
      free(members[i].rel_path);
      free(members[i].abs_path);
    }
    free(members);
  }
}

int lang_pkg_workspace_info(const char *dir, char **out_root,
                            int *out_is_workspace_root,
                            LangPkgMember **out_members, size_t *out_n_members,
                            char *err, size_t err_sz) {
  if (out_root != NULL) {
    *out_root = NULL;
  }
  if (out_is_workspace_root != NULL) {
    *out_is_workspace_root = 0;
  }
  if (out_members != NULL) {
    *out_members = NULL;
  }
  if (out_n_members != NULL) {
    *out_n_members = 0;
  }
  if (dir == NULL || dir[0] == '\0') {
    pkg_err_set(err, err_sz, "missing package directory");
    return 0;
  }
  char resolved[PATH_MAX];
  if (realpath(dir, resolved) == NULL || !pkg_dir_exists(resolved)) {
    pkg_err_set(err, err_sz, "package directory '%s' does not exist", dir);
    return 0;
  }
  char manifest_path[PKG_PATH_MAX];
  if (!pkg_path_join(manifest_path, sizeof(manifest_path), resolved,
                     "lang.toml") ||
      !pkg_file_exists(manifest_path)) {
    pkg_err_set(err, err_sz, "no lang.toml in '%s'", dir);
    return 0;
  }
  LangManifest dir_m;
  char derr[PKG_ERR_MAX];
  derr[0] = '\0';
  if (lang_manifest_load(resolved, &dir_m, derr, sizeof(derr)) != 0) {
    pkg_err_set(err, err_sz, "%s", derr);
    return 0;
  }
  int is_ws_root = dir_m.is_workspace;
  lang_manifest_free(&dir_m);
  char ws_root[PATH_MAX];
  if (is_ws_root) {
    strcpy(ws_root, resolved);
  } else {
    char ferr[PKG_ERR_MAX];
    ferr[0] = '\0';
    int fr = find_enclosing_workspace(resolved, ws_root, sizeof(ws_root),
                                      ferr, sizeof(ferr));
    if (fr < 0) {
      pkg_err_set(err, err_sz, "%s", ferr);
      return 0;
    }
    if (fr == 0) {
      char *root_dup = dup_str(resolved);
      if (root_dup == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        return 0;
      }
      if (out_root != NULL) {
        *out_root = root_dup;
      } else {
        free(root_dup);
      }
      return 1;
    }
  }
  LangManifest wm;
  char werr[PKG_ERR_MAX];
  werr[0] = '\0';
  if (lang_manifest_load(ws_root, &wm, werr, sizeof(werr)) != 0) {
    pkg_err_set(err, err_sz, "%s", werr);
    return 0;
  }
  WsMember *wm_list = NULL;
  size_t wm_n = 0;
  char merr[PKG_ERR_MAX];
  merr[0] = '\0';
  if (!workspace_load_members(ws_root, &wm, &wm_list, &wm_n, merr,
                              sizeof(merr))) {
    pkg_err_set(err, err_sz, "%s", merr);
    lang_manifest_free(&wm);
    return 0;
  }
  lang_manifest_free(&wm);
  LangPkgMember *out = NULL;
  if (wm_n > 0) {
    out = (LangPkgMember *)calloc(wm_n, sizeof(LangPkgMember));
    if (out == NULL) {
      ws_members_free(wm_list, wm_n);
      pkg_err_set(err, err_sz, "out of memory");
      return 0;
    }
    for (size_t i = 0; i < wm_n; i++) {
      out[i].name = dup_str(wm_list[i].manifest.name);
      out[i].rel_path = dup_str(wm_list[i].rel_path);
      out[i].abs_path = dup_str(wm_list[i].abs_path);
      if (out[i].name == NULL || out[i].rel_path == NULL ||
          out[i].abs_path == NULL) {
        ws_members_free(wm_list, wm_n);
        lang_pkg_workspace_info_free(NULL, out, wm_n);
        pkg_err_set(err, err_sz, "out of memory");
        return 0;
      }
    }
  }
  ws_members_free(wm_list, wm_n);
  char *root_dup = dup_str(ws_root);
  if (root_dup == NULL) {
    lang_pkg_workspace_info_free(NULL, out, wm_n);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  if (out_root != NULL) {
    *out_root = root_dup;
  } else {
    free(root_dup);
  }
  if (out_is_workspace_root != NULL) {
    *out_is_workspace_root = is_ws_root;
  }
  if (out_members != NULL && out_n_members != NULL) {
    *out_members = out;
    *out_n_members = wm_n;
  } else {
    lang_pkg_workspace_info_free(NULL, out, wm_n);
    if (out_members != NULL) {
      *out_members = NULL;
    }
    if (out_n_members != NULL) {
      *out_n_members = 0;
    }
  }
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

static int lock_parse_quoted(const char *v, char *out, size_t out_sz) {
  if (*v != '"') {
    return 0;
  }
  v++;
  size_t n = 0;
  while (*v != '\0' && *v != '\n' && *v != '\r') {
    char c = *v++;
    if (c == '"') {
      if (*v != '\0' && *v != '\n' && *v != '\r' && *v != ' ' &&
          *v != '\t') {
        return 0;
      }
      if (n >= out_sz) {
        return 0;
      }
      out[n] = '\0';
      return 1;
    }
    if (c == '\\') {
      char e = *v++;
      switch (e) {
      case '"': c = '"'; break;
      case '\\': c = '\\'; break;
      case 'n': c = '\n'; break;
      case 't': c = '\t'; break;
      case 'r': c = '\r'; break;
      default: return 0;
      }
    }
    if (n + 1 >= out_sz) {
      return 0;
    }
    out[n++] = c;
  }
  return 0;
}

static void lock_trim(char **start, size_t *len) {
  char *s = *start;
  size_t l = *len;
  while (l > 0 && (s[0] == ' ' || s[0] == '\t')) {
    s++;
    l--;
  }
  while (l > 0 && (s[l - 1] == ' ' || s[l - 1] == '\t')) {
    l--;
  }
  *start = s;
  *len = l;
}

int pkg_lock_lookup_git(const char *root_dir, const char *name,
                        const char *git_url, const char *ref_kind,
                        const char *ref, const char *subpath,
                        char *commit_out, char *tree_out, char *err,
                        size_t err_sz) {
  (void)err;
  (void)err_sz;
  if (commit_out != NULL) {
    commit_out[0] = '\0';
  }
  if (tree_out != NULL) {
    tree_out[0] = '\0';
  }
  char lockpath[PKG_PATH_MAX];
  if (!pkg_path_join(lockpath, sizeof(lockpath), root_dir, "lang.lock")) {
    return 0;
  }
  char *content = NULL;
  size_t len = 0;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (!pkg_read_file(lockpath, PKG_MAX_LOCK_BYTES, &content, &len, rerr,
                     sizeof(rerr))) {
    return 0;
  }
  char want_ref[300];
  pkg_git_norm_ref(ref_kind, ref, want_ref, sizeof(want_ref));
  int lock_version_ok = 0;
  char cur_name[128] = "";
  char c_source[32] = "";
  char c_git[PKG_PATH_MAX] = "";
  char c_ref[300] = "";
  char c_commit[128] = "";
  char c_tree[128] = "";
  char c_subpath[PKG_PATH_MAX] = "";
  int found = 0;
  const char *want_subpath = subpath != NULL ? subpath : "";
  char *p = content;
  while (*p != '\0') {
    char *nl = strchr(p, '\n');
    size_t ll = nl != NULL ? (size_t)(nl - p) : strlen(p);
    char *line = (char *)malloc(ll + 1);
    if (line == NULL) {
      break;
    }
    memcpy(line, p, ll);
    line[ll] = '\0';
    p = nl != NULL ? nl + 1 : p + ll;
    if (ll > 0 && line[ll - 1] == '\r') {
      line[ll - 1] = '\0';
    }
    char *s = line;
    size_t sl = strlen(s);
    lock_trim(&s, &sl);
    if (sl == 0 || s[0] == '#') {
      free(line);
      continue;
    }
    if (s[0] == '[') {
      /* finalize previous section */
      if (cur_name[0] != '\0' && strcmp(cur_name, name) == 0 &&
          strcmp(c_source, "git") == 0 && strcmp(c_git, git_url) == 0 &&
          strcmp(c_ref, want_ref) == 0 &&
          strcmp(c_subpath, want_subpath) == 0 && strlen(c_commit) == 40) {
        int okhex = 1;
        for (int i = 0; i < 40; i++) {
          char ch = c_commit[i];
          if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
            okhex = 0;
            break;
          }
        }
        if (okhex) {
          if (commit_out != NULL) {
            strcpy(commit_out, c_commit);
          }
          if (tree_out != NULL && strlen(c_tree) == 64) {
            strcpy(tree_out, c_tree);
          }
          found = 1;
        }
      }
      cur_name[0] = '\0';
      c_source[0] = '\0';
      c_git[0] = '\0';
      c_ref[0] = '\0';
      c_commit[0] = '\0';
      c_tree[0] = '\0';
      c_subpath[0] = '\0';
      if (sl > 11 && strncmp(s, "[package.", 9) == 0 && s[sl - 1] == ']') {
        size_t nl_name = sl - 10;
        if (nl_name < sizeof(cur_name)) {
          memcpy(cur_name, s + 9, nl_name);
          cur_name[nl_name] = '\0';
        }
      }
      free(line);
      if (found) {
        break;
      }
      continue;
    }
    char *eq = strchr(s, '=');
    if (eq == NULL) {
      free(line);
      continue;
    }
    *eq = '\0';
    char *k = s;
    size_t kl = strlen(k);
    while (kl > 0 && (k[kl - 1] == ' ' || k[kl - 1] == '\t')) {
      k[--kl] = '\0';
    }
    char *v = eq + 1;
    while (*v == ' ' || *v == '\t') {
      v++;
    }
    if (strcmp(k, "lock_version") == 0) {
      lock_version_ok = strcmp(v, "1") == 0;
    } else if (cur_name[0] != '\0') {
      char val[PKG_PATH_MAX];
      if (strcmp(k, "source") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_source)) {
          strcpy(c_source, val);
        }
      } else if (strcmp(k, "git") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_git)) {
          strcpy(c_git, val);
        }
      } else if (strcmp(k, "ref") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_ref)) {
          strcpy(c_ref, val);
        }
      } else if (strcmp(k, "commit") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_commit)) {
          strcpy(c_commit, val);
        }
      } else if (strcmp(k, "subpath") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_subpath)) {
          strcpy(c_subpath, val);
        }
      } else if (strcmp(k, "tree_sha256") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_tree)) {
          strcpy(c_tree, val);
        }
      }
    }
    free(line);
  }
  if (!found && cur_name[0] != '\0' && strcmp(cur_name, name) == 0 &&
      strcmp(c_source, "git") == 0 && strcmp(c_git, git_url) == 0 &&
      strcmp(c_ref, want_ref) == 0 &&
      strcmp(c_subpath, want_subpath) == 0 && strlen(c_commit) == 40) {
    int okhex = 1;
    for (int i = 0; i < 40; i++) {
      char ch = c_commit[i];
      if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
        okhex = 0;
        break;
      }
    }
    if (okhex) {
      if (commit_out != NULL) {
        strcpy(commit_out, c_commit);
      }
      if (tree_out != NULL && strlen(c_tree) == 64) {
        strcpy(tree_out, c_tree);
      }
      found = 1;
    }
  }
  free(content);
  if (!lock_version_ok) {
    return 0;
  }
  return found;
}

int pkg_lock_lookup_registry(const char *root_dir, const char *name,
                             const char *registry, char *version_out,
                             size_t version_sz, char *tree_out, char *err,
                             size_t err_sz) {
  (void)err;
  (void)err_sz;
  if (version_out != NULL && version_sz > 0) {
    version_out[0] = '\0';
  }
  if (tree_out != NULL) {
    tree_out[0] = '\0';
  }
  char lockpath[PKG_PATH_MAX];
  if (!pkg_path_join(lockpath, sizeof(lockpath), root_dir, "lang.lock")) {
    return 0;
  }
  char *content = NULL;
  size_t len = 0;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (!pkg_read_file(lockpath, PKG_MAX_LOCK_BYTES, &content, &len, rerr,
                     sizeof(rerr))) {
    return 0;
  }
  int lock_version_ok = 0;
  char cur_name[128] = "";
  char c_source[32] = "";
  char c_version[128] = "";
  char c_registry[128] = "";
  char c_tree[128] = "";
  int found = 0;
  char *p = content;
  while (*p != '\0') {
    char *nl = strchr(p, '\n');
    size_t ll = nl != NULL ? (size_t)(nl - p) : strlen(p);
    char *line = (char *)malloc(ll + 1);
    if (line == NULL) {
      break;
    }
    memcpy(line, p, ll);
    line[ll] = '\0';
    p = nl != NULL ? nl + 1 : p + ll;
    if (ll > 0 && line[ll - 1] == '\r') {
      line[ll - 1] = '\0';
    }
    char *s = line;
    size_t sl = strlen(s);
    lock_trim(&s, &sl);
    if (sl == 0 || s[0] == '#') {
      free(line);
      continue;
    }
    if (s[0] == '[') {
      if (cur_name[0] != '\0' && strcmp(cur_name, name) == 0 &&
          strcmp(c_source, "registry") == 0 &&
          strcmp(c_registry, registry) == 0 && c_version[0] != '\0' &&
          pkg_semver_valid(c_version) && strlen(c_tree) == 64) {
        if (version_out != NULL && strlen(c_version) < version_sz) {
          strcpy(version_out, c_version);
        }
        if (tree_out != NULL) {
          strcpy(tree_out, c_tree);
        }
        found = 1;
      }
      cur_name[0] = '\0';
      c_source[0] = '\0';
      c_version[0] = '\0';
      c_registry[0] = '\0';
      c_tree[0] = '\0';
      if (sl > 11 && strncmp(s, "[package.", 9) == 0 && s[sl - 1] == ']') {
        size_t nl_name = sl - 10;
        if (nl_name < sizeof(cur_name)) {
          memcpy(cur_name, s + 9, nl_name);
          cur_name[nl_name] = '\0';
        }
      }
      free(line);
      if (found) {
        break;
      }
      continue;
    }
    char *eq = strchr(s, '=');
    if (eq == NULL) {
      free(line);
      continue;
    }
    *eq = '\0';
    char *k = s;
    size_t kl = strlen(k);
    while (kl > 0 && (k[kl - 1] == ' ' || k[kl - 1] == '\t')) {
      k[--kl] = '\0';
    }
    char *v = eq + 1;
    while (*v == ' ' || *v == '\t') {
      v++;
    }
    if (strcmp(k, "lock_version") == 0) {
      lock_version_ok = strcmp(v, "1") == 0;
    } else if (cur_name[0] != '\0') {
      char val[PKG_PATH_MAX];
      if (strcmp(k, "source") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_source)) {
          strcpy(c_source, val);
        }
      } else if (strcmp(k, "version") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_version)) {
          strcpy(c_version, val);
        }
      } else if (strcmp(k, "registry") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_registry)) {
          strcpy(c_registry, val);
        }
      } else if (strcmp(k, "tree_sha256") == 0) {
        if (lock_parse_quoted(v, val, sizeof(val)) &&
            strlen(val) < sizeof(c_tree)) {
          strcpy(c_tree, val);
        }
      }
    }
    free(line);
  }
  if (!found && cur_name[0] != '\0' && strcmp(cur_name, name) == 0 &&
      strcmp(c_source, "registry") == 0 &&
      strcmp(c_registry, registry) == 0 && c_version[0] != '\0' &&
      pkg_semver_valid(c_version) && strlen(c_tree) == 64) {
    if (version_out != NULL && strlen(c_version) < version_sz) {
      strcpy(version_out, c_version);
    }
    if (tree_out != NULL) {
      strcpy(tree_out, c_tree);
    }
    found = 1;
  }
  free(content);
  if (!lock_version_ok) {
    return 0;
  }
  return found;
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
    if (node->source_kind == LANG_PKG_DEP_GIT) {
      char ref_norm[300];
      pkg_git_norm_ref(node->git_ref_kind, node->git_ref, ref_norm,
                       sizeof(ref_norm));
      sb_append(&sb, "\nsource = \"git\"\ngit = ", 22);
      sb_append_quoted(&sb, node->git_url);
      sb_append(&sb, "\nref = ", 7);
      sb_append_quoted(&sb, ref_norm);
      sb_append(&sb, "\ncommit = ", 10);
      sb_append_quoted(&sb, node->git_commit);
      if (node->git_subpath != NULL) {
        sb_append(&sb, "\nsubpath = ", 11);
        sb_append_quoted(&sb, node->git_subpath);
      }
    } else if (node->source_kind == LANG_PKG_DEP_REGISTRY) {
      sb_append(&sb, "\nsource = \"registry\"\nregistry = ",
                strlen("\nsource = \"registry\"\nregistry = "));
      sb_append_quoted(&sb,
                       node->registry_name != NULL ? node->registry_name
                                                   : "default");
    } else {
      sb_append(&sb, "\nsource = \"path\"\npath = ", 24);
      sb_append_quoted(&sb, node->rel_path);
    }
    if (node->workspace_member) {
      sb_append(&sb, "\nworkspace_member = true", 24);
    }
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
