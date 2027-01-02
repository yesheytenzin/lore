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
} EBuf;

static void eb_reserve(EBuf *b, size_t need) {
  if (b->oom || b->len + need + 1 <= b->cap) {
    return;
  }
  size_t ncap = b->cap == 0 ? 512 : b->cap;
  while (ncap < b->len + need + 1) {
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

static void eb_append(EBuf *b, const char *s, size_t n) {
  eb_reserve(b, n);
  if (b->oom) {
    return;
  }
  memcpy(b->buf + b->len, s, n);
  b->len += n;
  b->buf[b->len] = '\0';
}

static void eb_appendf(EBuf *b, const char *fmt, ...) {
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
  eb_reserve(b, (size_t)n);
  if (!b->oom) {
    (void)vsnprintf(b->buf + b->len, b->cap - b->len, fmt, ap2);
    b->len += (size_t)n;
  }
  va_end(ap2);
}

static void eb_quoted(EBuf *b, const char *s) {
  eb_append(b, "\"", 1);
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    unsigned char c = *p;
    if (c == '"' || c == '\\') {
      char e[2] = {'\\', (char)c};
      eb_append(b, e, 2);
    } else if (c == '\n') {
      eb_append(b, "\\n", 2);
    } else if (c == '\t') {
      eb_append(b, "\\t", 2);
    } else if (c == '\r') {
      eb_append(b, "\\r", 2);
    } else if (c < 0x20u) {
      eb_appendf(b, "\\u%04x", (unsigned)c);
    } else {
      char ch = (char)c;
      eb_append(b, &ch, 1);
    }
  }
  eb_append(b, "\"", 1);
}

static int read_manifest_raw(const char *dir, char **out, size_t *out_len,
                             char *err, size_t err_sz) {
  char path[PKG_PATH_MAX];
  if (!pkg_path_join(path, sizeof(path), dir, "lang.toml")) {
    pkg_err_set(err, err_sz, "manifest path too long");
    return 0;
  }
  return pkg_read_file(path, PKG_MAX_MANIFEST_BYTES, out, out_len, err,
                       err_sz);
}

static int write_manifest_raw(const char *dir, const char *content,
                              size_t len, char *err, size_t err_sz) {
  char path[PKG_PATH_MAX];
  if (!pkg_path_join(path, sizeof(path), dir, "lang.toml")) {
    pkg_err_set(err, err_sz, "manifest path too long");
    return 0;
  }
  return pkg_write_file_atomic(path, content, len, err, err_sz);
}

typedef struct {
  size_t dep_start;
  size_t dep_end;
  int dep_found;
  int deps_header_found;
  size_t deps_insert;
} ManifestLoc;

static void line_trim(const char *s, size_t n, size_t *out_start,
                      size_t *out_len) {
  size_t a = 0;
  size_t b = n;
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) {
    a++;
  }
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) {
    b--;
  }
  *out_start = a;
  *out_len = b - a;
}

static int line_is_dep(const char *line, size_t len, const char *name) {
  size_t i = 0;
  while (i < len && (line[i] == ' ' || line[i] == '\t')) {
    i++;
  }
  size_t ks = i;
  while (i < len && line[i] != '=' && line[i] != ' ' && line[i] != '\t') {
    i++;
  }
  size_t ke = i;
  if (ks == ke) {
    return 0;
  }
  while (i < len && (line[i] == ' ' || line[i] == '\t')) {
    i++;
  }
  if (i >= len || line[i] != '=') {
    return 0;
  }
  return ke - ks == strlen(name) && memcmp(line + ks, name, ke - ks) == 0;
}

static void locate_manifest(const char *content, size_t len, const char *name,
                            ManifestLoc *loc) {
  memset(loc, 0, sizeof(*loc));
  loc->deps_insert = len;
  int section = 0; /* 0 root/package, 2 dependencies */
  size_t pos = 0;
  while (pos < len) {
    size_t nl = pos;
    while (nl < len && content[nl] != '\n') {
      nl++;
    }
    size_t next = (nl < len && content[nl] == '\n') ? nl + 1 : len;
    size_t sw = 0;
    size_t sl = 0;
    line_trim(content + pos, nl - pos, &sw, &sl);
    const char *s = content + pos + sw;
    if (sl > 0 && s[0] == '[') {
      if (sl >= 2 && s[sl - 1] == ']') {
        size_t ns = 1;
        size_t nl2 = sl - 2;
        while (ns < sl - 1 && (s[ns] == ' ' || s[ns] == '\t')) {
          ns++;
        }
        while (nl2 > ns && (s[nl2] == ' ' || s[nl2] == '\t')) {
          nl2--;
        }
        if (nl2 - ns + 1 == strlen("dependencies") &&
            memcmp(s + ns, "dependencies", strlen("dependencies")) == 0) {
          section = 2;
          loc->deps_header_found = 1;
          loc->deps_insert = next;
        } else {
          section = 0;
        }
      }
    } else if (section == 2) {
      if (!loc->dep_found && line_is_dep(s, sl, name)) {
        loc->dep_found = 1;
        loc->dep_start = pos;
        loc->dep_end = next;
      }
      loc->deps_insert = next;
    }
    pos = next;
  }
}

static int validate_git_subpath(const char *subpath,
                                char norm_subpath[PKG_PATH_MAX], char *err,
                                size_t err_sz) {
  norm_subpath[0] = '\0';
  if (subpath == NULL) {
    return 1;
  }
  if (!pkg_normalize_rel(subpath, norm_subpath, PKG_PATH_MAX, 1) ||
      strcmp(norm_subpath, ".") == 0) {
    pkg_err_set(err, err_sz,
                "invalid git subpath '%s' (must be relative and stay inside "
                "the repository)", subpath);
    return 0;
  }
  return 1;
}

static int validate_git_source(const char *git, const char *ref_kind,
                               const char *ref, const char *subpath,
                               char norm_subpath[PKG_PATH_MAX], char *err,
                               size_t err_sz) {
  if (git[0] == '\0' || strlen(git) > 2048) {
    pkg_err_set(err, err_sz, "invalid git URL");
    return 0;
  }
  for (const unsigned char *p = (const unsigned char *)git; *p != '\0'; p++) {
    if (*p < 0x20u || *p == 0x7fu) {
      pkg_err_set(err, err_sz, "invalid git URL");
      return 0;
    }
  }
  if (git[0] == '-') {
    pkg_err_set(err, err_sz, "invalid git URL (must not start with '-')");
    return 0;
  }
  if (ref_kind == NULL) {
    if (ref != NULL) {
      pkg_err_set(err, err_sz, "internal: ref kind missing");
      return 0;
    }
  } else {
    if (strcmp(ref_kind, "rev") != 0 && strcmp(ref_kind, "tag") != 0 &&
        strcmp(ref_kind, "branch") != 0) {
      pkg_err_set(err, err_sz, "invalid git ref kind '%s'", ref_kind);
      return 0;
    }
    if (ref == NULL || ref[0] == '\0' || strlen(ref) > 256) {
      pkg_err_set(err, err_sz, "invalid git %s value", ref_kind);
      return 0;
    }
    for (const unsigned char *p = (const unsigned char *)ref; *p != '\0';
         p++) {
      if (*p < 0x20u || *p == 0x7fu) {
        pkg_err_set(err, err_sz, "invalid git %s value", ref_kind);
        return 0;
      }
    }
  }
  return validate_git_subpath(subpath, norm_subpath, err, err_sz);
}

static int manifest_has_dep(const LangManifest *m, const char *name) {
  for (size_t i = 0; i < m->n_deps; i++) {
    if (strcmp(m->deps[i].name, name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int restore_manifest(const char *dir, const char *orig, size_t orig_len,
                            char *err, size_t err_sz) {
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  if (!write_manifest_raw(dir, orig, orig_len, rerr, sizeof(rerr))) {
    pkg_err_set(err, err_sz, "cannot restore lang.toml after failed lock "
                             "update: %s", rerr);
    return 0;
  }
  return 1;
}

int lang_pkg_add_spec(const char *dir, const char *name,
                      const LangPkgAddSpec *spec, int json,
                      const LangPkgOptions *options) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  if (dir == NULL || name == NULL || spec == NULL) {
    fprintf(stderr, "lang: error: pkg add requires <dir> <name>\n");
    return LANG_PKG_FAIL;
  }
  if (!pkg_dep_name_valid(name)) {
    fprintf(stderr,
            "lang: error: invalid dependency name '%s' "
            "(expected [a-z][a-z0-9_-]*)\n",
            name);
    return LANG_PKG_FAIL;
  }
  if (spec->path != NULL && spec->git != NULL) {
    fprintf(stderr, "lang: error: exactly one of --path or --git is "
                    "required\n");
    return LANG_PKG_FAIL;
  }
  if (spec->version != NULL && (spec->path != NULL || spec->git != NULL)) {
    fprintf(stderr, "lang: error: --version cannot be combined with --path "
                    "or --git\n");
    return LANG_PKG_FAIL;
  }
  if (spec->path == NULL && spec->git == NULL && spec->version == NULL) {
    fprintf(stderr, "lang: error: exactly one of --path or --git is "
                    "required\n");
    return LANG_PKG_FAIL;
  }
  char norm_path[PKG_PATH_MAX];
  char norm_subpath[PKG_PATH_MAX];
  norm_path[0] = '\0';
  norm_subpath[0] = '\0';
  const char *registry =
      spec->registry != NULL ? spec->registry : "default";
  if (spec->path != NULL) {
    if (spec->ref_kind != NULL || spec->ref != NULL ||
        spec->subpath != NULL) {
      fprintf(stderr,
              "lang: error: --rev/--tag/--branch/--subpath require --git\n");
      return LANG_PKG_FAIL;
    }
    if (spec->registry != NULL) {
      fprintf(stderr,
              "lang: error: --registry requires a version requirement\n");
      return LANG_PKG_FAIL;
    }
    if (!pkg_normalize_rel(spec->path, norm_path, sizeof(norm_path), 0) ||
        strcmp(norm_path, ".") == 0) {
      fprintf(stderr,
              "lang: error: invalid dependency path '%s' (must be relative "
              "and not '.')\n", spec->path);
      return LANG_PKG_FAIL;
    }
  } else if (spec->git != NULL) {
    if (spec->registry != NULL) {
      fprintf(stderr,
              "lang: error: --registry requires a version requirement\n");
      return LANG_PKG_FAIL;
    }
    if (!validate_git_source(spec->git, spec->ref_kind, spec->ref,
                             spec->subpath, norm_subpath, err, sizeof(err))) {
      fprintf(stderr, "lang: error: %s\n", err);
      return LANG_PKG_FAIL;
    }
  } else {
    if (spec->ref_kind != NULL || spec->ref != NULL) {
      fprintf(stderr, "lang: error: --rev/--tag/--branch require --git\n");
      return LANG_PKG_FAIL;
    }
    if (spec->subpath != NULL) {
      fprintf(stderr, "lang: error: --subpath requires --git\n");
      return LANG_PKG_FAIL;
    }
    if (spec->version[0] == '\0' ||
        pkg_semver_satisfies("0.0.0", spec->version) < 0) {
      fprintf(stderr, "lang: error: invalid SemVer requirement '%s'\n",
              spec->version);
      return LANG_PKG_FAIL;
    }
    if (!pkg_dep_name_valid(registry)) {
      fprintf(stderr, "lang: error: invalid registry name '%s'\n", registry);
      return LANG_PKG_FAIL;
    }
  }
  LangManifest m;
  if (lang_manifest_load(dir, &m, err, sizeof(err)) != 0) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  if (!m.has_package) {
    fprintf(stderr,
            "lang: error: workspace root has no [package] table; add the "
            "dependency to a member package\n");
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  if (manifest_has_dep(&m, name)) {
    fprintf(stderr,
            "lang: error: dependency '%s' already exists (use `lang pkg "
            "remove` first)\n", name);
    lang_manifest_free(&m);
    return LANG_PKG_FAIL;
  }
  lang_manifest_free(&m);
  char ws_root[PKG_PATH_MAX];
  int in_workspace = 0;
  char werr[PKG_ERR_MAX];
  werr[0] = '\0';
  if (!pkg_find_workspace_root(dir, ws_root, sizeof(ws_root), &in_workspace,
                               werr, sizeof(werr))) {
    fprintf(stderr, "lang: error: %s\n", werr);
    return LANG_PKG_FAIL;
  }
  char *orig = NULL;
  size_t orig_len = 0;
  if (!read_manifest_raw(dir, &orig, &orig_len, err, sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  ManifestLoc loc;
  locate_manifest(orig, orig_len, name, &loc);
  EBuf dep;
  memset(&dep, 0, sizeof(dep));
  eb_appendf(&dep, "%s = { ", name);
  if (spec->path != NULL) {
    eb_append(&dep, "path = ", 7);
    eb_quoted(&dep, norm_path);
  } else if (spec->git != NULL) {
    eb_append(&dep, "git = ", 6);
    eb_quoted(&dep, spec->git);
    if (spec->ref_kind != NULL) {
      eb_appendf(&dep, ", %s = ", spec->ref_kind);
      eb_quoted(&dep, spec->ref);
    }
    if (spec->subpath != NULL) {
      eb_append(&dep, ", subpath = ", 12);
      eb_quoted(&dep, norm_subpath);
    }
  } else {
    eb_append(&dep, "version = ", 10);
    eb_quoted(&dep, spec->version);
    eb_append(&dep, ", registry = ", 13);
    eb_quoted(&dep, registry);
  }
  eb_append(&dep, " }\n", 3);
  if (dep.oom) {
    free(dep.buf);
    free(orig);
    fprintf(stderr, "lang: error: out of memory\n");
    return LANG_PKG_FAIL;
  }
  EBuf final;
  memset(&final, 0, sizeof(final));
  if (!loc.deps_header_found) {
    eb_append(&final, orig, orig_len);
    if (final.len > 0 && final.buf[final.len - 1] != '\n') {
      eb_append(&final, "\n", 1);
    }
    eb_append(&final, "\n[dependencies]\n", 16);
    eb_append(&final, dep.buf, dep.len);
  } else {
    eb_append(&final, orig, loc.deps_insert);
    if (loc.deps_insert > 0 && orig[loc.deps_insert - 1] != '\n') {
      eb_append(&final, "\n", 1);
    }
    eb_append(&final, dep.buf, dep.len);
    eb_append(&final, orig + loc.deps_insert, orig_len - loc.deps_insert);
  }
  free(dep.buf);
  if (final.oom) {
    free(final.buf);
    free(orig);
    fprintf(stderr, "lang: error: out of memory\n");
    return LANG_PKG_FAIL;
  }
  if (!write_manifest_raw(dir, final.buf, final.len, err, sizeof(err))) {
    fprintf(stderr, "lang: error: cannot write lang.toml: %s\n", err);
    free(final.buf);
    free(orig);
    return LANG_PKG_FAIL;
  }
  free(final.buf);
  char lerr[PKG_ERR_MAX];
  lerr[0] = '\0';
  int symlink_policy =
      options != NULL ? options->symlink_policy : LANG_PKG_SYMLINK_DEFAULT;
  if (!pkg_graph_lock_write_opts(dir, 1, 1, 1, 0, symlink_policy, lerr,
                                 sizeof(lerr))) {
    char rerr[PKG_ERR_MAX];
    rerr[0] = '\0';
    (void)restore_manifest(dir, orig, orig_len, rerr, sizeof(rerr));
    fprintf(stderr, "lang: error: %s\n", lerr[0] != '\0' ? lerr : rerr);
    free(orig);
    return LANG_PKG_FAIL;
  }
  free(orig);
  if (json) {
    printf("{\"schema_version\":1,\"command\":\"pkg add\",\"ok\":true,"
           "\"package\":");
    pkg_json_string(stdout, name);
    printf(",\"manifest\":\"lang.toml\",\"lock\":\"lang.lock\","
           "\"workspace\":%s,\"changed\":true,\"dependency\":{\"name\":",
           in_workspace ? "true" : "false");
    pkg_json_string(stdout, name);
    if (spec->path != NULL) {
      printf(",\"source\":\"path\",\"path\":");
      pkg_json_string(stdout, norm_path);
    } else if (spec->git != NULL) {
      printf(",\"source\":\"git\",\"git\":");
      pkg_json_string(stdout, spec->git);
      if (spec->ref_kind != NULL) {
        printf(",\"%s\":", spec->ref_kind);
        pkg_json_string(stdout, spec->ref);
      }
      if (spec->subpath != NULL) {
        printf(",\"subpath\":");
        pkg_json_string(stdout, norm_subpath);
      }
    } else {
      printf(",\"source\":\"registry\",\"registry\":");
      pkg_json_string(stdout, registry);
      printf(",\"version\":");
      pkg_json_string(stdout, spec->version);
    }
    printf("}}\n");
  } else if (spec->path != NULL) {
    printf("pkg add: added dependency '%s' (path %s); wrote lang.lock\n", name,
           norm_path);
  } else if (spec->git != NULL) {
    printf("pkg add: added dependency '%s' (git %s); wrote lang.lock\n", name,
           spec->git);
  } else {
    printf("pkg add: added dependency '%s' (registry %s %s); wrote "
           "lang.lock\n", name, registry, spec->version);
  }
  return LANG_PKG_OK;
}

int lang_pkg_add_registry_opts(const char *dir, const char *name,
                               const char *version, const char *registry,
                               int json, const LangPkgOptions *options) {
  LangPkgAddSpec spec;
  memset(&spec, 0, sizeof(spec));
  spec.version = version;
  spec.registry = registry;
  return lang_pkg_add_spec(dir, name, &spec, json, options);
}

int lang_pkg_add(const char *dir, const char *name, const char *path,
                 const char *git, const char *ref_kind, const char *ref,
                 int json) {
  LangPkgAddSpec spec;
  memset(&spec, 0, sizeof(spec));
  spec.path = path;
  spec.git = git;
  spec.ref_kind = ref_kind;
  spec.ref = ref;
  return lang_pkg_add_spec(dir, name, &spec, json, NULL);
}

int lang_pkg_add_registry(const char *dir, const char *name,
                          const char *version_req, const char *registry,
                          int json) {
  return lang_pkg_add_registry_opts(dir, name, version_req, registry, json,
                                    NULL);
}

int lang_pkg_remove_opts(const char *dir, const char *name, int json,
                         const LangPkgOptions *options) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  if (dir == NULL || name == NULL) {
    fprintf(stderr, "lang: error: pkg remove requires <dir> <name>\n");
    return LANG_PKG_FAIL;
  }
  if (!pkg_dep_name_valid(name)) {
    fprintf(stderr, "lang: error: invalid dependency name '%s'\n", name);
    return LANG_PKG_FAIL;
  }
  char ws_root[PKG_PATH_MAX];
  int in_workspace = 0;
  char werr[PKG_ERR_MAX];
  werr[0] = '\0';
  if (!pkg_find_workspace_root(dir, ws_root, sizeof(ws_root), &in_workspace,
                               werr, sizeof(werr))) {
    fprintf(stderr, "lang: error: %s\n", werr);
    return LANG_PKG_FAIL;
  }
  char *orig = NULL;
  size_t orig_len = 0;
  if (!read_manifest_raw(dir, &orig, &orig_len, err, sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    return LANG_PKG_FAIL;
  }
  ManifestLoc loc;
  locate_manifest(orig, orig_len, name, &loc);
  if (!loc.dep_found) {
    fprintf(stderr, "lang: error: dependency '%s' not found in lang.toml\n",
            name);
    free(orig);
    return LANG_PKG_FAIL;
  }
  EBuf nb;
  memset(&nb, 0, sizeof(nb));
  eb_append(&nb, orig, loc.dep_start);
  eb_append(&nb, orig + loc.dep_end, orig_len - loc.dep_end);
  if (nb.oom) {
    free(nb.buf);
    free(orig);
    fprintf(stderr, "lang: error: out of memory\n");
    return LANG_PKG_FAIL;
  }
  if (!write_manifest_raw(dir, nb.buf, nb.len, err, sizeof(err))) {
    fprintf(stderr, "lang: error: cannot write lang.toml: %s\n", err);
    free(nb.buf);
    free(orig);
    return LANG_PKG_FAIL;
  }
  free(nb.buf);
  char lerr[PKG_ERR_MAX];
  lerr[0] = '\0';
  int symlink_policy =
      options != NULL ? options->symlink_policy : LANG_PKG_SYMLINK_DEFAULT;
  if (!pkg_graph_lock_write_opts(dir, 0, 0, 1, 0, symlink_policy, lerr,
                                 sizeof(lerr))) {
    char rerr[PKG_ERR_MAX];
    rerr[0] = '\0';
    (void)restore_manifest(dir, orig, orig_len, rerr, sizeof(rerr));
    fprintf(stderr, "lang: error: %s\n", lerr[0] != '\0' ? lerr : rerr);
    free(orig);
    return LANG_PKG_FAIL;
  }
  free(orig);
  if (json) {
    printf("{\"schema_version\":1,\"command\":\"pkg remove\",\"ok\":true,"
           "\"package\":");
    pkg_json_string(stdout, name);
    printf(",\"manifest\":\"lang.toml\",\"lock\":\"lang.lock\","
           "\"workspace\":%s,\"changed\":true}\n",
           in_workspace ? "true" : "false");
  } else {
    printf("pkg remove: removed dependency '%s'; wrote lang.lock\n", name);
  }
  return LANG_PKG_OK;
}

int lang_pkg_remove(const char *dir, const char *name, int json) {
  return lang_pkg_remove_opts(dir, name, json, NULL);
}

int lang_pkg_update_opts(const char *dir, int json,
                         const LangPkgOptions *options) {
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  if (dir == NULL) {
    fprintf(stderr, "lang: error: pkg update requires <dir>\n");
    return LANG_PKG_FAIL;
  }
  char ws_root[PKG_PATH_MAX];
  int in_workspace = 0;
  char werr[PKG_ERR_MAX];
  werr[0] = '\0';
  if (!pkg_find_workspace_root(dir, ws_root, sizeof(ws_root), &in_workspace,
                               werr, sizeof(werr))) {
    fprintf(stderr, "lang: error: %s\n", werr);
    return LANG_PKG_FAIL;
  }
  char lockpath[PKG_PATH_MAX];
  if (!pkg_path_join(lockpath, sizeof(lockpath), ws_root, "lang.lock")) {
    fprintf(stderr, "lang: error: lock path too long\n");
    return LANG_PKG_FAIL;
  }
  char *old_lock = NULL;
  size_t old_len = 0;
  char rerr[PKG_ERR_MAX];
  rerr[0] = '\0';
  int had_old = pkg_read_file(lockpath, PKG_MAX_LOCK_BYTES, &old_lock,
                              &old_len, rerr, sizeof(rerr));
  if (!had_old) {
    old_lock = NULL;
    old_len = 0;
  }
  int symlink_policy =
      options != NULL ? options->symlink_policy : LANG_PKG_SYMLINK_DEFAULT;
  if (!pkg_graph_lock_write_opts(dir, 1, 1, 1, 0, symlink_policy, err,
                                 sizeof(err))) {
    fprintf(stderr, "lang: error: %s\n", err);
    free(old_lock);
    return LANG_PKG_FAIL;
  }
  char *new_lock = NULL;
  size_t new_len = 0;
  int have_new = pkg_read_file(lockpath, PKG_MAX_LOCK_BYTES, &new_lock,
                               &new_len, rerr, sizeof(rerr));
  int changed = 1;
  if (have_new && had_old && new_len == old_len &&
      memcmp(new_lock, old_lock, old_len) == 0) {
    changed = 0;
  }
  if (json) {
    printf("{\"schema_version\":1,\"command\":\"pkg update\",\"ok\":true,"
           "\"lock\":\"lang.lock\",\"workspace\":%s,\"changed\":%s}\n",
           in_workspace ? "true" : "false", changed ? "true" : "false");
  } else if (changed) {
    printf("pkg update: updated lang.lock\n");
  } else {
    printf("pkg update: lang.lock is up to date\n");
  }
  free(old_lock);
  free(new_lock);
  return LANG_PKG_OK;
}

int lang_pkg_update(const char *dir, int json) {
  return lang_pkg_update_opts(dir, json, NULL);
}
