/* Standalone unit tests for the incremental multi-file driver.
 *
 * Build (from lang/):
 *   cc -std=c11 -pthread -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_driver.c src/driver/driver.c src/frontend/<all>.c \
 *      src/store/store.c src/store/sha256.c src/query/qe.c -o /tmp/driver_test
 */
#include "driver/driver.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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

#define CHECK_EQ_U64(got, want)                                               \
  do {                                                                        \
    uint64_t g_ = (uint64_t)(got);                                            \
    uint64_t w_ = (uint64_t)(want);                                           \
    g_checks++;                                                               \
    if (g_ != w_) {                                                           \
      g_failures++;                                                           \
      fprintf(stderr, "FAIL %s:%d: got %llu, want %llu\n", __FILE__,          \
              __LINE__, (unsigned long long)g_, (unsigned long long)w_);      \
    }                                                                         \
  } while (0)

static char g_tmp[PATH_MAX];

static void make_tmpdir(void) {
  char tmpl[] = "/tmp/lang_driver_test_XXXXXX";
  char *d = mkdtemp(tmpl);
  if (d == NULL) {
    fprintf(stderr, "mkdtemp failed: %s\n", strerror(errno));
    exit(2);
  }
  (void)snprintf(g_tmp, sizeof(g_tmp), "%s", d);
}

static void join_path(char *buf, size_t cap, const char *root,
                      const char *rel) {
  int n = snprintf(buf, cap, "%s/%s", root, rel);
  if (n < 0 || (size_t)n >= cap) {
    fprintf(stderr, "path too long\n");
    exit(2);
  }
}

static void mkdir_parents(const char *full) {
  char tmp[PATH_MAX];
  (void)snprintf(tmp, sizeof(tmp), "%s", full);
  for (char *p = tmp + 1; *p != '\0'; p++) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        /* ignore */
      }
      *p = '/';
    }
  }
}

static void write_rel(const char *root, const char *rel, const char *content) {
  char full[PATH_MAX];
  join_path(full, sizeof(full), root, rel);
  mkdir_parents(full);
  FILE *f = fopen(full, "wb");
  if (f == NULL) {
    fprintf(stderr, "cannot write %s: %s\n", full, strerror(errno));
    exit(2);
  }
  size_t n = strlen(content);
  if (n > 0 && fwrite(content, 1, n, f) != n) {
    fprintf(stderr, "write failed %s\n", full);
    exit(2);
  }
  fclose(f);
}

static char *read_fd_all(int fd) {
  if (lseek(fd, 0, SEEK_SET) < 0) {
    return NULL;
  }
  size_t cap = 1024;
  size_t len = 0;
  char *buf = (char *)malloc(cap);
  if (buf == NULL) {
    return NULL;
  }
  for (;;) {
    if (len + 512 > cap) {
      cap *= 2;
      char *nb = (char *)realloc(buf, cap);
      if (nb == NULL) {
        free(buf);
        return NULL;
      }
      buf = nb;
    }
    ssize_t n = read(fd, buf + len, cap - len - 1);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(buf);
      return NULL;
    }
    if (n == 0) {
      break;
    }
    len += (size_t)n;
  }
  buf[len] = '\0';
  return buf;
}

/* Run lang_check_path capturing stdout and stderr. Caller frees *out and
 * *err. */
static int run_capture_jobs(const char *path, int json, unsigned jobs,
                            char **out, char **err) {
  fflush(stdout);
  fflush(stderr);
  int saved_out = dup(STDOUT_FILENO);
  int saved_err = dup(STDERR_FILENO);
  char tmpl_o[] = "/tmp/lang_driver_out_XXXXXX";
  char tmpl_e[] = "/tmp/lang_driver_err_XXXXXX";
  int fo = mkstemp(tmpl_o);
  int fe = mkstemp(tmpl_e);
  if (fo < 0 || fe < 0 || saved_out < 0 || saved_err < 0) {
    fprintf(stderr, "capture setup failed\n");
    exit(2);
  }
  (void)unlink(tmpl_o);
  (void)unlink(tmpl_e);
  (void)dup2(fo, STDOUT_FILENO);
  (void)dup2(fe, STDERR_FILENO);
  int rc = lang_check_path_jobs(path, json, jobs);
  fflush(stdout);
  fflush(stderr);
  (void)dup2(saved_out, STDOUT_FILENO);
  (void)dup2(saved_err, STDERR_FILENO);
  close(saved_out);
  close(saved_err);
  *out = read_fd_all(fo);
  *err = read_fd_all(fe);
  close(fo);
  close(fe);
  if (*out == NULL) {
    *out = strdup("");
  }
  if (*err == NULL) {
    *err = strdup("");
  }
  return rc;
}

static int run_capture(const char *path, int json, char **out, char **err) {
  return run_capture_jobs(path, json, 1u, out, err);
}

static int contains(const char *hay, const char *needle) {
  return hay != NULL && strstr(hay, needle) != NULL;
}

static int count_substr(const char *hay, const char *needle) {
  if (hay == NULL || needle == NULL || needle[0] == '\0') {
    return 0;
  }
  int n = 0;
  const char *p = hay;
  while ((p = strstr(p, needle)) != NULL) {
    n++;
    p += strlen(needle);
  }
  return n;
}

static long json_line_after(const char *from) {
  if (from == NULL) {
    return -1;
  }
  const char *p = strstr(from, "\"line\":");
  if (p == NULL) {
    return -1;
  }
  p += strlen("\"line\":");
  return strtol(p, NULL, 10);
}

static void test_single_file(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "single");
  write_rel(root, "ok.lore", "fn main() -> i32 { return 0; }\n");
  char file[PATH_MAX];
  join_path(file, sizeof(file), root, "ok.lore");

  lang_driver_reset();
  LangDriverStats s0 = lang_driver_stats();
  CHECK_EQ_U64(s0.files_total, 0);
  CHECK_EQ_U64(s0.files_checked, 0);
  CHECK_EQ_U64(s0.files_cached, 0);

  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(file, 0, &out, &err);
  CHECK(rc == 0);
  CHECK(strcmp(out, "") == 0);
  CHECK(strcmp(err, "") == 0);
  free(out);
  free(err);
  LangDriverStats s1 = lang_driver_stats();
  CHECK_EQ_U64(s1.files_total, 1);
  CHECK_EQ_U64(s1.files_checked, 1);
  CHECK_EQ_U64(s1.files_cached, 0);
  CHECK_EQ_U64(s1.modules, 1);

  rc = run_capture(file, 0, &out, &err);
  CHECK(rc == 0);
  free(out);
  free(err);
  LangDriverStats s2 = lang_driver_stats();
  CHECK_EQ_U64(s2.files_total, 1);
  CHECK_EQ_U64(s2.files_checked, 0);
  CHECK_EQ_U64(s2.files_cached, 1);

  /* type error on a single file, JSON shape */
  write_rel(root, "bad.lore", "fn f() -> i32 { return \"no\"; }\n");
  char bad[PATH_MAX];
  join_path(bad, sizeof(bad), root, "bad.lore");
  rc = run_capture(bad, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"schema_version\":1"));
  CHECK(contains(out, "\"ok\":false"));
  CHECK(contains(out, "\"files_total\":1"));
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":0"));
  CHECK(contains(out, "\"code\":\"E0200\""));
  CHECK(contains(out, "\"message\":"));
  CHECK(contains(out, "\"file\":"));
  CHECK(contains(out, "bad.lore"));
  CHECK(contains(out, "\"line\":1"));
  CHECK(contains(out, "\"column\":"));
  CHECK(contains(out, "\"end_line\":"));
  CHECK(contains(out, "\"end_column\":"));
  CHECK(contains(out, "\"severity\":\"error\""));
  free(out);
  free(err);

  /* human diagnostics: stderr only, with summary line when failing */
  rc = run_capture(bad, 0, &out, &err);
  CHECK(rc == 1);
  CHECK(strcmp(out, "") == 0);
  CHECK(contains(err, "error:"));
  CHECK(contains(err, "E0200"));
  CHECK(contains(err, "check failed"));
  free(out);
  free(err);

  /* missing path is an I/O error */
  char nope[PATH_MAX];
  join_path(nope, sizeof(nope), root, "nope.lore");
  rc = run_capture(nope, 0, &out, &err);
  CHECK(rc == 2);
  free(out);
  free(err);
}

static void test_single_file_imports(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "single_imports");
  write_rel(root, "helper.lore", "pub fn helper() -> i32 { return 7; }\n");
  write_rel(root, "main.lore",
            "import helper;\n"
            "fn main() -> i32 { return helper::helper(); }\n");
  char mainp[PATH_MAX];
  join_path(mainp, sizeof(mainp), root, "main.lore");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(mainp, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"ok\":true"));
  CHECK(contains(out, "\"files_total\":2"));
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"diagnostics\":[]"));
  free(out);
  free(err);
  LangDriverStats s = lang_driver_stats();
  CHECK_EQ_U64(s.files_total, 2);
  CHECK_EQ_U64(s.files_checked, 2);
  CHECK_EQ_U64(s.imports_resolved, 1);

  /* imported module bodies are checked */
  write_rel(root, "badlib.lore",
            "pub fn helper() -> i32 { return \"no\"; }\n");
  write_rel(root, "use_bad.lore",
            "import badlib;\n"
            "fn main() -> i32 { return badlib::helper(); }\n");
  char usebad[PATH_MAX];
  join_path(usebad, sizeof(usebad), root, "use_bad.lore");
  lang_driver_reset();
  rc = run_capture(usebad, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"ok\":false"));
  CHECK(contains(out, "\"code\":\"E0200\""));
  CHECK(contains(out, "badlib.lore"));
  free(out);
  free(err);

  /* missing import on a single file */
  write_rel(root, "missing.lore",
            "import nope::thing;\n"
            "fn main() -> i32 { return 0; }\n");
  char missing[PATH_MAX];
  join_path(missing, sizeof(missing), root, "missing.lore");
  lang_driver_reset();
  rc = run_capture(missing, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0341\""));
  CHECK(contains(out, "cannot resolve import"));
  free(out);
  free(err);

  /* cycle on a single-file root */
  write_rel(root, "ca.lore",
            "import cb;\nfn main() -> i32 { return 0; }\n");
  write_rel(root, "cb.lore",
            "import ca;\nfn helper() -> i32 { return 1; }\n");
  char ca[PATH_MAX];
  join_path(ca, sizeof(ca), root, "ca.lore");
  lang_driver_reset();
  rc = run_capture(ca, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0340\""));
  CHECK(contains(out, "import cycle"));
  free(out);
  free(err);
}

static void test_package_chain(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_chain");
  write_rel(root, "lang.toml",
            "schema_version = 1\n"
            "name = \"chain\"\n"
            "version = \"0.1.0\"\n"
            "entry = \"src/mod_00.lore\"\n");
  write_rel(root, "src/mod_00.lore",
            "import a::b;\nfn main() -> i32 { return 0; }\n");
  write_rel(root, "src/a/b.lore", "pub fn helper() -> u64 { return 1; }\n");
  write_rel(root, "src/c.lore", "fn extra() -> u64 { return 2; }\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"ok\":true"));
  CHECK(contains(out, "\"files_total\":3"));
  CHECK(contains(out, "\"files_checked\":3"));
  CHECK(contains(out, "\"files_cached\":0"));
  CHECK(contains(out, "\"diagnostics\":[]"));
  free(out);
  free(err);
  LangDriverStats s1 = lang_driver_stats();
  CHECK_EQ_U64(s1.files_total, 3);
  CHECK_EQ_U64(s1.files_checked, 3);
  CHECK_EQ_U64(s1.files_cached, 0);
  CHECK_EQ_U64(s1.modules, 3);
  CHECK_EQ_U64(s1.imports_resolved, 1);

  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":3"));
  free(out);
  free(err);

  /* directory of .lore files without manifest */
  char plain[PATH_MAX];
  join_path(plain, sizeof(plain), g_tmp, "plain_dir");
  write_rel(plain, "x.lore", "fn x() -> i32 { return 1; }\n");
  write_rel(plain, "y.lore", "fn y() -> i32 { return 2; }\n");
  lang_driver_reset();
  rc = run_capture(plain, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_total\":2"));
  CHECK(contains(out, "\"files_checked\":2"));
  free(out);
  free(err);
}

static void test_missing_import(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_missing");
  write_rel(root, "lang.toml",
            "name = \"miss\"\nversion = \"0.1.0\"\n"
            "entry = \"src/main.lore\"\n");
  write_rel(root, "src/main.lore", "import nope::thing;\nfn main() -> i32 { return 0; }\n");
  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"ok\":false"));
  CHECK(contains(out, "\"code\":\"E0341\""));
  CHECK(contains(out, "cannot resolve import"));
  CHECK(contains(out, "nope::thing"));
  CHECK(contains(out, "main.lore"));
  free(out);
  free(err);

  rc = run_capture(root, 0, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(err, "E0341"));
  free(out);
  free(err);
}

static void test_import_cycle(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_cycle");
  write_rel(root, "lang.toml",
            "name = \"cyc\"\nversion = \"0.1.0\"\n"
            "entry = \"src/a.lore\"\n");
  write_rel(root, "src/a.lore", "import b;\nfn a() -> i32 { return 1; }\n");
  write_rel(root, "src/b.lore", "import a;\nfn b() -> i32 { return 2; }\n");
  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0340\""));
  CHECK(contains(out, "import cycle"));
  free(out);
  free(err);

  /* self-import is also a cycle */
  char self[PATH_MAX];
  join_path(self, sizeof(self), g_tmp, "pkg_self_cycle");
  write_rel(self, "lang.toml",
            "name = \"self\"\nversion = \"0.1.0\"\n"
            "entry = \"src/a.lore\"\n");
  write_rel(self, "src/a.lore", "import a;\nfn a() -> i32 { return 1; }\n");
  rc = run_capture(self, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0340\""));
  free(out);
  free(err);
}

static void test_incremental(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_inc");
  write_rel(root, "lang.toml",
            "schema_version = 1\nname = \"inc\"\nversion = \"0.1.0\"\n"
            "entry = \"src/a.lore\"\n");
  write_rel(root, "src/a.lore",
            "pub fn helper() -> u64 { return 1; }\n");
  write_rel(root, "src/b.lore",
            "import a;\npub fn mid() -> u64 { return 2; }\n");
  write_rel(root, "src/c.lore",
            "import b;\npub fn top() -> u64 { return 3; }\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_total\":3"));
  CHECK(contains(out, "\"files_checked\":3"));
  CHECK(contains(out, "\"files_cached\":0"));
  free(out);
  free(err);

  /* no-op rerun: 0 checked, all cached */
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":3"));
  free(out);
  free(err);

  /* body-only edit of leaf: only leaf rechecked, dependents cached */
  write_rel(root, "src/a.lore",
            "pub fn helper() -> u64 { return 11; }\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":2"));
  free(out);
  free(err);

  /* signature edit of leaf: leaf and direct dependent rechecked; c keeps
   * its cache because b's public interface is unchanged (early cutoff). */
  write_rel(root, "src/a.lore",
            "pub fn helper(x: u64) -> u64 { return x; }\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"files_cached\":1"));
  free(out);
  free(err);

  /* error introduced in dependent propagates in diagnostics */
  write_rel(root, "src/b.lore",
            "import a;\npub fn mid() -> u64 { return true; }\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0200\""));
  CHECK(contains(out, "b.lore"));
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":2"));
  free(out);
  free(err);
}

static void test_derive_interface_invalidation(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_derive_iface");
  write_rel(root, "lang.toml",
            "schema_version = 1\nname = \"derive_iface\"\nversion = "
            "\"0.1.0\"\nentry = \"src/main.lore\"\n");
  write_rel(root, "src/main.lore",
            "import a;\nfn main() -> i32 { return 0; }\n");
  write_rel(root, "src/a.lore", "pub struct P { x: i32 }\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":2"));
  free(out);
  free(err);

  /* Adding a derive changes the public interface even though the fields are
   * unchanged, so the importer is invalidated and rechecked. */
  write_rel(root, "src/a.lore", "@derive(Eq)\npub struct P { x: i32 }\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"files_cached\":0"));
  free(out);
  free(err);

  /* Stable derive content is cached again and adding Copy also invalidates. */
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_cached\":2"));
  free(out);
  free(err);
  write_rel(root, "src/a.lore", "@derive(Copy, Eq)\npub struct P { x: i32 }\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"files_cached\":0"));
  free(out);
  free(err);
}

static void test_manifest_errors(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_bad_manifest");
  write_rel(root, "src/main.lore", "fn main() -> i32 { return 0; }\n");
  write_rel(root, "lang.toml",
            "name = \"bad\"\nthis is not a manifest line\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"ok\":false"));
  CHECK(contains(out, "\"code\":\"E0001\""));
  CHECK(contains(out, "lang.toml"));
  free(out);
  free(err);

  rc = run_capture(root, 0, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(err, "lang.toml"));
  CHECK(contains(err, "E0001"));
  free(out);
  free(err);

  /* bad schema version */
  write_rel(root, "lang.toml",
            "schema_version = 99\nname = \"bad\"\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "schema_version"));
  free(out);
  free(err);

  /* malformed entry quote */
  write_rel(root, "lang.toml", "name = \"unterminated\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0001\""));
  free(out);
  free(err);
}

static void test_reopen_persistence(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_reopen");
  write_rel(root, "lang.toml",
            "name = \"reopen\"\nversion = \"0.1.0\"\n"
            "entry = \"src/main.lore\"\n");
  write_rel(root, "src/main.lore",
            "import util;\nfn main() -> i32 { return 0; }\n");
  write_rel(root, "src/util.lore", "pub fn u() -> u64 { return 9; }\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"files_cached\":0"));
  free(out);
  free(err);

  /* drop all in-memory state; next run must reload from .lang/store */
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":2"));
  free(out);
  free(err);

  /* reopening after reset and editing one file still invalidates one */
  lang_driver_reset();
  write_rel(root, "src/util.lore",
            "pub fn u() -> u64 { return 10; }\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":1"));
  free(out);
  free(err);
}

static void test_readonly_store_fallback(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_ro");
  write_rel(root, "lang.toml",
            "name = \"ro\"\nversion = \"0.1.0\"\n"
            "entry = \"src/main.lore\"\n");
  write_rel(root, "src/main.lore", "fn main() -> i32 { return 0; }\n");
  /* Make .lang a regular file so the store directory cannot be created. */
  write_rel(root, ".lang", "not a directory\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":0"));
  free(out);
  free(err);

  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":1"));
  free(out);
  free(err);
}

static void test_ownership_single(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "own_single");
  write_rel(root, "move_bad.lore",
            "struct P { x: i32 }\n"
            "fn take(move p: P) {}\n"
            "fn bad(p: P) {\n"
            "    take(move p);\n"
            "    P q = p;\n"
            "}\n");
  write_rel(root, "move_ok.lore",
            "struct P { x: i32 }\n"
            "fn take(move p: P) {}\n"
            "fn good(p: P) {\n"
            "    take(move p);\n"
            "}\n");
  char bad[PATH_MAX];
  char ok[PATH_MAX];
  join_path(bad, sizeof(bad), root, "move_bad.lore");
  join_path(ok, sizeof(ok), root, "move_ok.lore");

  /* single file with a move error -> exit 1, E0301 in JSON */
  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(bad, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"ok\":false"));
  CHECK(contains(out, "\"code\":\"E0301\""));
  CHECK(contains(out, "\"files_total\":1"));
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":0"));
  CHECK(contains(out, "\"file\":"));
  CHECK(contains(out, "move_bad.lore"));
  CHECK(contains(out, "\"severity\":\"error\""));
  CHECK(contains(out, "\"diagnostics\":[{\"code\":"));
  free(out);
  free(err);
  LangDriverStats sb = lang_driver_stats();
  CHECK_EQ_U64(sb.files_checked, 1);
  CHECK_EQ_U64(sb.files_cached, 0);

  /* second run: cached payload still reports E0301 without rechecking */
  rc = run_capture(bad, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0301\""));
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":1"));
  free(out);
  free(err);
  LangDriverStats sb2 = lang_driver_stats();
  CHECK_EQ_U64(sb2.files_checked, 0);
  CHECK_EQ_U64(sb2.files_cached, 1);

  /* human rendering includes caret line */
  rc = run_capture(bad, 0, &out, &err);
  CHECK(rc == 1);
  CHECK(strcmp(out, "") == 0);
  CHECK(contains(err, "E0301"));
  CHECK(contains(err, "^"));
  CHECK(contains(err, "check failed"));
  free(out);
  free(err);

  /* valid ownership file passes and is cached */
  lang_driver_reset();
  rc = run_capture(ok, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"ok\":true"));
  CHECK(contains(out, "\"diagnostics\":[]"));
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":0"));
  free(out);
  free(err);
  rc = run_capture(ok, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":1"));
  free(out);
  free(err);
}

static void test_ownership_package_and_fix(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "own_pkg");
  write_rel(root, "lang.toml",
            "schema_version = 1\nname = \"ownpkg\"\nversion = \"0.1.0\"\n"
            "entry = \"src/a.lore\"\n");
  write_rel(root, "src/a.lore",
            "struct P { x: i32 }\n"
            "fn take(move p: P) {}\n"
            "fn a(p: P) {\n"
            "    take(move p);\n"
            "}\n");
  write_rel(root, "src/b.lore",
            "struct P { x: i32 }\n"
            "fn take(move p: P) {}\n"
            "fn b(p: P) {\n"
            "    take(move p);\n"
            "    P q = p;\n"
            "}\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"ok\":false"));
  CHECK(contains(out, "\"files_total\":2"));
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"files_cached\":0"));
  CHECK(contains(out, "\"code\":\"E0301\""));
  CHECK(count_substr(out, "\"code\":\"E0301\"") == 1);
  const char *own = strstr(out, "\"code\":\"E0301\"");
  const char *bfile = strstr(own != NULL ? own : "", "b.lore");
  CHECK(bfile != NULL);
  CHECK(strstr(own != NULL ? own : "", "a.lore") == NULL ||
        (bfile != NULL && strstr(own != NULL ? own : "", "a.lore") > bfile));
  free(out);
  free(err);

  /* unchanged run: fully cached, ownership diagnostics retained */
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":2"));
  CHECK(contains(out, "\"code\":\"E0301\""));
  free(out);
  free(err);

  /* edit b to fix ownership error: only b rechecked, diag gone */
  write_rel(root, "src/b.lore",
            "struct P { x: i32 }\n"
            "fn take(move p: P) {}\n"
            "fn b(p: P) {\n"
            "    take(move p);\n"
            "}\n");
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"ok\":true"));
  CHECK(contains(out, "\"diagnostics\":[]"));
  CHECK(!contains(out, "E0301"));
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":1"));
  free(out);
  free(err);

  /* and then cached again */
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":2"));
  free(out);
  free(err);
}

static void test_ownership_merge_and_order(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "own_merge");
  write_rel(root, "lang.toml",
            "schema_version = 1\nname = \"ownmerge\"\nversion = \"0.1.0\"\n"
            "entry = \"src/a.lore\"\n");
  /* frontend error in a.lore, two ownership errors in b.lore */
  write_rel(root, "src/a.lore", "fn a() -> i32 { return \"no\"; }\n");
  write_rel(root, "src/b.lore",
            "struct P { x: i32 }\n"
            "fn take(move p: P) {}\n"
            "fn b1(p: P) {\n"
            "    take(move p);\n"
            "    P q = p;\n"
            "}\n"
            "fn b2(p: P) {\n"
            "    take(move p);\n"
            "    P r = p;\n"
            "}\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0200\""));
  CHECK(contains(out, "\"code\":\"E0301\""));
  CHECK(contains(out, "a.lore"));
  CHECK(contains(out, "b.lore"));
  CHECK(count_substr(out, "\"code\":\"E0301\"") == 2);
  /* sorted by file: a.lore E0200 before b.lore E0301 */
  const char *pa = strstr(out, "a.lore");
  const char *pb = strstr(out, "\"code\":\"E0301\"");
  CHECK(pa != NULL && pb != NULL && pa < pb);
  /* sorted by line within b.lore: first E0301 line < second */
  const char *e1 = strstr(out, "\"code\":\"E0301\"");
  const char *e2 = e1 != NULL ? strstr(e1 + 1, "\"code\":\"E0301\"") : NULL;
  long l1 = json_line_after(e1);
  long l2 = json_line_after(e2);
  CHECK(l1 > 0);
  CHECK(l2 > l1);
  free(out);
  free(err);

  /* determinism: reset and rerun produces identical diagnostics ordering */
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  const char *f1 = strstr(out, "\"code\":\"E0200\"");
  const char *f2 = strstr(out, "\"code\":\"E0301\"");
  CHECK(f1 != NULL && f2 != NULL && f1 < f2);
  free(out);
  free(err);
}

static void test_dependency_package(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "corpus");
  write_rel(root, "pkg_0000/lang.toml",
            "name = \"pkg_0000\"\nversion = \"0.1.0\"\n"
            "entry = \"src/mod_00.lore\"\n");
  write_rel(root, "pkg_0000/src/mod_00.lore",
            "fn f_0_0(x: u64) -> u64 { return x * 3; }\n");
  write_rel(root, "pkg_0001/lang.toml",
            "name = \"pkg_0001\"\nversion = \"0.1.0\"\n"
            "entry = \"src/mod_00.lore\"\n\n"
            "[dependencies]\n"
            "pkg_0000 = { path = \"../pkg_0000\" }\n");
  write_rel(root, "pkg_0001/src/mod_00.lore",
            "import pkg_0000;\nfn f_1_0(x: u64) -> u64 { return x + 1; }\n");

  char pkg[PATH_MAX];
  join_path(pkg, sizeof(pkg), root, "pkg_0001");
  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(pkg, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_total\":2"));
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"files_cached\":0"));
  free(out);
  free(err);
  LangDriverStats s = lang_driver_stats();
  CHECK_EQ_U64(s.imports_resolved, 1);

  /* dependency body edit does not invalidate importer (iface unchanged) */
  write_rel(root, "pkg_0000/src/mod_00.lore",
            "fn f_0_0(x: u64) -> u64 { return x * 5; }\n");
  rc = run_capture(pkg, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":1"));
  free(out);
  free(err);
}

/* Module privacy and import-system coverage:
 * expect-error: E0371 (private declarations/types/imports)
 * expect-error: E0341 (missing self/super/alias imports)
 * expect-error: E0340 (self:: / super:: cycles)
 */
static int check_file_rc(const char *path, int want_rc, const char *want,
                         const char *desc) {
  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture(path, 1, &out, &err);
  int ok = (rc == want_rc);
  if (want != NULL) {
    ok = ok && out != NULL && strstr(out, want) != NULL;
  }
  if (!ok) {
    fprintf(stderr,
            "FAIL module test %s: rc=%d want=%d want_substr=%s out=%s err=%s\n",
            desc, rc, want_rc, want != NULL ? want : "(null)",
            out != NULL ? out : "(null)", err != NULL ? err : "(null)");
    g_failures++;
  }
  g_checks++;
  free(out);
  free(err);
  return ok;
}

static void test_module_privacy_and_imports(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "module_privacy");
  write_rel(root, "util.lore",
            "pub fn double(x: i32) -> i32 { return x * 2; }\n"
            "fn secret() -> i32 { return 9; }\n"
            "pub fn visible() -> i32 { return 5; }\n"
            "pub struct Point { x: i32, y: i32 }\n"
            "struct Hidden { z: i32 }\n");
  write_rel(root, "other.lore",
            "pub fn value() -> i32 { return 3; }\n");
  char path[PATH_MAX];

  /* Qualified and aliased public imports work; private items are accessible
   * only inside their defining module. */
  write_rel(root, "ok_main.lore",
            "import util;\n"
            "import util as u;\n"
            "fn main() -> i32 {\n"
            "  util::Point p = u::Point(3, 4);\n"
            "  return util::double(p.x) + u::visible();\n"
            "}\n");
  join_path(path, sizeof(path), root, "ok_main.lore");
  check_file_rc(path, 0, "\"ok\":true", "qualified+alias public import");

  write_rel(root, "priv_fn.lore",
            "import util;\n"
            "fn main() -> i32 { return util::secret(); }\n");
  join_path(path, sizeof(path), root, "priv_fn.lore");
  check_file_rc(path, 1, "E0371", "private function reference");
  check_file_rc(path, 1, "is private in module 'util'",
                "private function message");

  write_rel(root, "priv_type.lore",
            "import util;\n"
            "fn main() -> i32 { util::Hidden h = util::Hidden(1); return 0; }\n");
  join_path(path, sizeof(path), root, "priv_type.lore");
  check_file_rc(path, 1, "E0371", "private type reference");

  write_rel(root, "priv_wild_fn.lore",
            "import util::*;\n"
            "fn main() -> i32 { return secret(); }\n");
  join_path(path, sizeof(path), root, "priv_wild_fn.lore");
  check_file_rc(path, 1, "E0371", "private wildcard function");

  write_rel(root, "priv_wild_type.lore",
            "import util::*;\n"
            "fn main() -> i32 { Hidden h = Hidden(1); return 0; }\n");
  join_path(path, sizeof(path), root, "priv_wild_type.lore");
  check_file_rc(path, 1, "E0371", "private wildcard type");

  /* Wildcard imports bring public names into unqualified scope; public struct
   * fields remain accessible through the public type. */
  write_rel(root, "ok_wild.lore",
            "import util::*;\n"
            "fn main() -> i32 {\n"
            "  Point p = Point(1, 2);\n"
            "  return double(p.x) + visible() + p.y;\n"
            "}\n");
  join_path(path, sizeof(path), root, "ok_wild.lore");
  check_file_rc(path, 0, "\"ok\":true", "wildcard public import");

  /* Alias collision diagnostics. */
  write_rel(root, "alias_collision.lore",
            "import util as x;\n"
            "import other as x;\n"
            "fn main() -> i32 { return 0; }\n");
  join_path(path, sizeof(path), root, "alias_collision.lore");
  check_file_rc(path, 1, "E0100", "alias collision");
  check_file_rc(path, 1, "import alias 'x' collides", "alias collision msg");

  write_rel(root, "alias_local_collision.lore",
            "import util as main;\n"
            "fn main() -> i32 { return 0; }\n");
  join_path(path, sizeof(path), root, "alias_local_collision.lore");
  check_file_rc(path, 1, "E0100", "alias collides with declaration");

  write_rel(root, "clash_a.lore", "pub fn clash() -> i32 { return 1; }\n");
  write_rel(root, "clash_b.lore", "pub fn clash() -> i32 { return 2; }\n");
  write_rel(root, "wild_collision.lore",
            "import clash_a::*;\n"
            "import clash_b::*;\n"
            "fn main() -> i32 { return clash(); }\n");
  join_path(path, sizeof(path), root, "wild_collision.lore");
  check_file_rc(path, 1, "E0100", "wildcard collision");
  check_file_rc(path, 1, "ambiguous between multiple imports",
                "wildcard collision msg");

  /* Local declarations shadow wildcard imports. */
  write_rel(root, "wild_shadow.lore",
            "import util::*;\n"
            "fn double(x: i32) -> i32 { return x + 1; }\n"
            "fn main() -> i32 { return double(2); }\n");
  join_path(path, sizeof(path), root, "wild_shadow.lore");
  check_file_rc(path, 0, "\"ok\":true", "local shadows wildcard");

  /* self:: imports resolve relative to the importing file directory. */
  write_rel(root, "self_import.lore",
            "import self::util;\n"
            "fn main() -> i32 { return util::double(4); }\n");
  join_path(path, sizeof(path), root, "self_import.lore");
  check_file_rc(path, 0, "\"ok\":true", "self:: import");

  write_rel(root, "self_missing.lore",
            "import self::nope;\n"
            "fn main() -> i32 { return 0; }\n");
  join_path(path, sizeof(path), root, "self_missing.lore");
  check_file_rc(path, 1, "E0341", "missing self:: import");

  write_rel(root, "self_cycle.lore",
            "import self;\n"
            "fn main() -> i32 { return 0; }\n");
  join_path(path, sizeof(path), root, "self_cycle.lore");
  check_file_rc(path, 1, "E0340", "self import cycle");

  /* super:: imports resolve relative to the parent directory. */
  write_rel(root, "shared.lore", "pub fn shared_value() -> i32 { return 7; }\n");
  write_rel(root, "lib/child.lore",
            "import super::shared;\n"
            "pub fn call() -> i32 { return shared::shared_value(); }\n");
  write_rel(root, "super_main.lore",
            "import lib::child;\n"
            "fn main() -> i32 { return child::call(); }\n");
  join_path(path, sizeof(path), root, "super_main.lore");
  check_file_rc(path, 0, "\"ok\":true", "super:: import");

  write_rel(root, "lib/child_missing.lore",
            "import super::nope;\n"
            "pub fn call() -> i32 { return 0; }\n");
  join_path(path, sizeof(path), root, "lib/child_missing.lore");
  check_file_rc(path, 1, "E0341", "missing super:: import");

  /* Re-exports: pub import namespace, pub import wildcard, and pub use. */
  write_rel(root, "mid_ns.lore", "pub import util;\n");
  write_rel(root, "main_reexp_ns.lore",
            "import mid_ns;\n"
            "fn main() -> i32 { return mid_ns::util::double(2); }\n");
  join_path(path, sizeof(path), root, "main_reexp_ns.lore");
  check_file_rc(path, 0, "\"ok\":true", "pub import namespace re-export");

  write_rel(root, "mid_wild.lore", "pub use util::*;\n");
  write_rel(root, "main_reexp_wild.lore",
            "import mid_wild;\n"
            "fn main() -> i32 {\n"
            "  mid_wild::Point p = mid_wild::Point(1, 2);\n"
            "  return mid_wild::double(p.x) + mid_wild::visible();\n"
            "}\n");
  join_path(path, sizeof(path), root, "main_reexp_wild.lore");
  check_file_rc(path, 0, "\"ok\":true", "pub use wildcard re-export");

  write_rel(root, "mid_alias.lore", "pub import util as ut;\n");
  write_rel(root, "main_reexp_alias.lore",
            "import mid_alias;\n"
            "fn main() -> i32 { return mid_alias::ut::double(2); }\n");
  join_path(path, sizeof(path), root, "main_reexp_alias.lore");
  check_file_rc(path, 0, "\"ok\":true", "pub import alias re-export");

  /* A private import in a module is not visible to its importers. */
  write_rel(root, "mid_priv.lore", "import util;\n");
  write_rel(root, "main_priv_import.lore",
            "import mid_priv;\n"
            "fn main() -> i32 { return mid_priv::util::double(2); }\n");
  join_path(path, sizeof(path), root, "main_priv_import.lore");
  check_file_rc(path, 1, "E0371", "private import alias");

  /* Public interfaces must not expose private types (functions, fields). */
  write_rel(root, "leaky.lore",
            "struct Secret { v: i32 }\n"
            "pub fn leak() -> Secret { return Secret(1); }\n");
  write_rel(root, "main_leaky.lore",
            "import leaky;\n"
            "fn main() -> i32 { return 0; }\n");
  join_path(path, sizeof(path), root, "main_leaky.lore");
  check_file_rc(path, 1, "E0371", "public fn leaks private type");

  write_rel(root, "leaky_field.lore",
            "struct Hidden { v: i32 }\n"
            "pub struct Exposed { h: Hidden }\n");
  write_rel(root, "main_leaky_field.lore",
            "import leaky_field;\n"
            "fn main() -> i32 { return 0; }\n");
  join_path(path, sizeof(path), root, "main_leaky_field.lore");
  check_file_rc(path, 1, "E0371", "public field leaks private type");

  /* Single-file check also rejects public interfaces exposing private types. */
  write_rel(root, "leak_single.lore",
            "struct Hidden { z: i32 }\n"
            "pub fn leak() -> Hidden { return Hidden(1); }\n");
  join_path(path, sizeof(path), root, "leak_single.lore");
  check_file_rc(path, 1, "E0371", "single-file public interface leak");

  /* Re-export collision diagnostics. */
  write_rel(root, "bad_reexp.lore",
            "pub import util;\n"
            "pub import other as util;\n");
  write_rel(root, "main_bad_reexp.lore",
            "import bad_reexp;\n"
            "fn main() -> i32 { return 0; }\n");
  join_path(path, sizeof(path), root, "main_bad_reexp.lore");
  check_file_rc(path, 1, "E0100", "re-export namespace collision");
}


static void test_query_engine_integration(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_query");
  write_rel(root, "lang.toml",
            "schema_version = 1\nname = \"query\"\nversion = \"0.1.0\"\n"
            "entry = \"src/a.lore\"\n");
  write_rel(root, "src/a.lore",
            "pub fn helper() -> u64 { return 1; }\n");
  write_rel(root, "src/b.lore",
            "import a;\npub fn mid() -> u64 { return 2; }\n");
  write_rel(root, "src/c.lore",
            "import b;\npub fn top() -> u64 { return 3; }\n");
  write_rel(root, "src/d.lore", "fn d() -> u64 { return 4; }\n");
  write_rel(root, "src/e.lore", "fn e() -> u64 { return 5; }\n");
  write_rel(root, "src/f.lore", "fn f() -> u64 { return 6; }\n");

  lang_driver_reset();
  char *out = NULL;
  char *err = NULL;
  int rc = run_capture_jobs(root, 1, 1u, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_total\":6"));
  CHECK(contains(out, "\"files_checked\":6"));
  CHECK(contains(out, "\"files_cached\":0"));
  LangDriverStats s = lang_driver_stats();
  CHECK_EQ_U64(s.query_recomputed, 6);
  CHECK_EQ_U64(s.query_hits, 0);
  CHECK_EQ_U64(s.query_early_cutoffs, 0);
  CHECK_EQ_U64(s.query_threads, 1);
  CHECK_EQ_U64(s.parse_threads, 1);
  CHECK_EQ_U64(s.parse_waves, 1);
  CHECK_EQ_U64(s.parse_modules, 6);
  CHECK_EQ_U64(s.parse_parallel_modules, 0);
  free(out);
  free(err);

  /* Warm no-op: query memo validates all roots with zero bodies run. */
  rc = run_capture_jobs(root, 1, 1u, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":6"));
  s = lang_driver_stats();
  CHECK_EQ_U64(s.query_recomputed, 0);
  CHECK_EQ_U64(s.query_hits, 6);
  CHECK_EQ_U64(s.query_early_cutoffs, 0);
  CHECK_EQ_U64(s.parse_modules, 0);
  CHECK_EQ_U64(s.parse_waves, 0);
  CHECK_EQ_U64(s.parse_parallel_modules, 0);
  free(out);
  free(err);

  /* Leaf body edit: interface unchanged -> leaf recomputes with early cutoff,
   * dependents validate as hits. */
  write_rel(root, "src/a.lore",
            "pub fn helper() -> u64 { return 11; }\n");
  rc = run_capture_jobs(root, 1, 1u, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":5"));
  s = lang_driver_stats();
  CHECK_EQ_U64(s.query_recomputed, 1);
  CHECK_EQ_U64(s.query_hits, 5);
  CHECK_EQ_U64(s.query_early_cutoffs, 1);
  CHECK_EQ_U64(s.parse_modules, 1);
  CHECK_EQ_U64(s.parse_waves, 1);
  CHECK_EQ_U64(s.parse_parallel_modules, 0);
  free(out);
  free(err);

  /* Leaf signature edit: leaf and direct dependent recompute; the dependent's
   * public interface is unchanged, cutting off c and unrelated modules. */
  write_rel(root, "src/a.lore",
            "pub fn helper(x: u64) -> u64 { return x; }\n");
  rc = run_capture_jobs(root, 1, 1u, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"files_cached\":4"));
  s = lang_driver_stats();
  CHECK_EQ_U64(s.query_recomputed, 2);
  CHECK_EQ_U64(s.query_hits, 4);
  CHECK_EQ_U64(s.query_early_cutoffs, 1);
  free(out);
  free(err);

  /* Independent module edit invalidates only that module. */
  write_rel(root, "src/d.lore", "fn d() -> u64 { return 40; }\n");
  rc = run_capture_jobs(root, 1, 1u, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":5"));
  s = lang_driver_stats();
  CHECK_EQ_U64(s.query_recomputed, 1);
  CHECK_EQ_U64(s.query_hits, 5);
  CHECK_EQ_U64(s.query_early_cutoffs, 1);
  free(out);
  free(err);

  /* Parallel workers produce identical clean output and query counts across
   * repeated runs and worker counts, with no cancellation. */
  const unsigned worker_counts[5] = {1u, 2u, 3u, 4u, 8u};
  char *ref_json = NULL;
  LangDriverStats ref_stats;
  memset(&ref_stats, 0, sizeof(ref_stats));
  for (int wi = 0; wi < 5; wi++) {
    char dir[PATH_MAX];
    char name[64];
    (void)snprintf(name, sizeof(name), "pkg_query_par_%u", worker_counts[wi]);
    join_path(dir, sizeof(dir), g_tmp, name);
    write_rel(dir, "lang.toml",
              "schema_version = 1\nname = \"qpar\"\nversion = \"0.1.0\"\n"
              "entry = \"src/main.lore\"\n");
    write_rel(dir, "src/main.lore",
              "import m0;\nfn main() -> i32 { return 0; }\n");
    for (int m = 0; m < 6; m++) {
      char rel[64];
      (void)snprintf(rel, sizeof(rel), "src/m%d.lore", m);
      char src[160];
      (void)snprintf(src, sizeof(src),
                     "pub fn f%d(x: u64) -> u64 { return x + %d; }\n", m, m);
      write_rel(dir, rel, src);
    }
    lang_driver_reset();
    out = NULL;
    err = NULL;
    rc = run_capture_jobs(dir, 1, worker_counts[wi], &out, &err);
    CHECK(rc == 0);
    LangDriverStats sw = lang_driver_stats();
    if (wi == 0) {
      ref_json = out;
      ref_stats = sw;
    } else {
      CHECK(ref_json != NULL && out != NULL &&
            strcmp(ref_json, out) == 0);
      CHECK_EQ_U64(ref_stats.files_checked, sw.files_checked);
      CHECK_EQ_U64(ref_stats.files_cached, sw.files_cached);
      CHECK_EQ_U64(ref_stats.query_recomputed, sw.query_recomputed);
      CHECK_EQ_U64(ref_stats.query_hits, sw.query_hits);
      CHECK_EQ_U64(ref_stats.query_early_cutoffs, sw.query_early_cutoffs);
      free(out);
    }
    CHECK_EQ_U64(sw.query_threads, (uint64_t)worker_counts[wi]);
    CHECK_EQ_U64(sw.query_cancelled, 0);
    CHECK_EQ_U64(sw.query_help_waits, 0);
    CHECK_EQ_U64(sw.query_help_tasks, 0);
    free(err);
  }
  free(ref_json);
  out = NULL;
  err = NULL;
  /* Fresh-process cold runs repeat identically with work stealing enabled. */
  for (int rep = 0; rep < 3; rep++) {
    char repdir[PATH_MAX];
    char repname[64];
    (void)snprintf(repname, sizeof(repname), "pkg_query_rep%d", rep);
    join_path(repdir, sizeof(repdir), g_tmp, repname);
    write_rel(repdir, "lang.toml",
              "schema_version = 1\nname = \"qrep\"\nversion = \"0.1.0\"\n"
              "entry = \"src/main.lore\"\n");
    write_rel(repdir, "src/main.lore",
              "import a;\nimport b;\nfn main() -> i32 { return 0; }\n");
    write_rel(repdir, "src/a.lore", "pub fn a() -> i32 { return 1; }\n");
    write_rel(repdir, "src/b.lore", "pub fn b() -> i32 { return 2; }\n");
    char *out4 = NULL;
    char *err4 = NULL;
    lang_driver_reset();
    int rc4 = run_capture_jobs(repdir, 1, 4u, &out4, &err4);
    CHECK(rc4 == 0);
    LangDriverStats sr = lang_driver_stats();
    CHECK_EQ_U64(sr.query_recomputed, 3);
    CHECK_EQ_U64(sr.query_cancelled, 0);
    CHECK_EQ_U64(sr.parse_threads, 4);
    CHECK(contains(out4, "\"files_checked\":3"));
    free(out4);
    free(err4);
  }
  out = NULL;
  err = NULL;

  /* Parallel error diagnostics remain deterministic and sorted. */
  char perr[PATH_MAX];
  join_path(perr, sizeof(perr), g_tmp, "pkg_query_perr");
  write_rel(perr, "lang.toml",
            "schema_version = 1\nname = \"qerr\"\nversion = \"0.1.0\"\n"
            "entry = \"src/e1.lore\"\n");
  write_rel(perr, "src/e1.lore", "fn e1() -> i32 { return \"no\"; }\n");
  write_rel(perr, "src/e2.lore", "fn e2() -> i32 { return true; }\n");
  write_rel(perr, "src/e3.lore", "fn e3() -> i32 { return 1; }\n");
  LangDriverStats se1;
  memset(&se1, 0, sizeof(se1));
  char *err_json = NULL;
  lang_driver_set_no_cache(1);
  for (int wi = 0; wi < 2; wi++) {
    lang_driver_reset();
    out = NULL;
    err = NULL;
    rc = run_capture_jobs(perr, 1, wi == 0 ? 1u : 4u, &out, &err);
    CHECK(rc == 1);
    CHECK(contains(out, "\"code\":\"E0200\""));
    const char *p1 = strstr(out, "e1.lore");
    const char *p2 = strstr(out, "e2.lore");
    CHECK(p1 != NULL && p2 != NULL && p1 < p2);
    CHECK(strstr(p1 != NULL ? p1 : "", "e1.lore") != NULL);
    s = lang_driver_stats();
    CHECK_EQ_U64(s.files_total, 3);
    CHECK_EQ_U64(s.files_checked, 3);
    CHECK_EQ_U64(s.query_recomputed, 3);
    CHECK_EQ_U64(s.query_cancelled, 0);
    if (wi == 0) {
      err_json = out;
      se1 = s;
    } else {
      CHECK(err_json != NULL && strcmp(err_json, out) == 0);
      CHECK_EQ_U64(se1.query_recomputed, s.query_recomputed);
      CHECK_EQ_U64(se1.query_hits, s.query_hits);
      free(out);
    }
    free(err);
  }
  lang_driver_set_no_cache(0);
  free(err_json);

  /* Import cycles still report E0340 under parallel query scheduling. */
  char cyc[PATH_MAX];
  join_path(cyc, sizeof(cyc), g_tmp, "pkg_query_cycle");
  write_rel(cyc, "lang.toml",
            "schema_version = 1\nname = \"qcyc\"\nversion = \"0.1.0\"\n"
            "entry = \"src/a.lore\"\n");
  write_rel(cyc, "src/a.lore",
            "import b;\nfn a() -> i32 { return 1; }\n");
  write_rel(cyc, "src/b.lore",
            "import a;\nfn b() -> i32 { return 2; }\n");
  lang_driver_reset();
  rc = run_capture_jobs(cyc, 1, 4u, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "\"code\":\"E0340\""));
  CHECK(contains(out, "import cycle"));
  free(out);
  free(err);
}

static void test_loader_parallel_parse(void) {
  char d1[PATH_MAX];
  char d2[PATH_MAX];
  join_path(d1, sizeof(d1), g_tmp, "loader_par_a");
  join_path(d2, sizeof(d2), g_tmp, "loader_par_b");
  const char *dirs[2] = {d1, d2};
  for (int i = 0; i < 2; i++) {
    write_rel(dirs[i], "leaf.lore", "pub fn leaf() -> i32 { return 3; }\n");
    write_rel(dirs[i], "a.lore",
              "import leaf;\npub fn a() -> i32 { return leaf::leaf() + 1; }\n");
    write_rel(dirs[i], "b.lore",
              "import leaf;\npub fn b() -> i32 { return leaf::leaf() + 2; }\n");
    write_rel(dirs[i], "mid.lore",
              "import a;\nimport b;\n"
              "pub fn mid() -> i32 { return a::a() + b::b(); }\n");
    write_rel(dirs[i], "main.lore",
              "import mid;\n"
              "fn main() -> i32 { return mid::mid(); }\n");
  }
  char m1[PATH_MAX];
  char m2[PATH_MAX];
  join_path(m1, sizeof(m1), d1, "main.lore");
  join_path(m2, sizeof(m2), d2, "main.lore");
  char *out1 = NULL;
  char *out2 = NULL;
  char *err1 = NULL;
  char *err2 = NULL;
  lang_driver_reset();
  int rc1 = run_capture_jobs(m1, 1, 1u, &out1, &err1);
  lang_driver_reset();
  int rc2 = run_capture_jobs(m2, 1, 4u, &out2, &err2);
  CHECK(rc1 == 0);
  CHECK(rc2 == 0);
  CHECK(out1 != NULL && out2 != NULL && strcmp(out1, out2) == 0);
  CHECK(err1 != NULL && err2 != NULL && strcmp(err1, err2) == 0);
  free(out1);
  free(out2);
  free(err1);
  free(err2);

  /* Wide graph (> initial pre-parse table capacity) exercises table growth
   * while resolving root imports and a parallel parse wave. */
  char w1[PATH_MAX];
  char w2[PATH_MAX];
  join_path(w1, sizeof(w1), g_tmp, "loader_par_wide_a");
  join_path(w2, sizeof(w2), g_tmp, "loader_par_wide_b");
  const char *wdirs[2] = {w1, w2};
  for (int i = 0; i < 2; i++) {
    write_rel(wdirs[i], "base.lore",
              "pub fn base() -> i32 { return 1; }\n");
    char main_src[4096];
    size_t used = 0;
    for (int m = 0; m < 24; m++) {
      char rel[64];
      char decl[160];
      (void)snprintf(rel, sizeof(rel), "w%d.lore", m);
      (void)snprintf(decl, sizeof(decl),
                     "import base;\n"
                     "pub fn w%d() -> i32 { return base::base() + %d; }\n",
                     m, m);
      write_rel(wdirs[i], rel, decl);
      int n = snprintf(main_src + used, sizeof(main_src) - used,
                       "import w%d;\n", m);
      if (n > 0) {
        used += (size_t)n;
      }
    }
    int n = snprintf(main_src + used, sizeof(main_src) - used,
                     "fn main() -> i32 { return w23::w23(); }\n");
    if (n > 0) {
      used += (size_t)n;
    }
    write_rel(wdirs[i], "main.lore", main_src);
  }
  char wm1[PATH_MAX];
  char wm2[PATH_MAX];
  join_path(wm1, sizeof(wm1), w1, "main.lore");
  join_path(wm2, sizeof(wm2), w2, "main.lore");
  out1 = NULL;
  out2 = NULL;
  err1 = NULL;
  err2 = NULL;
  lang_driver_reset();
  int wrc1 = run_capture_jobs(wm1, 1, 1u, &out1, &err1);
  lang_driver_reset();
  int wrc2 = run_capture_jobs(wm2, 1, 4u, &out2, &err2);
  CHECK(wrc1 == 0 && wrc2 == 0);
  CHECK(out1 != NULL && out2 != NULL && strcmp(out1, out2) == 0);
  free(out1);
  free(out2);
  free(err1);
  free(err2);

  /* Parallel loader diagnostics (missing import and cycle) match jobs=1. */
  char errdir[PATH_MAX];
  join_path(errdir, sizeof(errdir), g_tmp, "loader_par_err");
  write_rel(errdir, "missing.lore",
            "import nope;\nfn main() -> i32 { return 0; }\n");
  char miss[PATH_MAX];
  join_path(miss, sizeof(miss), errdir, "missing.lore");
  out1 = NULL;
  out2 = NULL;
  err1 = NULL;
  err2 = NULL;
  lang_driver_reset();
  int mrc1 = run_capture_jobs(miss, 1, 1u, &out1, &err1);
  lang_driver_reset();
  int mrc2 = run_capture_jobs(miss, 1, 4u, &out2, &err2);
  CHECK(mrc1 == 1 && mrc2 == 1);
  CHECK(out1 != NULL && out2 != NULL && strcmp(out1, out2) == 0);
  CHECK(contains(out2, "E0341"));
  free(out1);
  free(out2);
  free(err1);
  free(err2);

  write_rel(errdir, "cyc_a.lore", "import cyc_b;\nfn ca() -> i32 { return 1; }\n");
  write_rel(errdir, "cyc_b.lore", "import cyc_a;\nfn cb() -> i32 { return 2; }\n");
  char cyc[PATH_MAX];
  join_path(cyc, sizeof(cyc), errdir, "cyc_a.lore");
  out1 = NULL;
  out2 = NULL;
  err1 = NULL;
  err2 = NULL;
  lang_driver_reset();
  int crc1 = run_capture_jobs(cyc, 1, 1u, &out1, &err1);
  lang_driver_reset();
  int crc2 = run_capture_jobs(cyc, 1, 4u, &out2, &err2);
  CHECK(crc1 == 1 && crc2 == 1);
  CHECK(out1 != NULL && out2 != NULL && strcmp(out1, out2) == 0);
  CHECK(contains(out2, "E0340"));
  free(out1);
  free(out2);
  free(err1);
  free(err2);
}

static void append_bytes(const char *path, const void *data, size_t len) {
  FILE *f = fopen(path, "ab");
  if (f == NULL) {
    fprintf(stderr, "cannot append %s: %s\n", path, strerror(errno));
    exit(2);
  }
  if (len > 0 && fwrite(data, 1, len, f) != len) {
    fprintf(stderr, "append failed %s\n", path);
    exit(2);
  }
  fclose(f);
}

static void test_store_index_recovery_and_budget(void) {
  char root[PATH_MAX];
  char idxpath[PATH_MAX];
  char *out = NULL;
  char *err = NULL;
  int rc;

  join_path(root, sizeof(root), g_tmp, "pkg_store_harden");
  write_rel(root, "lang.toml",
            "name = \"storeh\"\nversion = \"0.1.0\"\n"
            "entry = \"src/main.lore\"\n");
  write_rel(root, "src/main.lore",
            "import util;\nfn main() -> i32 { return 0; }\n");
  write_rel(root, "src/util.lore", "pub fn u() -> u64 { return 9; }\n");
  join_path(idxpath, sizeof(idxpath), root, ".lang/store/driver.idx");

  unsetenv("LANG_CACHE_MAX_BYTES");
  unsetenv("LANG_CACHE_MAX_GB");
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":2"));
  free(out);
  free(err);

  /* A torn trailing driver.idx fragment is ignored on load and trimmed
   * before the next append, keeping 72-byte entry alignment. */
  append_bytes(idxpath, "torn-fragment", 13u);
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_cached\":2"));
  free(out);
  free(err);

  write_rel(root, "src/util.lore", "pub fn u() -> u64 { return 10; }\n");
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":1"));
  CHECK(contains(out, "\"files_cached\":1"));
  free(out);
  free(err);
  {
    struct stat st;
    CHECK_EQ_U64(stat(idxpath, &st), 0);
    CHECK(st.st_size >= 8 && ((st.st_size - 8) % 72) == 0);
  }

  /* A bad driver.idx header is rejected loudly as a cache miss and rebuilt
   * on the next append; it never yields corrupt cached diagnostics. */
  {
    FILE *f = fopen(idxpath, "r+b");
    CHECK(f != NULL);
    if (f != NULL) {
      CHECK(fwrite("BAD!", 1, 4, f) == 4);
      fclose(f);
    }
  }
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":2"));
  CHECK(contains(out, "\"files_cached\":0"));
  free(out);
  free(err);
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  CHECK(contains(out, "\"files_checked\":0"));
  CHECK(contains(out, "\"files_cached\":2"));
  free(out);
  free(err);

  /* Malformed budget configuration fails loudly with E0001. */
  setenv("LANG_CACHE_MAX_GB", "1.2.3", 1);
  unsetenv("LANG_CACHE_MAX_BYTES");
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 1);
  CHECK(contains(out, "E0001"));
  CHECK(contains(out, "LANG_CACHE_MAX_GB"));
  free(out);
  free(err);
  unsetenv("LANG_CACHE_MAX_GB");

  /* Valid GB and byte budgets are accepted. */
  setenv("LANG_CACHE_MAX_GB", "0.000001", 1);
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  free(out);
  free(err);
  unsetenv("LANG_CACHE_MAX_GB");
  setenv("LANG_CACHE_MAX_BYTES", "1048576", 1);
  lang_driver_reset();
  rc = run_capture(root, 1, &out, &err);
  CHECK(rc == 0);
  free(out);
  free(err);
  unsetenv("LANG_CACHE_MAX_BYTES");
}


static int find_driver_graph_idx(const char *root, char *out, size_t cap) {
  char dir[PATH_MAX];
  join_path(dir, sizeof(dir), root, ".lang/store");
  DIR *d = opendir(dir);
  if (d == NULL) {
    return 0;
  }
  struct dirent *e;
  int found = 0;
  while ((e = readdir(d)) != NULL) {
    size_t n = strlen(e->d_name);
    if (strncmp(e->d_name, "qe-graph-", 9u) == 0 && n > 4u &&
        strcmp(e->d_name + n - 4u, ".idx") == 0) {
      int k = snprintf(out, cap, "%s/%s", dir, e->d_name);
      if (k > 0 && (size_t)k < cap) {
        found = 1;
        break;
      }
    }
  }
  closedir(d);
  return found;
}

static void test_query_graph_persistence_and_corruption(void) {
  char root[PATH_MAX];
  join_path(root, sizeof(root), g_tmp, "pkg_query_graph");
  write_rel(root, "lang.toml",
            "schema_version = 1\nname = \"qgraph\"\nversion = \"0.1.0\"\n"
            "entry = \"src/main.lore\"\n");
  write_rel(root, "src/main.lore",
            "import util;\nfn main() -> i32 { return 0; }\n");
  write_rel(root, "src/util.lore", "pub fn u() -> i32 { return 9; }\n");

  /* Cold run creates and persists the query node graph. */
  lang_driver_reset();
  char *cold = NULL;
  char *err = NULL;
  int rc = run_capture_jobs(root, 1, 1u, &cold, &err);
  CHECK(rc == 0);
  CHECK(contains(cold, "\"files_checked\":2"));
  LangDriverStats sc = lang_driver_stats();
  CHECK_EQ_U64(sc.query_recomputed, 2);
  CHECK_EQ_U64(sc.query_hits, 0);
  free(err);
  char graph[PATH_MAX];
  CHECK(find_driver_graph_idx(root, graph, sizeof(graph)));
  free(cold);

  /* Simulated process restart: reopen store/engine and validate persisted
   * node metadata as hits with no recomputation; output matches warm run. */
  lang_driver_reset();
  char *warm1 = NULL;
  err = NULL;
  rc = run_capture_jobs(root, 1, 1u, &warm1, &err);
  CHECK(rc == 0);
  CHECK(contains(warm1, "\"files_checked\":0"));
  CHECK(contains(warm1, "\"files_cached\":2"));
  LangDriverStats sw = lang_driver_stats();
  CHECK_EQ_U64(sw.query_recomputed, 0);
  CHECK_EQ_U64(sw.query_hits, 2);
  free(err);

  lang_driver_reset();
  char *warm2 = NULL;
  err = NULL;
  rc = run_capture_jobs(root, 1, 4u, &warm2, &err);
  CHECK(rc == 0);
  CHECK(warm1 != NULL && warm2 != NULL && strcmp(warm1, warm2) == 0);
  sw = lang_driver_stats();
  CHECK_EQ_U64(sw.query_recomputed, 0);
  CHECK_EQ_U64(sw.query_hits, 2);
  free(warm2);
  free(err);

  /* Body edit across restart: one module recomputes with early cutoff,
   * dependent validates as a hit, and the public outcome matches a cold run. */
  write_rel(root, "src/util.lore", "pub fn u() -> i32 { return 11; }\n");
  lang_driver_reset();
  rc = run_capture_jobs(root, 1, 1u, &warm2, &err);
  CHECK(rc == 0);
  CHECK(contains(warm2, "\"files_checked\":1"));
  CHECK(contains(warm2, "\"files_cached\":1"));
  sw = lang_driver_stats();
  CHECK_EQ_U64(sw.query_recomputed, 1);
  CHECK_EQ_U64(sw.query_hits, 1);
  CHECK_EQ_U64(sw.query_early_cutoffs, 1);
  free(warm2);
  free(err);

  /* Corrupt the persisted query graph index: load detects it, drops the
   * graph, recomputes bodies, and still emits the exact same cached outcome
   * (no stale diagnostics) then rewrites a valid graph for the next restart. */
  CHECK(find_driver_graph_idx(root, graph, sizeof(graph)));
  {
    FILE *f = fopen(graph, "wb");
    CHECK(f != NULL);
    if (f != NULL) {
      CHECK(fwrite("not a query graph", 1u, 17u, f) == 17u);
      fclose(f);
    }
  }
  lang_driver_reset();
  char *recovered = NULL;
  err = NULL;
  rc = run_capture_jobs(root, 1, 1u, &recovered, &err);
  CHECK(rc == 0);
  CHECK(contains(recovered, "\"files_checked\":0"));
  CHECK(contains(recovered, "\"files_cached\":2"));
  sw = lang_driver_stats();
  CHECK_EQ_U64(sw.query_recomputed, 2);
  CHECK_EQ_U64(sw.query_hits, 0);
  free(recovered);
  free(err);

  lang_driver_reset();
  char *after = NULL;
  err = NULL;
  rc = run_capture_jobs(root, 1, 1u, &after, &err);
  CHECK(rc == 0);
  CHECK(contains(after, "\"files_checked\":0"));
  CHECK(contains(after, "\"files_cached\":2"));
  sw = lang_driver_stats();
  CHECK_EQ_U64(sw.query_recomputed, 0);
  CHECK_EQ_U64(sw.query_hits, 2);
  free(after);
  free(err);

  /* Source edit after recovery must never reuse stale results. */
  write_rel(root, "src/util.lore", "pub fn u() -> i32 { return true; }\n");
  lang_driver_reset();
  char *bad = NULL;
  err = NULL;
  rc = run_capture_jobs(root, 1, 2u, &bad, &err);
  CHECK(rc == 1);
  CHECK(contains(bad, "\"code\":\"E0200\""));
  free(bad);
  free(err);

  free(warm1);
}

int main(void) {
  make_tmpdir();
  test_single_file();
  test_single_file_imports();
  test_package_chain();
  test_missing_import();
  test_import_cycle();
  test_incremental();
  test_derive_interface_invalidation();
  test_manifest_errors();
  test_reopen_persistence();
  test_readonly_store_fallback();
  test_ownership_single();
  test_ownership_package_and_fix();
  test_ownership_merge_and_order();
  test_dependency_package();
  test_module_privacy_and_imports();
  test_query_engine_integration();
  test_loader_parallel_parse();
  test_store_index_recovery_and_budget();
  test_query_graph_persistence_and_corruption();
  printf("test_driver: %d checks, %d failures (tmp %s)\n", g_checks, g_failures,
         g_tmp);
  return g_failures == 0 ? 0 : 1;
}
