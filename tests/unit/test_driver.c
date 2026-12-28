/* Standalone unit tests for the incremental multi-file driver.
 *
 * Build (from lang/):
 *   cc -std=c11 -pthread -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
 *      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
 *      -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 \
 *      -fno-common -Werror=implicit-function-declaration -Werror \
 *      tests/unit/test_driver.c src/driver/driver.c src/frontend/<all>.c \
 *      src/store/store.c src/store/sha256.c -o /tmp/driver_test
 */
#include "driver/driver.h"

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
static int run_capture(const char *path, int json, char **out, char **err) {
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
  int rc = lang_check_path(path, json);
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

int main(void) {
  make_tmpdir();
  test_single_file();
  test_single_file_imports();
  test_package_chain();
  test_missing_import();
  test_import_cycle();
  test_incremental();
  test_manifest_errors();
  test_reopen_persistence();
  test_readonly_store_fallback();
  test_ownership_single();
  test_ownership_package_and_fix();
  test_ownership_merge_and_order();
  test_dependency_package();
  printf("test_driver: %d checks, %d failures (tmp %s)\n", g_checks, g_failures,
         g_tmp);
  return g_failures == 0 ? 0 : 1;
}
