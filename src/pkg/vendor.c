#include "pkg/pkg_internal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
  char *buf;
  size_t len;
  size_t cap;
  int oom;
} VBuf;

static void vb_append(VBuf *b, const char *s, size_t n) {
  if (b->oom) {
    return;
  }
  if (b->len + n + 1 > b->cap) {
    size_t ncap = b->cap == 0 ? 1024 : b->cap;
    while (ncap < b->len + n + 1) {
      ncap *= 2;
    }
    char *nb = (char *)realloc(b->buf, ncap);
    if (nb == NULL) {
      b->oom = 1;
      return;
    }
    b->buf = nb;
    b->cap = ncap;
  }
  memcpy(b->buf + b->len, s, n);
  b->len += n;
  b->buf[b->len] = '\0';
}

static void vb_appendf(VBuf *b, const char *fmt, ...) {
  if (b->oom) {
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
    b->oom = 1;
    return;
  }
  char *tmp = (char *)malloc((size_t)n + 1);
  if (tmp == NULL) {
    va_end(ap2);
    b->oom = 1;
    return;
  }
  (void)vsnprintf(tmp, (size_t)n + 1, fmt, ap2);
  va_end(ap2);
  vb_append(b, tmp, (size_t)n);
  free(tmp);
}

static void vb_quoted(VBuf *b, const char *s) {
  vb_append(b, "\"", 1);
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    unsigned char c = *p;
    if (c == '"' || c == '\\') {
      char e[2] = {'\\', (char)c};
      vb_append(b, e, 2);
    } else if (c == '\n') {
      vb_append(b, "\\n", 2);
    } else if (c == '\t') {
      vb_append(b, "\\t", 2);
    } else if (c == '\r') {
      vb_append(b, "\\r", 2);
    } else if (c < 0x20u) {
      vb_appendf(b, "\\u%04x", (unsigned)c);
    } else {
      char ch = (char)c;
      vb_append(b, &ch, 1);
    }
  }
  vb_append(b, "\"", 1);
}

static int cmp_node_ptr_v(const void *a, const void *b) {
  const PkgNode *const *na = (const PkgNode *const *)a;
  const PkgNode *const *nb = (const PkgNode *const *)b;
  return strcmp((*na)->name, (*nb)->name);
}

static PkgNode **sorted_external_v(const PkgGraph *g, size_t *out_n) {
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
    qsort(arr, n, sizeof(PkgNode *), cmp_node_ptr_v);
  }
  *out_n = n;
  return arr;
}

static int build_vendor_text(const PkgGraph *g, PkgNode *const *deps, size_t n,
                             char **out, size_t *out_len, char *err,
                             size_t err_sz) {
  VBuf b;
  memset(&b, 0, sizeof(b));
  vb_appendf(&b, "# lang-vendor.toml - generated deterministically by "
                 "`lang pkg vendor`; do not edit\n"
                 "vendor_version = 1\n"
                 "schema_version = 1\n");
  for (size_t i = 0; i < n; i++) {
    PkgNode *node = deps[i];
    vb_appendf(&b, "\n[package.%s]\nversion = ", node->name);
    vb_quoted(&b, node->version);
    if (node->source_kind == LANG_PKG_DEP_GIT) {
      char ref_norm[300];
      pkg_git_norm_ref(node->git_ref_kind, node->git_ref, ref_norm,
                       sizeof(ref_norm));
      vb_append(&b, "\nsource = \"git\"\ngit = ", 22);
      vb_quoted(&b, node->git_url);
      vb_append(&b, "\nref = ", 7);
      vb_quoted(&b, ref_norm);
      vb_append(&b, "\ncommit = ", 10);
      vb_quoted(&b, node->git_commit);
      if (node->git_subpath != NULL) {
        vb_append(&b, "\nsubpath = ", 11);
        vb_quoted(&b, node->git_subpath);
      }
    } else if (node->source_kind == LANG_PKG_DEP_REGISTRY) {
      vb_append(&b, "\nsource = \"registry\"\nregistry = ", 32);
      vb_quoted(&b, node->registry_name != NULL ? node->registry_name
                                                : "default");
    } else {
      vb_append(&b, "\nsource = \"path\"\npath = ", 24);
      vb_quoted(&b, node->rel_path);
    }
    vb_append(&b, "\nvendor_path = ", 15);
    char vp[PKG_PATH_MAX];
    (void)snprintf(vp, sizeof(vp), "vendor/%s", node->name);
    vb_quoted(&b, vp);
    vb_append(&b, "\ntree_sha256 = ", 15);
    vb_quoted(&b, node->tree_sha);
    vb_append(&b, "\ndependencies = [", 17);
    for (size_t j = 0; j < node->n_deps; j++) {
      if (j > 0) {
        vb_append(&b, ", ", 2);
      }
      vb_append(&b, "\"", 1);
      vb_append(&b, node->dep_names[j], strlen(node->dep_names[j]));
      vb_append(&b, "\"", 1);
    }
    vb_append(&b, "]\n", 2);
  }
  (void)g;
  if (b.oom || b.buf == NULL) {
    free(b.buf);
    pkg_err_set(err, err_sz, "out of memory");
    return 0;
  }
  *out = b.buf;
  if (out_len != NULL) {
    *out_len = b.len;
  }
  return 1;
}

int lang_pkg_vendor_opts(const char *dir, const char *out_dir,
                         const LangPkgOptions *options) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  if (dir == NULL || out_dir == NULL) {
    fprintf(stderr, "lang: error: pkg vendor requires <dir> and --out DIR\n");
    return LANG_PKG_FAIL;
  }
  PkgResolveOpts ropts;
  memset(&ropts, 0, sizeof(ropts));
  ropts.symlink_policy =
      options != NULL ? options->symlink_policy : LANG_PKG_SYMLINK_DEFAULT;
  PkgGraph g;
  if (!pkg_graph_resolve_ex(dir, &ropts, &g, err, sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  size_t n = 0;
  PkgNode **deps = sorted_external_v(&g, &n);
  if (n > 0 && deps == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  if (!pkg_mkdir_p(out_dir)) {
    fprintf(stderr, "lang: error: cannot create output directory '%s'\n",
            out_dir);
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  char vendor_root[PKG_PATH_MAX];
  if (!pkg_path_join(vendor_root, sizeof(vendor_root), out_dir, "vendor")) {
    fprintf(stderr, "lang: error: output path too long\n");
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  if (!pkg_rm_rf(vendor_root) || !pkg_mkdir_p(vendor_root)) {
    fprintf(stderr, "lang: error: cannot prepare vendor directory '%s'\n",
            vendor_root);
    free(deps);
    pkg_graph_free(&g);
    return LANG_PKG_FAIL;
  }
  int rc = LANG_PKG_OK;
  for (size_t i = 0; i < n; i++) {
    PkgNode *node = deps[i];
    char dst[PKG_PATH_MAX];
    if (!pkg_path_join(dst, sizeof(dst), vendor_root, node->name)) {
      fprintf(stderr, "lang: error: vendor path too long\n");
      rc = LANG_PKG_FAIL;
      break;
    }
    if (!pkg_copy_tree_policy(node->abs_path, dst, g.symlink_policy, err,
                              sizeof(err))) {
      fprintf(stderr, "lang: error: cannot vendor '%s': %s\n", node->name,
              err);
      rc = LANG_PKG_FAIL;
      break;
    }
    PkgTree tree;
    if (!pkg_tree_hash(dst, &tree, err, sizeof(err))) {
      fprintf(stderr, "lang: error: cannot hash vendored '%s': %s\n",
              node->name, err);
      rc = LANG_PKG_FAIL;
      break;
    }
    if (strcmp(tree.tree_sha, node->tree_sha) != 0) {
      fprintf(stderr,
              "lang: error: vendor integrity error: package '%s' hash "
              "mismatch after copy\n",
              node->name);
      pkg_tree_free(&tree);
      rc = LANG_PKG_FAIL;
      break;
    }
    pkg_tree_free(&tree);
  }
  if (rc == LANG_PKG_OK) {
    char *text = NULL;
    size_t tlen = 0;
    if (!build_vendor_text(&g, deps, n, &text, &tlen, err,
                           sizeof(err))) {
      fprintf(stderr, "lang: error: %s\n", err);
      rc = LANG_PKG_FAIL;
    } else {
      char manifest[PKG_PATH_MAX];
      if (!pkg_path_join(manifest, sizeof(manifest), vendor_root,
                         "lang-vendor.toml") ||
          !pkg_write_file_atomic(manifest, text, tlen, err, sizeof(err))) {
        fprintf(stderr, "lang: error: cannot write vendor manifest: %s\n",
                err[0] != '\0' ? err : "path too long");
        rc = LANG_PKG_FAIL;
      }
      free(text);
    }
  }
  free(deps);
  pkg_graph_free(&g);
  if (rc == LANG_PKG_OK) {
    printf("pkg vendor: wrote %zu package%s to %s\n", n, n == 1 ? "" : "s",
           vendor_root);
  }
  return rc;
}

int lang_pkg_vendor(const char *dir, const char *out_dir) {
  return lang_pkg_vendor_opts(dir, out_dir, NULL);
}

/* ---- verification ----------------------------------------------------- */

typedef struct {
  char *name;
  char *vendor_path;
  char tree_sha[65];
  int have_sha;
} VendorEntry;

static void vendor_entries_free(VendorEntry *e, size_t n) {
  for (size_t i = 0; i < n; i++) {
    free(e[i].name);
    free(e[i].vendor_path);
  }
  free(e);
}

static int v_ident_valid(const char *s) {
  if (s == NULL || s[0] == '\0' || !(s[0] >= 'a' && s[0] <= 'z')) {
    return 0;
  }
  for (size_t i = 1; s[i] != '\0'; i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
          c == '-')) {
      return 0;
    }
  }
  return 1;
}

/* Parse a simple quoted TOML string starting at s[*pos] == '"'. */
static int v_parse_str(const char *s, size_t *pos, char *out, size_t out_sz,
                       char *err, size_t err_sz, int line) {
  size_t p = *pos;
  if (s[p] != '"') {
    pkg_err_set(err, err_sz, "lang-vendor.toml:%d: expected string", line);
    return 0;
  }
  p++;
  size_t len = 0;
  for (;;) {
    char c = s[p];
    if (c == '\0' || c == '\n') {
      pkg_err_set(err, err_sz, "lang-vendor.toml:%d: unterminated string",
                  line);
      return 0;
    }
    p++;
    if (c == '"') {
      break;
    }
    if (c == '\\') {
      char e = s[p];
      p++;
      switch (e) {
      case '"': c = '"'; break;
      case '\\': c = '\\'; break;
      case 'n': c = '\n'; break;
      case 't': c = '\t'; break;
      case 'r': c = '\r'; break;
      default:
        pkg_err_set(err, err_sz, "lang-vendor.toml:%d: bad escape", line);
        return 0;
      }
    }
    if (len + 1 >= out_sz) {
      pkg_err_set(err, err_sz, "lang-vendor.toml:%d: string too long", line);
      return 0;
    }
    out[len++] = c;
  }
  out[len] = '\0';
  *pos = p;
  return 1;
}

int lang_pkg_vendor_verify_err(const char *out_dir, char *err, size_t err_sz) {
  if (err != NULL && err_sz > 0) {
    err[0] = '\0';
  }
  if (out_dir == NULL) {
    pkg_err_set(err, err_sz, "missing output directory");
    return 0;
  }
  char manifest[PKG_PATH_MAX];
  if (!pkg_path_join(manifest, sizeof(manifest), out_dir,
                     "vendor/lang-vendor.toml")) {
    pkg_err_set(err, err_sz, "path too long");
    return 0;
  }
  char *content = NULL;
  size_t len = 0;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (!pkg_read_file(manifest, PKG_MAX_LOCK_BYTES, &content, &len, rerr,
                     sizeof(rerr))) {
    pkg_err_set(err, err_sz, "cannot read %s: %s", manifest,
                rerr[0] != '\0' ? rerr : "read failed");
    return 0;
  }
  VendorEntry *entries = NULL;
  size_t n = 0;
  int have_vendor_version = 0;
  int have_schema_version = 0;
  int cur = -1;
  int line = 0;
  int ok = 0;
  char *p = content;
  while (*p != '\0') {
    line++;
    char *nl = strchr(p, '\n');
    size_t ll = nl != NULL ? (size_t)(nl - p) : strlen(p);
    char *raw = (char *)malloc(ll + 1);
    if (raw == NULL) {
      pkg_err_set(err, err_sz, "out of memory");
      goto done;
    }
    memcpy(raw, p, ll);
    raw[ll] = '\0';
    p = nl != NULL ? nl + 1 : p + ll;
    if (ll > 0 && raw[ll - 1] == '\r') {
      raw[ll - 1] = '\0';
    }
    /* trim */
    char *start = raw;
    while (*start == ' ' || *start == '\t') {
      start++;
    }
    size_t sl = strlen(start);
    while (sl > 0 && (start[sl - 1] == ' ' || start[sl - 1] == '\t')) {
      start[--sl] = '\0';
    }
    if (sl == 0 || start[0] == '#') {
      free(raw);
      continue;
    }
    if (start[0] == '[') {
      if (sl < 11 || start[sl - 1] != ']' ||
          strncmp(start, "[package.", 9) != 0) {
        pkg_err_set(err, err_sz,
                    "lang-vendor.toml:%d: malformed table header", line);
        free(raw);
        goto done;
      }
      char *name = (char *)malloc(sl + 1);
      if (name == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(raw);
        goto done;
      }
      size_t nlen = sl - 1 - 9;
      memcpy(name, start + 9, nlen);
      name[nlen] = '\0';
      if (!v_ident_valid(name)) {
        pkg_err_set(err, err_sz,
                    "lang-vendor.toml:%d: invalid package name '%s'", line,
                    name);
        free(name);
        free(raw);
        goto done;
      }
      for (size_t i = 0; i < n; i++) {
        if (strcmp(entries[i].name, name) == 0) {
          pkg_err_set(err, err_sz,
                      "lang-vendor.toml:%d: duplicate package '%s'", line,
                      name);
          free(name);
          free(raw);
          goto done;
        }
      }
      VendorEntry *ne =
          (VendorEntry *)realloc(entries, (n + 1) * sizeof(VendorEntry));
      if (ne == NULL) {
        pkg_err_set(err, err_sz, "out of memory");
        free(name);
        free(raw);
        goto done;
      }
      entries = ne;
      memset(&entries[n], 0, sizeof(VendorEntry));
      entries[n].name = name;
      cur = (int)n;
      n++;
      free(raw);
      continue;
    }
    /* key = value */
    char *eq = strchr(start, '=');
    if (eq == NULL) {
      pkg_err_set(err, err_sz, "lang-vendor.toml:%d: expected key = value",
                  line);
      free(raw);
      goto done;
    }
    *eq = '\0';
    char *key = start;
    size_t kl = strlen(key);
    while (kl > 0 && (key[kl - 1] == ' ' || key[kl - 1] == '\t')) {
      key[--kl] = '\0';
    }
    char *val = eq + 1;
    while (*val == ' ' || *val == '\t') {
      val++;
    }
    size_t val_off = (size_t)(val - raw);
    if (strcmp(key, "vendor_version") == 0) {
      if (strcmp(val, "1") != 0) {
        pkg_err_set(err, err_sz,
                    "unsupported vendor manifest version '%s' "
                    "(supported: 1)",
                    val);
        free(raw);
        goto done;
      }
      have_vendor_version = 1;
    } else if (strcmp(key, "schema_version") == 0) {
      if (strcmp(val, "1") != 0) {
        pkg_err_set(err, err_sz,
                    "unsupported vendor schema_version '%s' (supported: 1)",
                    val);
        free(raw);
        goto done;
      }
      have_schema_version = 1;
    } else if (cur >= 0) {
      if (strcmp(key, "tree_sha256") == 0) {
        size_t vp = val_off;
        if (!v_parse_str(raw, &vp, entries[cur].tree_sha,
                         sizeof(entries[cur].tree_sha), err, err_sz, line)) {
          free(raw);
          goto done;
        }
        entries[cur].have_sha = 1;
      } else if (strcmp(key, "vendor_path") == 0) {
        char buf[PKG_PATH_MAX];
        size_t vp = val_off;
        if (!v_parse_str(raw, &vp, buf, sizeof(buf), err, err_sz, line)) {
          free(raw);
          goto done;
        }
        free(entries[cur].vendor_path);
        entries[cur].vendor_path = strdup(buf);
        if (entries[cur].vendor_path == NULL) {
          pkg_err_set(err, err_sz, "out of memory");
          free(raw);
          goto done;
        }
      } else if (strcmp(key, "version") == 0 || strcmp(key, "path") == 0 ||
                 strcmp(key, "source") == 0 || strcmp(key, "git") == 0 ||
                 strcmp(key, "ref") == 0 || strcmp(key, "commit") == 0 ||
                 strcmp(key, "registry") == 0 ||
                 strcmp(key, "subpath") == 0 ||
                 strcmp(key, "dependencies") == 0) {
        /* accepted and not needed for verification */
      } else {
        pkg_err_set(err, err_sz, "lang-vendor.toml:%d: unknown key '%s'",
                    line, key);
        free(raw);
        goto done;
      }
    } else {
      pkg_err_set(err, err_sz,
                  "lang-vendor.toml:%d: key '%s' outside package section",
                  line, key);
      free(raw);
      goto done;
    }
    free(raw);
  }
  if (!have_vendor_version || !have_schema_version) {
    pkg_err_set(err, err_sz,
                "malformed lang-vendor.toml: missing vendor_version or "
                "schema_version");
    goto done;
  }
  for (size_t i = 0; i < n; i++) {
    VendorEntry *e = &entries[i];
    if (!e->have_sha || e->vendor_path == NULL) {
      pkg_err_set(err, err_sz,
                  "lang-vendor.toml: package '%s' missing hash or vendor_path",
                  e->name);
      goto done;
    }
    char expect_vp[PKG_PATH_MAX];
    (void)snprintf(expect_vp, sizeof(expect_vp), "vendor/%s", e->name);
    if (strcmp(e->vendor_path, expect_vp) != 0) {
      pkg_err_set(err, err_sz,
                  "lang-vendor.toml: package '%s' has unsafe vendor_path '%s'",
                  e->name, e->vendor_path);
      goto done;
    }
    char dirpath[PKG_PATH_MAX];
    if (!pkg_path_join(dirpath, sizeof(dirpath), out_dir, e->vendor_path)) {
      pkg_err_set(err, err_sz, "vendor path too long for '%s'", e->name);
      goto done;
    }
    PkgTree tree;
    if (!pkg_tree_hash(dirpath, &tree, err, err_sz)) {
      goto done;
    }
    if (strcmp(tree.tree_sha, e->tree_sha) != 0) {
      pkg_err_set(err, err_sz,
                  "vendor integrity error: package '%s' tree hash mismatch "
                  "(expected %s, got %s)",
                  e->name, e->tree_sha, tree.tree_sha);
      pkg_tree_free(&tree);
      goto done;
    }
    pkg_tree_free(&tree);
  }
  ok = 1;
done:
  vendor_entries_free(entries, n);
  free(content);
  return ok;
}

int lang_pkg_vendor_verify(const char *out_dir) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  if (!lang_pkg_vendor_verify_err(out_dir, err, sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  return LANG_PKG_OK;
}
