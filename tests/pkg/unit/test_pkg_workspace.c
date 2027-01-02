/* Workspace, multi-package manifest, and symlink-policy unit tests for
 * src/pkg. Built by the Makefile `pkg-tests` target and `unit`. */
#include "pkg/pkg.h"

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

static int t_mkdir_p(const char *path) {
  char buf[4096];
  size_t n = strlen(path);
  if (n == 0 || n >= sizeof(buf)) {
    return 0;
  }
  memcpy(buf, path, n + 1);
  for (size_t i = 1; i <= n; i++) {
    if (buf[i] == '/' || buf[i] == '\0') {
      char saved = buf[i];
      buf[i] = '\0';
      if (buf[0] != '\0' && mkdir(buf, 0775) != 0 && errno != EEXIST) {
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
        char child[4096];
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
  char parent[4096];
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

static char *t_read_file(const char *path) {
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
  return buf;
}

static int t_exists(const char *dir, const char *rel) {
  char path[4096];
  int k = snprintf(path, sizeof(path), "%s/%s", dir, rel);
  struct stat st;
  return k > 0 && (size_t)k < sizeof(path) && lstat(path, &st) == 0;
}

static int t_is_symlink(const char *dir, const char *rel) {
  char path[4096];
  int k = snprintf(path, sizeof(path), "%s/%s", dir, rel);
  struct stat st;
  return k > 0 && (size_t)k < sizeof(path) && lstat(path, &st) == 0 &&
         S_ISLNK(st.st_mode);
}

static void t_make_tmp(char *tmpl) {
  if (mkdtemp(tmpl) == NULL) {
    fprintf(stderr, "mkdtemp failed: %s\n", strerror(errno));
    exit(2);
  }
}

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
  return dup2(fileno(c->outf), STDOUT_FILENO) >= 0 &&
         dup2(fileno(c->errf), STDERR_FILENO) >= 0;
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

/* Run a pkg function while capturing stdout/stderr. */
#define RUN_CAPTURE(expr, out, err, rc)                                       \
  do {                                                                        \
    Capture cap_;                                                             \
    CHECK(cap_begin(&cap_));                                                  \
    rc = (expr);                                                              \
    cap_end(&cap_, &(out), &(err));                                           \
  } while (0)

static void test_manifest_workspace_and_rich_deps(void) {
  char tmp[128] = "/tmp/lang_pkg_ws_unit_XXXXXX";
  t_make_tmp(tmp);
  CHECK(t_write_file(tmp, "lang.toml",
                     "schema_version = 1\n"
                     "[workspace]\n"
                     "members = [\"apps/*\", \"libs/*\"]\n"
                     "exclude = [\"apps/skip\"]\n"
                     "symlink_policy = \"follow\"\n"));
  LangManifest m;
  char err[512];
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK_EQ_INT(m.is_workspace, 1);
  CHECK_EQ_INT(m.has_package, 0);
  CHECK(m.name == NULL);
  CHECK_EQ_INT(m.n_workspace_members, 2);
  CHECK(strcmp(m.workspace_members[0], "apps/*") == 0);
  CHECK(strcmp(m.workspace_members[1], "libs/*") == 0);
  CHECK_EQ_INT(m.n_workspace_exclude, 1);
  CHECK(strcmp(m.workspace_exclude[0], "apps/skip") == 0);
  CHECK_EQ_INT(m.symlink_policy, LANG_PKG_SYMLINK_FOLLOW);
  CHECK_EQ_INT(m.symlink_policy_set, 1);
  lang_manifest_free(&m);

  /* workspace without members fails closed */
  CHECK(t_write_file(tmp, "lang.toml", "[workspace]\nexclude = [\"x\"]\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "workspace requires");

  /* escaping member patterns and invalid symlink policies fail closed */
  CHECK(t_write_file(tmp, "lang.toml",
                     "[workspace]\nmembers = [\"../outside\"]\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "invalid workspace member pattern");

  CHECK(t_write_file(tmp, "lang.toml",
                     "[workspace]\nmembers = [\"apps/*\"]\n"
                     "symlink_policy = \"deny\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "invalid symlink_policy");

  /* shorthand string path dependency, workspace dependency, and policy */
  CHECK(t_write_file(tmp, "lang.toml",
                     "[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                     "symlink_policy = \"follow\"\n"
                     "[dependencies]\n"
                     "util = \"../util\"\n"
                     "lib = { workspace = true }\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK_HAS(err, "");
  CHECK_EQ_INT(m.n_deps, 2);
  CHECK(strcmp(m.deps[0].name, "lib") == 0);
  CHECK_EQ_INT(m.deps[0].source, LANG_PKG_DEP_PATH);
  CHECK_EQ_INT(m.deps[0].workspace, 1);
  CHECK(m.deps[0].path == NULL);
  CHECK(strcmp(m.deps[1].name, "util") == 0);
  CHECK_EQ_INT(m.deps[1].workspace, 0);
  CHECK(strcmp(m.deps[1].path, "../util") == 0);
  CHECK_EQ_INT(m.symlink_policy, LANG_PKG_SYMLINK_FOLLOW);
  lang_manifest_free(&m);

  /* workspace = false and combined sources are rejected */
  CHECK(t_write_file(tmp, "lang.toml",
                     "[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\nlib = { workspace = false }\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "workspace");

  CHECK(t_write_file(tmp, "lang.toml",
                     "[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\n"
                     "lib = { workspace = true, path = \"../lib\" }\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "cannot combine workspace");

  /* workspace-only root cannot declare dependencies, root package can */
  CHECK(t_write_file(tmp, "lang.toml",
                     "[workspace]\nmembers = [\"apps/*\"]\n"
                     "[dependencies]\nutil = \"../util\"\n"));
  err[0] = '\0';
  CHECK(lang_manifest_load(tmp, &m, err, sizeof(err)) != 0);
  CHECK_HAS(err, "virtual workspace root cannot declare");

  CHECK(t_write_file(tmp, "lang.toml",
                     "[package]\nname = \"root\"\nversion = \"0.1.0\"\n"
                     "[workspace]\nmembers = [\"apps/*\"]\n"
                     "[dependencies]\nutil = \"../util\"\n"));
  err[0] = '\0';
  CHECK_EQ_INT(lang_manifest_load(tmp, &m, err, sizeof(err)), 0);
  CHECK_EQ_INT(m.has_package, 1);
  CHECK_EQ_INT(m.is_workspace, 1);
  CHECK(strcmp(m.name, "root") == 0);
  lang_manifest_free(&m);

  (void)t_rm_rf(tmp);
}

static void test_workspace_graph_lock_vendor_and_detection(void) {
  char tmp[128] = "/tmp/lang_pkg_ws_graph_XXXXXX";
  t_make_tmp(tmp);
  char ws[256], ext[256];
  snprintf(ws, sizeof(ws), "%s/ws", tmp);
  snprintf(ext, sizeof(ext), "%s/ext", tmp);
  CHECK(t_mkdir_p(ws) && t_mkdir_p(ext));
  CHECK(t_write_file(ws, "lang.toml",
                     "schema_version = 1\n"
                     "[workspace]\n"
                     "members = [\"apps/*\", \"libs/*\"]\n"
                     "exclude = [\"apps/ignored\"]\n"));
  CHECK(t_mkdir_p(ws));
  {
    char ign[512];
    snprintf(ign, sizeof(ign), "%s/apps/ignored", ws);
    CHECK(t_mkdir_p(ign));
  }
  CHECK(t_write_file(ws, "apps/app/lang.toml",
                     "schema_version = 1\n"
                     "[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                     "entry = \"src/mod_00.lore\"\n"
                     "[dependencies]\n"
                     "libb = { workspace = true }\n"
                     "ext = { path = \"../../../ext\" }\n"));
  CHECK(t_write_file(ws, "apps/app/src/mod_00.lore",
                     "fn main() -> i32 { return 0; }\n"));
  CHECK(t_write_file(ws, "libs/libb/lang.toml",
                     "schema_version = 1\n"
                     "[package]\nname = \"libb\"\nversion = \"0.2.0\"\n"
                     "entry = \"src/lib.lore\"\n"));
  CHECK(t_write_file(ws, "libs/libb/src/lib.lore",
                     "pub fn x() -> i64 { return 1; }\n"));
  CHECK(t_write_file(ext, "lang.toml",
                     "name = \"ext\"\nversion = \"0.3.0\"\n"));
  CHECK(t_write_file(ext, "src/lib.lore",
                     "pub fn e() -> i64 { return 3; }\n"));

  char *out = NULL;
  char *err = NULL;
  int rc = 0;

  /* workspace info API returns sorted members (including root package if any) */
  char *ws_root = NULL;
  int is_ws_root = 0;
  LangPkgMember *members = NULL;
  size_t n_members = 0;
  CHECK(lang_pkg_workspace_info(ws, &ws_root, &is_ws_root, &members,
                                &n_members, err, sizeof(err)));
  CHECK_EQ_INT(is_ws_root, 1);
  CHECK_EQ_INT(n_members, 2);
  CHECK(strcmp(members[0].name, "app") == 0);
  CHECK(strcmp(members[0].rel_path, "apps/app") == 0);
  CHECK(strcmp(members[1].name, "libb") == 0);
  CHECK(strcmp(members[1].rel_path, "libs/libb") == 0);
  lang_pkg_workspace_info_free(ws_root, members, n_members);

  /* tree JSON from workspace root and from a member */
  RUN_CAPTURE(lang_pkg_tree(ws, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"schema_version\":1");
  CHECK_HAS(out, "\"workspace\":{\"root\":\".\",\"members\":[\"app\",\"libb\"]");
  CHECK_HAS(out, "\"symlink_policy\":\"reject\"");
  CHECK_HAS(out, "\"package\":null");
  CHECK_HAS(out, "\"workspace_member\":true");
  CHECK_HAS(out, "\"path\":\"apps/app\"");
  CHECK_HAS(out, "\"name\":\"ext\"");
  CHECK_HAS(out, "\"dependencies\":[\"ext\",\"libb\"]");
  CHECK_HAS(out, "\"status\":\"missing\"");
  free(out);
  free(err);

  /* deterministic root lockfile with member and external entries */
  RUN_CAPTURE(lang_pkg_lock(ws, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "2 workspace members");
  free(out);
  free(err);
  char lockpath[512];
  snprintf(lockpath, sizeof(lockpath), "%s/lang.lock", ws);
  char *lock1 = t_read_file(lockpath);
  CHECK(lock1 != NULL);
  CHECK_HAS(lock1, "[package.app]");
  CHECK_HAS(lock1, "path = \"apps/app\"");
  CHECK_HAS(lock1, "workspace_member = true");
  CHECK_HAS(lock1, "[package.libb]");
  CHECK_HAS(lock1, "path = \"libs/libb\"");
  CHECK_HAS(lock1, "[package.ext]");
  CHECK_HAS(lock1, "path = \"../ext\"");
  CHECK_HAS(lock1, "dependencies = [\"ext\", \"libb\"]");
  /* external dependency has no workspace marker */
  CHECK_HAS(lock1, "[package.ext]");
  CHECK(strstr(lock1, "path = \"../ext\"\nworkspace_member") == NULL);

  RUN_CAPTURE(lang_pkg_lock(ws, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  free(out);
  free(err);
  char *lock2 = t_read_file(lockpath);
  CHECK(lock1 != NULL && lock2 != NULL && strcmp(lock1, lock2) == 0);
  free(lock2);

  /* lock check and tree from a workspace member use the workspace lock */
  char app[512];
  snprintf(app, sizeof(app), "%s/apps/app", ws);
  RUN_CAPTURE(lang_pkg_lock(app, 0), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "workspace, 2 members");
  free(out);
  free(err);
  RUN_CAPTURE(lang_pkg_tree(app, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"status\":\"current\"");
  free(out);
  free(err);

  /* vendor/offline/fetch include only external dependencies */
  char vout[256];
  snprintf(vout, sizeof(vout), "%s/vout", tmp);
  RUN_CAPTURE(lang_pkg_vendor(ws, vout), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "1 package");
  free(out);
  free(err);
  CHECK(t_exists(vout, "vendor/ext/lang.toml"));
  CHECK(!t_exists(vout, "vendor/app"));
  CHECK(!t_exists(vout, "vendor/libb"));
  char *vm = t_read_file(strcat(strcpy((char[512]){0}, vout),
                                "/vendor/lang-vendor.toml"));
  CHECK_HAS(vm, "[package.ext]");
  CHECK(vm != NULL && strstr(vm, "[package.app]") == NULL);
  free(vm);
  CHECK_EQ_INT(lang_pkg_vendor_verify(vout), 0);

  RUN_CAPTURE(lang_pkg_fetch(ws, 1, 1, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"fetched\":0");
  CHECK_HAS(out, "\"workspace\":");
  CHECK(out != NULL && strstr(out, "\"name\":\"ext\"") != NULL);
  free(out);
  free(err);
  CHECK(!t_exists(ws, ".lang"));

  RUN_CAPTURE(lang_pkg_fetch(ws, 0, 1, 0), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "fetched 1 path dependency");
  free(out);
  free(err);
  CHECK(t_exists(ws, ".lang/pkg/ext/lang.toml"));
  CHECK(!t_exists(ws, ".lang/pkg/app"));
  char *fm = t_read_file(
      strcat(strcpy((char[512]){0}, ws), "/.lang/pkg/fetch.toml"));
  CHECK_HAS(fm, "[package.ext]");
  CHECK(fm != NULL && strstr(fm, "[package.app]") == NULL);
  free(fm);

  RUN_CAPTURE(lang_pkg_fetch(app, 1, 1, 0), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "offline: 1 path dependency verified");
  free(out);
  free(err);

  /* member edit updates workspace lock; stale detection works */
  CHECK(t_write_file(ws, "libs/libb/src/lib.lore",
                     "pub fn x() -> i64 { return 9; }\n"));
  RUN_CAPTURE(lang_pkg_lock(ws, 0), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "out of date");
  free(out);
  free(err);
  RUN_CAPTURE(lang_pkg_update(app, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"workspace\":true");
  CHECK_HAS(out, "\"changed\":true");
  free(out);
  free(err);
  RUN_CAPTURE(lang_pkg_update(ws, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"changed\":false");
  free(out);
  free(err);
  free(lock1);

  /* add/remove from a member edits the member manifest and workspace lock */
  char libc[256];
  snprintf(libc, sizeof(libc), "%s/libc", tmp);
  CHECK(t_mkdir_p(libc));
  CHECK(t_write_file(libc, "lang.toml",
                     "name = \"libc\"\nversion = \"0.4.0\"\n"));
  CHECK(t_write_file(libc, "src/lib.lore", "pub fn c() -> i64 { return 4; }\n"));
  RUN_CAPTURE(lang_pkg_add(app, "libc", "../../../libc", NULL, NULL, NULL, 1),
              out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"workspace\":true");
  CHECK_HAS(out, "\"path\":\"../../../libc\"");
  free(out);
  free(err);
  char *man = t_read_file(
      strcat(strcpy((char[512]){0}, app), "/lang.toml"));
  CHECK_HAS(man, "libc = { path = \"../../../libc\" }");
  free(man);
  char *lock3 = t_read_file(lockpath);
  CHECK_HAS(lock3, "[package.libc]");
  free(lock3);
  RUN_CAPTURE(lang_pkg_remove(app, "libc", 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"workspace\":true");
  free(out);
  free(err);
  char *lock4 = t_read_file(lockpath);
  CHECK(lock4 != NULL && strstr(lock4, "[package.libc]") == NULL);
  free(lock4);

  (void)t_rm_rf(tmp);
}

static void test_workspace_errors_and_root_package(void) {
  char tmp[128] = "/tmp/lang_pkg_ws_err_XXXXXX";
  t_make_tmp(tmp);
  char *out = NULL;
  char *err = NULL;
  int rc = 0;

  /* duplicate member names */
  char dup[256];
  snprintf(dup, sizeof(dup), "%s/dup", tmp);
  CHECK(t_mkdir_p(dup));
  CHECK(t_write_file(dup, "lang.toml",
                     "[workspace]\nmembers = [\"a\", \"b\"]\n"));
  CHECK(t_write_file(dup, "a/lang.toml",
                     "name = \"same\"\nversion = \"0.1.0\"\n"));
  CHECK(t_write_file(dup, "b/lang.toml",
                     "name = \"same\"\nversion = \"0.2.0\"\n"));
  RUN_CAPTURE(lang_pkg_lock(dup, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "duplicate package name");
  free(out);
  free(err);

  /* glob with no packages */
  char nomatch[256];
  snprintf(nomatch, sizeof(nomatch), "%s/nomatch", tmp);
  CHECK(t_mkdir_p(nomatch));
  CHECK(t_write_file(nomatch, "lang.toml",
                     "[workspace]\nmembers = [\"crates/*\"]\n"));
  RUN_CAPTURE(lang_pkg_tree(nomatch, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "matched no packages");
  free(out);
  free(err);

  /* explicit member missing manifest */
  char missing[256];
  snprintf(missing, sizeof(missing), "%s/missing", tmp);
  CHECK(t_mkdir_p(missing));
  CHECK(t_write_file(missing, "lang.toml",
                     "[workspace]\nmembers = [\"pkg\"]\n"));
  CHECK(t_mkdir_p(strcat(strcpy((char[512]){0}, missing), "/pkg")));
  RUN_CAPTURE(lang_pkg_tree(missing, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "missing lang.toml");
  free(out);
  free(err);

  /* nested workspace and symlink policy conflict */
  char nested[256];
  snprintf(nested, sizeof(nested), "%s/nested", tmp);
  CHECK(t_mkdir_p(nested));
  CHECK(t_write_file(nested, "lang.toml",
                     "[workspace]\nmembers = [\"pkg\"]\n"));
  CHECK(t_write_file(nested, "pkg/lang.toml",
                     "name = \"inner\"\nversion = \"0.1.0\"\n"
                     "[workspace]\nmembers = [\"x\"]\n"));
  RUN_CAPTURE(lang_pkg_tree(nested, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "nested workspace");
  free(out);
  free(err);

  char policy[256];
  snprintf(policy, sizeof(policy), "%s/policy", tmp);
  CHECK(t_mkdir_p(policy));
  CHECK(t_write_file(policy, "lang.toml",
                     "[workspace]\nmembers = [\"pkg\"]\n"
                     "symlink_policy = \"reject\"\n"));
  CHECK(t_write_file(policy, "pkg/lang.toml",
                     "name = \"pol\"\nversion = \"0.1.0\"\n"
                     "symlink_policy = \"follow\"\n"));
  RUN_CAPTURE(lang_pkg_tree(policy, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "conflicts with workspace root policy");
  free(out);
  free(err);

  /* missing workspace member dependency */
  char wdep[256];
  snprintf(wdep, sizeof(wdep), "%s/wdep", tmp);
  CHECK(t_mkdir_p(wdep));
  CHECK(t_write_file(wdep, "lang.toml",
                     "[workspace]\nmembers = [\"app\"]\n"));
  CHECK(t_write_file(wdep, "app/lang.toml",
                     "name = \"app\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\nnope = { workspace = true }\n"));
  RUN_CAPTURE(lang_pkg_lock(wdep, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "workspace member not found");
  free(out);
  free(err);

  /* workspace root package is a member entry with path "." */
  char rooted[256];
  snprintf(rooted, sizeof(rooted), "%s/rooted", tmp);
  CHECK(t_mkdir_p(rooted));
  CHECK(t_write_file(rooted, "lang.toml",
                     "[package]\nname = \"rootpkg\"\nversion = \"1.0.0\"\n"
                     "entry = \"src/mod_00.lore\"\n"
                     "[workspace]\nmembers = [\"lib\"]\n"
                     "[dependencies]\nlib = { workspace = true }\n"));
  CHECK(t_write_file(rooted, "src/mod_00.lore", "fn main() -> i32 { return 0; }\n"));
  CHECK(t_write_file(rooted, "lib/lang.toml",
                     "name = \"lib\"\nversion = \"0.2.0\"\n"));
  CHECK(t_write_file(rooted, "lib/src/lib.lore", "pub fn f() -> i64 { return 1; }\n"));
  RUN_CAPTURE(lang_pkg_tree(rooted, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"members\":[\"rootpkg\",\"lib\"]");
  CHECK_HAS(out, "\"package\":{\"name\":\"rootpkg\"");
  free(out);
  free(err);
  RUN_CAPTURE(lang_pkg_lock(rooted, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  free(out);
  free(err);
  char *lock = t_read_file(
      strcat(strcpy((char[512]){0}, rooted), "/lang.lock"));
  CHECK_HAS(lock, "[package.rootpkg]");
  CHECK_HAS(lock, "path = \".\"");
  CHECK_HAS(lock, "[package.lib]");
  CHECK_HAS(lock, "path = \"lib\"");
  free(lock);

  (void)t_rm_rf(tmp);
}

static void test_symlink_policy_modes(void) {
  char tmp[128] = "/tmp/lang_pkg_link_unit_XXXXXX";
  t_make_tmp(tmp);
  char app[256], lib[256], secret[256];
  snprintf(app, sizeof(app), "%s/app", tmp);
  snprintf(lib, sizeof(lib), "%s/lib", tmp);
  snprintf(secret, sizeof(secret), "%s/secret.lore", tmp);
  CHECK(t_mkdir_p(app) && t_mkdir_p(lib));
  CHECK(t_write_file(tmp, "secret.lore", "pub fn secret() -> i64 { return 9; }\n"));
  CHECK(t_write_file(app, "lang.toml",
                     "[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                     "symlink_policy = \"follow\"\n"
                     "[dependencies]\nlib = { path = \"../lib\" }\n"));
  CHECK(t_write_file(app, "src/mod_00.lore", "fn main() -> i32 { return 0; }\n"));
  CHECK(t_write_file(lib, "lang.toml",
                     "name = \"lib\"\nversion = \"0.2.0\"\n"));
  CHECK(t_write_file(lib, "src/real.lore", "pub fn x() -> i64 { return 1; }\n"));
  CHECK(t_write_file(lib, "src/sub/extra.lore", "pub fn y() -> i64 { return 2; }\n"));
  char linkpath[1024];
  snprintf(linkpath, sizeof(linkpath), "%s/src/alias.lore", lib);
  CHECK(symlink("real.lore", linkpath) == 0);
  char dirlink[1024];
  snprintf(dirlink, sizeof(dirlink), "%s/src/subalias", lib);
  CHECK(symlink("sub", dirlink) == 0);

  char *out = NULL;
  char *err = NULL;
  int rc = 0;

  /* follow policy allows in-tree symlinks deterministically */
  RUN_CAPTURE(lang_pkg_lock(app, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  free(out);
  free(err);
  char *lockpath = strcat(strcpy((char[512]){0}, app), "/lang.lock");
  char *lock1 = t_read_file(lockpath);
  CHECK(lock1 != NULL);
  RUN_CAPTURE(lang_pkg_lock(app, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  free(out);
  free(err);
  char *lock2 = t_read_file(lockpath);
  CHECK(lock2 != NULL && strcmp(lock1, lock2) == 0);
  free(lock2);

  RUN_CAPTURE(lang_pkg_tree(app, 1), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  CHECK_HAS(out, "\"symlink_policy\":\"follow\"");
  free(out);
  free(err);

  char vout[256];
  snprintf(vout, sizeof(vout), "%s/vout", tmp);
  RUN_CAPTURE(lang_pkg_vendor(app, vout), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  free(out);
  free(err);
  CHECK(t_exists(vout, "vendor/lib/src/alias.lore"));
  CHECK(t_exists(vout, "vendor/lib/src/subalias/extra.lore"));
  CHECK(!t_is_symlink(vout, "vendor/lib/src/alias.lore"));
  CHECK(!t_is_symlink(vout, "vendor/lib/src/subalias"));
  CHECK_EQ_INT(lang_pkg_vendor_verify(vout), 0);

  /* fetch with follow materializes the followed tree */
  RUN_CAPTURE(lang_pkg_fetch(app, 0, 1, 0), out, err, rc);
  CHECK_EQ_INT(rc, 0);
  free(out);
  free(err);
  CHECK(t_exists(app, ".lang/pkg/lib/src/alias.lore"));
  CHECK(!t_is_symlink(app, ".lang/pkg/lib/src/alias.lore"));

  /* fail closed on symlink escaping the package root */
  char esc[1024];
  snprintf(esc, sizeof(esc), "%s/src/escape.lore", lib);
  CHECK(symlink(secret, esc) == 0);
  RUN_CAPTURE(lang_pkg_lock(app, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "escapes package tree");
  free(out);
  free(err);
  CHECK(unlink(esc) == 0);

  /* fail closed on symlink directory cycles */
  char cyc[1024];
  snprintf(cyc, sizeof(cyc), "%s/src/loop", lib);
  CHECK(symlink("..", cyc) == 0);
  RUN_CAPTURE(lang_pkg_lock(app, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "cycle");
  free(out);
  free(err);
  CHECK(unlink(cyc) == 0);

  /* default reject fails closed even when the dependency sets follow */
  CHECK(t_write_file(lib, "lang.toml",
                     "name = \"lib\"\nversion = \"0.2.0\"\n"
                     "symlink_policy = \"follow\"\n"));
  CHECK(t_write_file(app, "lang.toml",
                     "[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                     "[dependencies]\nlib = { path = \"../lib\" }\n"));
  RUN_CAPTURE(lang_pkg_lock(app, 1), out, err, rc);
  CHECK_EQ_INT(rc, 1);
  CHECK_HAS(err, "symlinks are not supported");
  free(out);
  free(err);

  free(lock1);
  (void)t_rm_rf(tmp);
}

int main(void) {
  test_manifest_workspace_and_rich_deps();
  test_workspace_graph_lock_vendor_and_detection();
  test_workspace_errors_and_root_package();
  test_symlink_policy_modes();
  printf("test_pkg_workspace: %d checks, %d failures\n", g_checks,
         g_failures);
  return g_failures == 0 ? 0 : 1;
}
