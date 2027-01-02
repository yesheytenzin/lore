// expect-error: E0345  (forbidden_package_key: lang.toml build/scripts/hooks
// keys and tables; package-tool diagnostic exercised below and in the
// tests/pkg/fixtures/forbidden audit test, not via a .lore source fixture)
#include "pkg/pkg_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static int g_checks;
static int g_failures;

#define CHECK(cond)                                                           \
  do {                                                                        \
    g_checks++;                                                               \
    if (!(cond)) {                                                            \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                         \
  } while (0)

#define CHECK_EQ_INT(got, want)                                               \
  do {                                                                        \
    int g_ = (int)(got);                                                      \
    int w_ = (int)(want);                                                     \
    g_checks++;                                                               \
    if (g_ != w_) {                                                           \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: got %d, want %d\n", __FILE__, __LINE__, g_, \
              w_);                                                            \
    }                                                                         \
  } while (0)

#define CHECK_HAS(hay, needle)                                                \
  do {                                                                        \
    const char *h_ = (hay);                                                   \
    g_checks++;                                                               \
    if (h_ == NULL || strstr(h_, (needle)) == NULL) {                         \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: expected substring \"%s\" in \"%s\"\n",    \
              __FILE__, __LINE__, (needle), h_ != NULL ? h_ : "(null)");      \
    }                                                                         \
  } while (0)

/* ---- small test filesystem helpers ----------------------------------- */

static int t_mkdir_p(const char *path) {
  char buf[2048];
  size_t n = strlen(path);
  if (n == 0 || n >= sizeof(buf)) {
    return 0;
  }
  memcpy(buf, path, n + 1);
  for (size_t i = 1; i <= n; i++) {
    if (buf[i] == '/' || buf[i] == '\0') {
      char saved = buf[i];
      buf[i] = '\0';
      if (mkdir(buf, 0775) != 0 && errno != EEXIST) {
        return 0;
      }
      buf[i] = saved;
    }
  }
  return 1;
}

static int t_rm_rf(const char *path) {
  struct stat st;
  if (lstat(path, &st) != 0) {
    return 1;
  }
  if (S_ISDIR(st.st_mode)) {
    DIR *d = opendir(path);
    if (d != NULL) {
      struct dirent *ent;
      while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 ||
            strcmp(ent->d_name, "..") == 0) {
          continue;
        }
        char child[2048];
        int k = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        if (k > 0 && (size_t)k < sizeof(child)) {
          (void)t_rm_rf(child);
        }
      }
      closedir(d);
    }
    return rmdir(path) == 0;
  }
  return unlink(path) == 0;
}

static int t_write_file(const char *dir, const char *rel, const char *content) {
  char path[4096];
  int k = snprintf(path, sizeof(path), "%s/%s", dir, rel);
  if (k < 0 || (size_t)k >= sizeof(path)) {
    return 0;
  }
  /* create parent dirs */
  char parent[2048];
  memcpy(parent, path, (size_t)k + 1);
  char *slash = strrchr(parent, '/');
  if (slash != NULL) {
    *slash = '\0';
    if (!t_mkdir_p(parent)) {
      return 0;
    }
  }
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    return 0;
  }
  size_t len = strlen(content);
  int ok = fwrite(content, 1, len, f) == len;
  if (fclose(f) != 0) {
    ok = 0;
  }
  return ok;
}

static char *t_read_file(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return NULL;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return NULL;
  }
  rewind(f);
  char *buf = (char *)malloc((size_t)sz + 1);
  if (buf == NULL) {
    fclose(f);
    return NULL;
  }
  size_t rd = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  buf[rd] = '\0';
  if (out_len != NULL) {
    *out_len = rd;
  }
  return buf;
}

static int t_file_exists(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int t_dir_exists(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void t_make_tmp(char *tmpl) {
  if (mkdtemp(tmpl) == NULL) {
    fprintf(stderr, "mkdtemp failed: %s\n", strerror(errno));
    exit(2);
  }
}

/* ---- output capture --------------------------------------------------- */

typedef struct {
  int saved_out;
  int saved_err;
  FILE *outf;
  FILE *errf;
} Capture;

static char *stream_read(FILE *f) {
  fflush(f);
  if (fseek(f, 0, SEEK_END) != 0) {
    return NULL;
  }
  long sz = ftell(f);
  if (sz < 0) {
    return NULL;
  }
  rewind(f);
  char *buf = (char *)malloc((size_t)sz + 1);
  if (buf == NULL) {
    return NULL;
  }
  size_t rd = fread(buf, 1, (size_t)sz, f);
  buf[rd] = '\0';
  return buf;
}

static int cap_begin(Capture *c) {
  fflush(stdout);
  fflush(stderr);
  c->saved_out = dup(STDOUT_FILENO);
  c->saved_err = dup(STDERR_FILENO);
  c->outf = tmpfile();
  c->errf = tmpfile();
  if (c->saved_out < 0 || c->saved_err < 0 || c->outf == NULL ||
      c->errf == NULL) {
    return 0;
  }
  if (dup2(fileno(c->outf), STDOUT_FILENO) < 0 ||
      dup2(fileno(c->errf), STDERR_FILENO) < 0) {
    return 0;
  }
  return 1;
}

static void cap_end(Capture *c, char **out, char **err) {
  fflush(stdout);
  fflush(stderr);
  (void)dup2(c->saved_out, STDOUT_FILENO);
  (void)dup2(c->saved_err, STDERR_FILENO);
  close(c->saved_out);
  close(c->saved_err);
  *out = stream_read(c->outf);
  *err = stream_read(c->errf);
  fclose(c->outf);
  fclose(c->errf);
}

/* ---- tests ------------------------------------------------------------ */

static void test_manifest_parse(void) {
  const char *root = "tests/pkg/fixtures/basic/root";
  LangManifest m;
  char err[512];
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(root, &m, err, sizeof(err)), 0);
  CHECK(strcmp(m.name, "root_pkg") == 0);
  CHECK(strcmp(m.version, "0.1.0") == 0);
  CHECK(strcmp(m.entry, "src/mod_00.lore") == 0);
  CHECK(m.compiler != NULL && strcmp(m.compiler, ">=0.0.1") == 0);
  CHECK_EQ_INT(m.n_features, 2);
  CHECK(strcmp(m.features[0], "alpha") == 0);
  CHECK(strcmp(m.features[1], "beta") == 0);
  CHECK_EQ_INT(m.n_deps, 2);
  CHECK(strcmp(m.deps[0].name, "mid_pkg") == 0);
  CHECK(strcmp(m.deps[0].path, "../mid") == 0);
  CHECK(strcmp(m.deps[1].name, "util_pkg") == 0);
  CHECK(strcmp(m.deps[1].path, "../util") == 0);
  CHECK(m.n_keys > 0);
  lang_manifest_free(&m);

  /* default entry when absent */
  const char *util = "tests/pkg/fixtures/basic/util";
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(util, &m, err, sizeof(err)), 0);
  CHECK(strcmp(m.entry, "src/mod_00.lore") == 0);
  CHECK_EQ_INT(m.n_deps, 0);
  CHECK(m.compiler == NULL);
  lang_manifest_free(&m);

  /* missing directory / missing manifest */
  err[0] = '\0';
  CHECK(lang_manifest_load("tests/pkg/fixtures/does_not_exist", &m, err,
                           sizeof(err)) != 0);
  CHECK_HAS(err, "cannot read");

  char tmp[] = "/tmp/lang_pkg_manifest_XXXXXX";
  t_make_tmp(tmp);
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "lang.toml");

  /* missing required fields */
  CHECK(t_write_file(tmp, "lang.toml", "version = \"0.1.0\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "missing required key 'name'");

  CHECK(t_write_file(tmp, "lang.toml", "name = \"ok_pkg\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "missing required key 'version'");

  /* invalid name/version/path/unknown key */
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"BadName\"\nversion = \"0.1.0\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "invalid package name");

  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"1.0\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "invalid SemVer");

  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\ndep = { path = \"/abs/dep\" }\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "invalid dependency path");

  /* git dependencies parse with optional rev/tag/branch refs */
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "dep = { git = \"file:///tmp/repo\", branch = \"main\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK_EQ_INT(m.n_deps, 1);
  CHECK_EQ_INT(m.deps[0].source, LANG_PKG_DEP_GIT);
  CHECK(m.deps[0].path == NULL);
  CHECK(strcmp(m.deps[0].git, "file:///tmp/repo") == 0);
  CHECK(strcmp(m.deps[0].git_ref_kind, "branch") == 0);
  CHECK(strcmp(m.deps[0].git_ref, "main") == 0);
  lang_manifest_free(&m);

  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "dep = { url = \"../repo\", rev = "
                     "\"0123456789abcdef0123456789abcdef01234567\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK(strcmp(m.deps[0].git, "../repo") == 0);
  CHECK(strcmp(m.deps[0].git_ref_kind, "rev") == 0);
  lang_manifest_free(&m);

  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\ndep = { version = \"^1.0\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK_EQ_INT(m.n_deps, 1);
  CHECK_EQ_INT(m.deps[0].source, LANG_PKG_DEP_REGISTRY);
  CHECK(strcmp(m.deps[0].version_req, "^1.0") == 0);
  CHECK(strcmp(m.deps[0].registry, "default") == 0);
  lang_manifest_free(&m);

  /* invalid git combinations */
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "dep = { path = \"../a\", git = \"file:///x\" }\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "cannot set both path and git");

  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "dep = { git = \"file:///x\", tag = \"a\", "
                     "branch = \"b\" }\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "multiple git refs");

  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "dep = { path = \"../a\", branch = \"main\" }\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "git ref with a path");

  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "mystery = \"x\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "unknown manifest key");

  /* forbidden keys and tables -> E0345 style */
  static const char *const kForbidden[] = {"build", "scripts", "hooks"};
  for (size_t i = 0; i < 3; i++) {
    char content[256];
    (void)snprintf(content, sizeof(content),
                   "name = \"ok_pkg\"\nversion = \"0.1.0\"\n%s = \"x\"\n",
                   kForbidden[i]);
    CHECK(t_write_file(tmp, "lang.toml", content));
    err[0] = '\0';
    CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
    CHECK_HAS(err, "E0345");
    CHECK_HAS(err, kForbidden[i]);
  }
  const char *tables[3] = {"build", "scripts", "hooks"};
  for (size_t i = 0; i < 3; i++) {
    char content[256];
    (void)snprintf(content, sizeof(content),
                   "name = \"ok_pkg\"\nversion = \"0.1.0\"\n[%s]\nfoo = \"x\"\n",
                   tables[i]);
    CHECK(t_write_file(tmp, "lang.toml", content));
    err[0] = '\0';
    CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
    CHECK_HAS(err, "E0345");
  }

  /* compiler constraint loose check */
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "compiler = \">=1.0.0\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "does not match scaffold compiler");

  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "compiler = \"^0.0.1\"\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  lang_manifest_free(&m);

  /* schema_version support and rejection */
  CHECK(t_write_file(tmp, "lang.toml",
                     "schema_version = 1\nname = \"ok_pkg\"\n"
                     "version = \"0.1.0\"\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  lang_manifest_free(&m);

  CHECK(t_write_file(tmp, "lang.toml",
                     "schema_version = 2\nname = \"ok_pkg\"\n"
                     "version = \"0.1.0\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "unsupported manifest schema_version");

  /* [package] table form accepted */
  CHECK(t_write_file(tmp, "lang.toml",
                     "schema_version = 1\n[package]\nname = \"pkg_form\"\n"
                     "version = \"1.2.3\"\nedition = \"2026\"\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK(strcmp(m.name, "pkg_form") == 0);
  CHECK(strcmp(m.version, "1.2.3") == 0);
  lang_manifest_free(&m);

  /* path normalization a/./b/../c -> a/c */
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"ok_pkg\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "dep = { path = \"./a/../b/../dep\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK(strcmp(m.deps[0].path, "dep") == 0);
  lang_manifest_free(&m);

  (void)t_rm_rf(tmp);
}

static void test_registry_manifest_and_semver(void) {
  char tmp[] = "/tmp/lang_pkg_regmanifest_XXXXXX";
  t_make_tmp(tmp);
  CHECK(t_mkdir_p(tmp));
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"regapp\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "http = { version = \"^1.2\", registry = \"default\" }\n"
                     "util = { version = \"~2.0.0\" }\n"));
  LangManifest m;
  char err[512];
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK_EQ_INT(m.n_deps, 2);
  CHECK_EQ_INT(m.deps[0].source, LANG_PKG_DEP_REGISTRY);
  CHECK(strcmp(m.deps[0].name, "http") == 0);
  CHECK(strcmp(m.deps[0].version_req, "^1.2") == 0);
  CHECK(m.deps[0].registry != NULL &&
        strcmp(m.deps[0].registry, "default") == 0);
  CHECK_EQ_INT(m.deps[1].source, LANG_PKG_DEP_REGISTRY);
  CHECK(m.deps[1].registry != NULL &&
        strcmp(m.deps[1].registry, "default") == 0);
  lang_manifest_free(&m);

  CHECK_EQ_INT(pkg_semver_satisfies("1.2.0", "^1.2"), 1);
  CHECK_EQ_INT(pkg_semver_satisfies("1.9.9", "^1.2"), 1);
  CHECK_EQ_INT(pkg_semver_satisfies("2.0.0", "^1.2"), 0);
  CHECK_EQ_INT(pkg_semver_satisfies("0.2.5", "^0.2.3"), 1);
  CHECK_EQ_INT(pkg_semver_satisfies("0.3.0", "^0.2.3"), 0);
  CHECK_EQ_INT(pkg_semver_satisfies("1.2.9", "~1.2.3"), 1);
  CHECK_EQ_INT(pkg_semver_satisfies("1.3.0", "~1.2.3"), 0);
  CHECK_EQ_INT(pkg_semver_satisfies("1.5.0", ">=1.2.0, <2.0.0"), 1);
  CHECK_EQ_INT(pkg_semver_satisfies("2.0.0", ">=1.2.0, <2.0.0"), 0);
  CHECK_EQ_INT(pkg_semver_satisfies("1.2.3-beta.1", "^1.2.3"), 0);
  CHECK_EQ_INT(pkg_semver_satisfies("1.2.3", "^"), -1);
  CHECK_EQ_INT(pkg_semver_satisfies("1.2.3", "^^1.2.3"), -1);

  /* invalid / contradictory dependency forms fail closed */
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"regapp\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "http = { version = \"not a semver\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), -1);
  CHECK_HAS(err, "invalid SemVer requirement");
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"regapp\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "http = { version = \"^1.0\", path = \"../http\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), -1);
  CHECK_HAS(err, "cannot combine version");
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"regapp\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "http = { registry = \"default\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), -1);
  CHECK_HAS(err, "sets registry without version");

  /* git subpath is parsed and normalized; invalid forms fail closed */
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"regapp\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "glib = { git = \"file:///repo\", branch = \"main\", "
                     "subpath = \"packages/./util\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK_EQ_INT(m.n_deps, 1);
  CHECK(m.deps[0].subpath != NULL &&
        strcmp(m.deps[0].subpath, "packages/util") == 0);
  lang_manifest_free(&m);
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"regapp\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "glib = { git = \"file:///repo\", "
                     "subpath = \"../escape\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), -1);
  CHECK_HAS(err, "invalid git subpath");
  CHECK(t_write_file(tmp, "lang.toml",
                     "name = \"regapp\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "lib = { path = \"../lib\", subpath = \"src\" }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), -1);
  CHECK_HAS(err, "subpath without git");
  (void)t_rm_rf(tmp);
}

static void test_graph_tree_and_cycle(void) {
  const char *basic = "tests/pkg/fixtures/basic/root";
  Capture cap;
  char *out = NULL;
  char *err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(basic, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"schema_version\":1");
  CHECK_HAS(out, "\"command\":\"pkg tree\"");
  CHECK_HAS(out, "\"name\":\"root_pkg\"");
  CHECK_HAS(out, "\"status\":\"missing\"");
  CHECK_HAS(out, "\"name\":\"mid_pkg\"");
  CHECK_HAS(out, "\"name\":\"util_pkg\"");
  CHECK_HAS(out, "\"source\":\"path\"");
  CHECK_HAS(out, "\"tree_sha256\":\"");
  CHECK_HAS(out, "\"dependencies\":[\"util_pkg\"]");
  char *first = out;
  out = NULL;
  free(err);

  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(basic, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK(out != NULL && strcmp(out, first) == 0);
  free(first);
  free(out);
  free(err);

  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(basic, 0), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "root_pkg@0.1.0 .");
  CHECK_HAS(out, "util_pkg@0.3.1 ../util");
  CHECK_HAS(out, "lock: missing");
  free(out);
  free(err);

  /* cycle fixture */
  const char *cyc = "tests/pkg/fixtures/cycle/a";
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(cyc, 1), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "dependency cycle detected");
  CHECK_HAS(err, "cycle_a -> cycle_b -> cycle_a");
  free(out);
  free(err);

  /* temp package tree with diamond deps */
  char tmp[] = "/tmp/lang_pkg_graph_XXXXXX";
  t_make_tmp(tmp);
  char root[2048], a[2048], b[2048];
  (void)snprintf(root, sizeof(root), "%s/root", tmp);
  (void)snprintf(a, sizeof(a), "%s/liba", tmp);
  (void)snprintf(b, sizeof(b), "%s/libb", tmp);
  CHECK(t_mkdir_p(root) && t_mkdir_p(a) && t_mkdir_p(b));
  CHECK(t_write_file(root, "lang.toml",
                     "name = \"app\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "liba = { path = \"../liba\" }\n"
                     "libb = { path = \"../libb\" }\n"));
  CHECK(t_write_file(root, "src/mod_00.lore", "fn main() {}\n"));
  CHECK(t_write_file(a, "lang.toml",
                     "name = \"liba\"\nversion = \"0.2.0\"\n"
                     "[dependencies]\nlibb = { path = \"../libb\" }\n"));
  CHECK(t_write_file(a, "src/lib.lore", "pub fn a() -> u64 { return 1; }\n"));
  CHECK(t_write_file(b, "lang.toml",
                     "name = \"libb\"\nversion = \"0.3.0\"\n"));
  CHECK(t_write_file(b, "src/lib.lore", "pub fn b() -> u64 { return 2; }\n"));

  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(root, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"name\":\"liba\"");
  CHECK_HAS(out, "\"name\":\"libb\"");
  /* diamond must contain each dep exactly once */
  const char *p1 = strstr(out, "\"name\":\"libb\"");
  CHECK(p1 != NULL);
  if (p1 != NULL) {
    CHECK(strstr(p1 + 1, "\"name\":\"libb\"") == NULL);
  }
  free(out);
  free(err);

  /* missing dependency directory */
  char broken[2048];
  (void)snprintf(broken, sizeof(broken), "%s/broken", tmp);
  CHECK(t_mkdir_p(broken));
  CHECK(t_write_file(broken, "lang.toml",
                     "name = \"broken\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\ngone = { path = \"../gone\" }\n"));
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(broken, 1), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "does not exist");
  CHECK_HAS(err, "needs fetch");
  free(out);
  free(err);

  /* dependency directory without lang.toml */
  char nodep[2048];
  (void)snprintf(nodep, sizeof(nodep), "%s/nodep", tmp);
  char empty_dep[2048];
  (void)snprintf(empty_dep, sizeof(empty_dep), "%s/empty", tmp);
  CHECK(t_mkdir_p(nodep) && t_mkdir_p(empty_dep));
  CHECK(t_write_file(nodep, "lang.toml",
                     "name = \"nodep\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\nempty = { path = \"../empty\" }\n"));
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(nodep, 1), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "missing lang.toml");
  free(out);
  free(err);

  /* dependency key / manifest name mismatch */
  char mismatch[2048];
  (void)snprintf(mismatch, sizeof(mismatch), "%s/mismatch", tmp);
  CHECK(t_mkdir_p(mismatch));
  CHECK(t_write_file(mismatch, "lang.toml",
                     "name = \"mismatch\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\nwrongkey = { path = \"../libb\" }\n"));
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(mismatch, 1), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "manifest declaring name 'libb'");
  free(out);
  free(err);

  (void)t_rm_rf(tmp);
}

static void test_lock_vendor_fetch_audit(void) {
  char tmp[] = "/tmp/lang_pkg_ops_XXXXXX";
  t_make_tmp(tmp);
  char root[2048], a[2048], b[2048];
  (void)snprintf(root, sizeof(root), "%s/root", tmp);
  (void)snprintf(a, sizeof(a), "%s/liba", tmp);
  (void)snprintf(b, sizeof(b), "%s/libb", tmp);
  CHECK(t_mkdir_p(root) && t_mkdir_p(a) && t_mkdir_p(b));
  CHECK(t_write_file(root, "lang.toml",
                     "name = \"app\"\nversion = \"0.1.0\"\n"
                     "compiler = \">=0.0.0\"\nfeatures = [\"feat_a\"]\n"
                     "[dependencies]\n"
                     "liba = { path = \"../liba\" }\n"
                     "libb = { path = \"../libb\" }\n"));
  CHECK(t_write_file(root, "src/mod_00.lore", "fn main() {}\n"));
  CHECK(t_write_file(a, "lang.toml",
                     "name = \"liba\"\nversion = \"0.2.0\"\n"
                     "[dependencies]\nlibb = { path = \"../libb\" }\n"));
  CHECK(t_write_file(a, "src/lib.lore", "pub fn a() -> u64 { return 1; }\n"));
  CHECK(t_write_file(b, "lang.toml",
                     "name = \"libb\"\nversion = \"0.3.0\"\n"));
  CHECK(t_write_file(b, "src/lib.lore", "pub fn b() -> u64 { return 2; }\n"));

  Capture cap;
  char *out = NULL;
  char *err = NULL;
  char lockpath[4096];
  (void)snprintf(lockpath, sizeof(lockpath), "%s/lang.lock", root);

  /* deterministic lock */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(root, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "wrote lang.lock (2 packages)");
  free(out);
  free(err);
  char *lock1 = t_read_file(lockpath, NULL);
  CHECK(lock1 != NULL);
  CHECK_HAS(lock1, "lock_version = 1");
  CHECK_HAS(lock1, "schema_version = 1");
  CHECK_HAS(lock1, "[package.liba]");
  CHECK_HAS(lock1, "[package.libb]");
  CHECK_HAS(lock1, "source = \"path\"");
  CHECK_HAS(lock1, "path = \"../liba\"");
  CHECK_HAS(lock1, "tree_sha256 = \"");
  CHECK_HAS(lock1, "dependencies = [\"libb\"]");
  const char *la = strstr(lock1, "[package.liba]");
  const char *lb = strstr(lock1, "[package.libb]");
  CHECK(la != NULL && lb != NULL && la < lb);

  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(root, 1), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);
  char *lock2 = t_read_file(lockpath, NULL);
  CHECK(lock2 != NULL);
  if (lock1 != NULL && lock2 != NULL) {
    CHECK(strcmp(lock1, lock2) == 0);
  }
  free(lock2);

  /* check mode current */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(root, 0), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "up to date");
  free(out);
  free(err);

  /* tree reports current */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(root, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"status\":\"current\"");
  free(out);
  free(err);

  /* stale detection */
  CHECK(t_write_file(b, "src/lib.lore", "pub fn b() -> u64 { return 22; }\n"));
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_tree(root, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"status\":\"stale\"");
  free(out);
  free(err);

  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(root, 0), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "out of date");
  free(out);
  free(err);

  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_fetch(root, 0, 1, 0), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "out of date");
  free(out);
  free(err);

  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_fetch(root, 1, 0, 0), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "out of date");
  free(out);
  free(err);

  /* re-lock updates deterministically */
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(root, 1), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);
  char *lock3 = t_read_file(lockpath, NULL);
  CHECK(lock3 != NULL && lock1 != NULL && strcmp(lock3, lock1) != 0);
  free(lock1);
  free(lock3);

  /* unsupported lock version */
  char *lockcur = t_read_file(lockpath, NULL);
  CHECK(lockcur != NULL);
  if (lockcur != NULL) {
    char *pos = strstr(lockcur, "lock_version = 1");
    if (pos != NULL) {
      pos[15] = '2';
    }
    CHECK(t_write_file(root, "lang.lock", lockcur));
    free(lockcur);
  }
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(root, 0), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "unsupported lockfile version");
  CHECK_HAS(err, "supported: 1");
  free(out);
  free(err);
  /* restore valid lock */
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(root, 1), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);

  /* vendor + verify + determinism + tamper detection */
  char out1[2048], out2[2048];
  (void)snprintf(out1, sizeof(out1), "%s/out1", tmp);
  (void)snprintf(out2, sizeof(out2), "%s/out2", tmp);
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor(root, out1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "2 packages");
  free(out);
  free(err);

  char p1[4096], p2[4096], vmanifest1[4096], vmanifest2[4096];
  (void)snprintf(p1, sizeof(p1), "%s/vendor/libb/src/lib.lore", out1);
  (void)snprintf(p2, sizeof(p2), "%s/vendor/liba/lang.toml", out1);
  (void)snprintf(vmanifest1, sizeof(vmanifest1),
                 "%s/vendor/lang-vendor.toml", out1);
  CHECK(t_file_exists(p1));
  CHECK(t_file_exists(p2));
  CHECK(t_file_exists(vmanifest1));
  char *vsrc = t_read_file(p1, NULL);
  CHECK(vsrc != NULL && strstr(vsrc, "return 22") != NULL);
  free(vsrc);

  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor_verify(out1), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);

  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor(root, out2), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);
  (void)snprintf(vmanifest2, sizeof(vmanifest2),
                 "%s/vendor/lang-vendor.toml", out2);
  char *vm1 = t_read_file(vmanifest1, NULL);
  char *vm2 = t_read_file(vmanifest2, NULL);
  CHECK(vm1 != NULL && vm2 != NULL && strcmp(vm1, vm2) == 0);
  CHECK_HAS(vm1, "vendor_version = 1");
  CHECK_HAS(vm1, "vendor_path = \"vendor/liba\"");
  free(vm1);
  free(vm2);
  char *p1_copy = t_read_file(p1, NULL);
  char *p1_out2 = NULL;
  {
    char path[4096];
    (void)snprintf(path, sizeof(path), "%s/vendor/libb/src/lib.lore", out2);
    p1_out2 = t_read_file(path, NULL);
  }
  CHECK(p1_copy != NULL && p1_out2 != NULL &&
        strcmp(p1_copy, p1_out2) == 0);
  free(p1_copy);
  free(p1_out2);

  /* tamper: modify a vendored file */
  CHECK(t_write_file(out1, "vendor/libb/src/lib.lore",
                     "pub fn b() -> u64 { return 999; }\n"));
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor_verify(out1), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "integrity error");
  CHECK_HAS(err, "mismatch");
  free(out);
  free(err);

  /* tamper: extra file in vendored package */
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor(root, out1), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);
  CHECK(t_write_file(out1, "vendor/liba/extra.txt", "extra\n"));
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor_verify(out1), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "integrity error");
  free(out);
  free(err);
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor(root, out1), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor_verify(out1), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);

  /* missing vendor manifest */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_vendor_verify(tmp), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "lang-vendor.toml");
  free(out);
  free(err);

  /* fetch: missing lock with --locked */
  CHECK(unlink(lockpath) == 0);
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_fetch(root, 1, 1, 0), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "missing lang.lock");
  CHECK_HAS(err, "--locked");
  free(out);
  free(err);

  /* fetch offline does not write cache and works without lock */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_fetch(root, 1, 0, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"schema_version\":1");
  CHECK_HAS(out, "\"command\":\"pkg fetch\"");
  CHECK_HAS(out, "\"offline\":true");
  CHECK_HAS(out, "\"fetched\":0");
  CHECK_HAS(out, "\"name\":\"liba\"");
  CHECK_HAS(out, "\"cached\":true");
  free(out);
  free(err);
  {
    char langdir[4096];
    (void)snprintf(langdir, sizeof(langdir), "%s/.lang", root);
    CHECK(!t_dir_exists(langdir));
  }

  /* fetch online materializes cache under .lang/pkg and verifies hashes */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_fetch(root, 0, 0, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"offline\":false");
  CHECK_HAS(out, "\"fetched\":2");
  CHECK_HAS(out, "\"cached\":true");
  free(out);
  free(err);
  {
    char cache_a[4096], cache_b[4096], fm[4096];
    (void)snprintf(cache_a, sizeof(cache_a), "%s/.lang/pkg/liba/lang.toml",
                   root);
    (void)snprintf(cache_b, sizeof(cache_b),
                   "%s/.lang/pkg/libb/src/lib.lore", root);
    (void)snprintf(fm, sizeof(fm), "%s/.lang/pkg/fetch.toml", root);
    CHECK(t_file_exists(cache_a));
    CHECK(t_file_exists(cache_b));
    CHECK(t_file_exists(fm));
    char *fmtxt = t_read_file(fm, NULL);
    CHECK_HAS(fmtxt, "fetch_version = 1");
    CHECK_HAS(fmtxt, "tree_sha256 = \"");
    free(fmtxt);
  }

  /* locked fetch after creating valid lock succeeds */
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_lock(root, 1), 0);
  cap_end(&cap, &out, &err);
  free(out);
  free(err);
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_fetch(root, 1, 1, 0), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "offline: 2 path dependencies verified");
  free(out);
  free(err);

  /* offline fetch with missing dep fails with "needs fetch" */
  char missing[2048];
  (void)snprintf(missing, sizeof(missing), "%s/missing_root", tmp);
  CHECK(t_mkdir_p(missing));
  CHECK(t_write_file(missing, "lang.toml",
                     "name = \"missing_root\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\ngone = { path = \"../gone\" }\n"));
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_fetch(missing, 1, 0, 0), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "needs fetch");
  CHECK_HAS(err, "offline");
  free(out);
  free(err);
  {
    char langdir[4096];
    (void)snprintf(langdir, sizeof(langdir), "%s/.lang", missing);
    CHECK(!t_dir_exists(langdir));
  }

  /* audit valid manifest, JSON and text */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_audit(root, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"schema_version\":1");
  CHECK_HAS(out, "\"command\":\"pkg audit\"");
  CHECK_HAS(out, "\"ok\":true");
  CHECK_HAS(out, "\"manifest\":\"lang.toml\"");
  CHECK_HAS(out, "\"name\":\"app\"");
  CHECK_HAS(out, "\"manifest_keys\":[");
  CHECK_HAS(out, "\"dependencies.liba\"");
  CHECK_HAS(out, "\"features\":[\"feat_a\"]");
  CHECK_HAS(out, "\"dependencies\":[");
  CHECK_HAS(out, "\"forbidden_keys\":[]");
  CHECK_HAS(out, "\"warnings\":[]");
  free(out);
  free(err);

  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_audit(root, 0), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "pkg audit: ok");
  CHECK_HAS(out, "package: app@0.1.0");
  CHECK_HAS(out, "forbidden keys: none");
  free(out);
  free(err);

  /* audit rejects forbidden keys with E0345, exit 1 */
  char bad[2048];
  (void)snprintf(bad, sizeof(bad), "%s/bad", tmp);
  CHECK(t_mkdir_p(bad));
  CHECK(t_write_file(bad, "lang.toml",
                     "name = \"bad_pkg\"\nversion = \"0.1.0\"\n"
                     "scripts = [\"echo hi\"]\n"));
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_audit(bad, 1), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "E0345");
  CHECK_HAS(err, "scripts");
  CHECK(out != NULL && out[0] == '\0');
  free(out);
  free(err);

  /* fixture forbidden audit */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_audit("tests/pkg/fixtures/forbidden", 0), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "E0345");
  CHECK(out != NULL && out[0] == '\0');
  free(out);
  free(err);

  (void)t_rm_rf(tmp);
}

static void test_add_remove_update_path(void) {
  char tmp[] = "/tmp/lang_pkg_edit_XXXXXX";
  t_make_tmp(tmp);
  char app[2048], lib[2048];
  (void)snprintf(app, sizeof(app), "%s/app", tmp);
  (void)snprintf(lib, sizeof(lib), "%s/lib", tmp);
  CHECK(t_mkdir_p(app) && t_mkdir_p(lib));
  CHECK(t_write_file(app, "lang.toml",
                     "name = \"app\"\nversion = \"0.1.0\"\n"));
  CHECK(t_write_file(app, "src/mod_00.lore", "fn main() {}\n"));
  CHECK(t_write_file(lib, "lang.toml",
                     "name = \"lib\"\nversion = \"0.2.0\"\n"));
  CHECK(t_write_file(lib, "src/lib.lore", "pub fn x() -> i64 { return 1; }\n"));
  Capture cap;
  char *out = NULL;
  char *err = NULL;
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_add(app, "lib", "../lib", NULL, NULL, NULL, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"schema_version\":1");
  CHECK_HAS(out, "\"command\":\"pkg add\"");
  CHECK_HAS(out, "\"ok\":true");
  CHECK_HAS(out, "\"source\":\"path\"");
  CHECK_HAS(out, "\"path\":\"../lib\"");
  CHECK(out != NULL && strstr(out, "\"changed\":true") != NULL);
  free(out);
  free(err);
  char manpath[4096];
  (void)snprintf(manpath, sizeof(manpath), "%s/lang.toml", app);
  char *man = t_read_file(manpath, NULL);
  CHECK_HAS(man, "[dependencies]");
  CHECK_HAS(man, "lib = { path = \"../lib\" }");
  free(man);
  char lockpath[4096];
  (void)snprintf(lockpath, sizeof(lockpath), "%s/lang.lock", app);
  char *lock = t_read_file(lockpath, NULL);
  CHECK_HAS(lock, "[package.lib]");
  CHECK_HAS(lock, "source = \"path\"");
  free(lock);

  /* duplicate add fails without changing manifest */
  char *before = t_read_file(lockpath, NULL);
  CHECK(before != NULL);
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_add(app, "lib", "../lib", NULL, NULL, NULL, 1), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "already exists");
  free(out);
  free(err);
  char *after = t_read_file(lockpath, NULL);
  CHECK(after != NULL && strcmp(before, after) == 0);
  free(before);
  free(after);

  /* invalid name/source usage fails */
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_add(app, "BadName", "../lib", NULL, NULL, NULL, 0),
               1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "invalid dependency name");
  free(out);
  free(err);
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_add(app, "lib2", "../lib", "file:///x", NULL, NULL,
                            0),
               1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "exactly one of --path or --git");
  free(out);
  free(err);

  /* update succeeds and is deterministic when unchanged */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_update(app, 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"command\":\"pkg update\"");
  CHECK_HAS(out, "\"changed\":false");
  free(out);
  free(err);

  /* remove rewrites manifest and lock */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_remove(app, "lib", 1), 0);
  cap_end(&cap, &out, &err);
  CHECK_HAS(out, "\"command\":\"pkg remove\"");
  free(out);
  free(err);
  char *man2 = t_read_file(manpath, NULL);
  CHECK(man2 != NULL && strstr(man2, "lib =") == NULL);
  free(man2);
  char *lock2 = t_read_file(lockpath, NULL);
  CHECK(lock2 != NULL && strstr(lock2, "package.lib") == NULL);
  free(lock2);

  /* removing a missing dependency fails */
  out = NULL;
  err = NULL;
  CHECK(cap_begin(&cap));
  CHECK_EQ_INT(lang_pkg_remove(app, "lib", 0), 1);
  cap_end(&cap, &out, &err);
  CHECK_HAS(err, "not found");
  free(out);
  free(err);

  (void)t_rm_rf(tmp);
}

int main(void) {
  test_manifest_parse();
  test_registry_manifest_and_semver();
  test_graph_tree_and_cycle();
  test_lock_vendor_fetch_audit();
  test_add_remove_update_path();
  printf("test_pkg: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
