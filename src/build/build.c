#define _POSIX_C_SOURCE 200809L

#include "build.h"
#include "link_pipeline.h"
#include "llvm_pipeline.h"

#include "../codegen/emit_llvm.h"
#include "../backend/direct_x64.h"
#include "../backend/arm64_direct.h"
#include "../backend/fast_dev.h"
#include "../backend/fast_arm64.h"
#include "../frontend/frontend.h"
#include "../frontend/loader.h"
#include "../ir/ir.h"
#include "../ir/layout.h"
#include "../ir/min_size.h"
#include "../ir/optimize.h"
#include "../ir/verify.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

/* ---------------------------------------------------------------------- */
/* Diagnostics and output stream helpers                                  */
/* ---------------------------------------------------------------------- */

/* Flush stdout and verify the stream is healthy. Returns 0 on success and
 * 2 after printing an I/O diagnostic to stderr. */
static int check_stdout(const char *what) {
  int saved = 0;
  if (fflush(stdout) != 0) {
    saved = errno != 0 ? errno : EIO;
  } else if (ferror(stdout)) {
    saved = errno != 0 ? errno : EIO;
  }
  if (saved != 0) {
    fprintf(stderr, "lang: error: failed to write %s to stdout: %s\n", what,
            strerror(saved));
    errno = saved;
    return 2;
  }
  return 0;
}

static int print_diag(const LangDiag *diag, const char *src, size_t len,
                      int json) {
  if (json) {
    lang_diag_render_json(stdout, diag);
    return check_stdout("diagnostic");
  }
  lang_diag_render_human(stderr, diag, src, len);
  return 0;
}

static int print_issues(const LangIrIssueList *issues, const char *path,
                        int json) {
  FILE *out = json ? stdout : stderr;
  lang_ir_issues_print(out, issues, path, json);
  if (json) {
    return check_stdout("issue report");
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Source reading and IR compilation                                      */
/* ---------------------------------------------------------------------- */

static int read_whole_file(const char *path, char **out_buf,
                           size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  int saved = 0;
  if (fseek(f, 0, SEEK_END) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    saved = EFBIG;
    (void)fclose(f);
    errno = saved;
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    saved = errno != 0 ? errno : ENOMEM;
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  size_t got = 0;
  if (len > 0) {
    got = fread(buf, 1, len, f);
  }
  if (got != len || ferror(f)) {
    saved = errno != 0 ? errno : EIO;
    free(buf);
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  if (fclose(f) != 0) {
    saved = errno != 0 ? errno : EIO;
    free(buf);
    errno = saved;
    return -1;
  }
  buf[len] = '\0';
  *out_buf = buf;
  *out_len = len;
  return 0;
}

/* Parse, inject builtins, type-check, lower, verify and optionally optimize.
 * On success returns 0 and sets *out_ir (caller frees with
 * lang_ir_module_free). */
static int compile_to_ir_opts(const char *path, int opt_level, int json,
                              int min_size, LangIrModule **out_ir) {
  if (out_ir != NULL) {
    *out_ir = NULL;
  }
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file\n");
    return 2;
  }
  char *src = NULL;
  size_t src_len = 0;
  int rr = read_whole_file(path, &src, &src_len);
  if (rr == -2) {
    LangDiag diag;
    lang_diag_init(&diag);
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 2;
    (void)lang_diag_set(&diag, "E0001", path, sp,
                        "file exceeds maximum size (256 MiB)");
    int drc = print_diag(&diag, NULL, 0, json);
    return drc != 0 ? drc : 1;
  }
  if (rr != 0) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(saved));
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  if (lang_program_load_source(path, src, src_len, &prog, &diag) != 0) {
    int drc = print_diag(&diag, src, src_len, json);
    free(src);
    return drc != 0 ? drc : 1;
  }
  LangModule *mod = lang_program_module(prog);
  if (lang_ir_inject_builtins(mod) != 0) {
    LangDiag oom;
    lang_diag_init(&oom);
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 2;
    (void)lang_diag_set(&oom, "E0000", path, sp,
                        "out of memory preparing builtins");
    int drc = print_diag(&oom, src, src_len, json);
    lang_program_free(prog);
    free(src);
    return drc != 0 ? drc : 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    int drc = print_diag(&diag, src, src_len, json);
    lang_program_free(prog);
    free(src);
    return drc != 0 ? drc : 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_module(mod, src, src_len, &irm, &issues) != 0) {
    int drc = print_issues(&issues, path, json);
    lang_ir_issues_free(&issues);
    lang_program_free(prog);
    free(src);
    return drc != 0 ? drc : 1;
  }
  lang_program_free(prog);
  free(src);
  lang_ir_issues_free(&issues);
  lang_ir_module_set_source_path(irm, path);
  lang_ir_issues_init(&issues);
  if (lang_ir_get_layout_mode() != LANG_IR_LAYOUT_DECL) {
    if (lang_ir_layout_module(irm, lang_ir_get_layout_mode(), &issues,
                              NULL) != 0) {
      int drc = print_issues(&issues, path, json);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return drc != 0 ? drc : 1;
    }
  }
  if (lang_ir_verify_module(irm, &issues) != 0) {
    int drc = print_issues(&issues, path, json);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return drc != 0 ? drc : 1;
  }
  if (opt_level >= 1) {
    if (lang_ir_optimize_module(irm, opt_level, &issues) != 0) {
      int drc = print_issues(&issues, path, json);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return drc != 0 ? drc : 1;
    }
  }
  if (min_size) {
    if (lang_ir_min_size_module(irm, NULL, &issues) != 0) {
      int drc = print_issues(&issues, path, json);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return drc != 0 ? drc : 1;
    }
  }
  lang_ir_issues_free(&issues);
  *out_ir = irm;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Path equality and atomic file installation                             */
/* ---------------------------------------------------------------------- */

static char *canonical_target_path(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return NULL;
  }
  char *rp = realpath(path, NULL);
  if (rp != NULL) {
    return rp;
  }
  if (errno != ENOENT && errno != ENOTDIR) {
    return NULL;
  }
  const char *slash = strrchr(path, '/');
  char *dir = NULL;
  const char *base = path;
  if (slash == NULL) {
    dir = strdup(".");
    base = path;
  } else if (slash == path) {
    dir = strdup("/");
    base = slash + 1;
  } else {
    size_t n = (size_t)(slash - path);
    dir = (char *)malloc(n + 1u);
    if (dir != NULL) {
      memcpy(dir, path, n);
      dir[n] = '\0';
    }
    base = slash + 1;
  }
  if (dir == NULL) {
    return NULL;
  }
  char *rdir = realpath(dir, NULL);
  free(dir);
  if (rdir == NULL) {
    return NULL;
  }
  size_t dl = strlen(rdir);
  size_t bl = strlen(base);
  size_t total = dl + 1u + bl + 1u;
  char *out = (char *)malloc(total);
  if (out == NULL) {
    free(rdir);
    return NULL;
  }
  memcpy(out, rdir, dl);
  size_t pos = dl;
  if (pos == 0u || out[pos - 1u] != '/') {
    out[pos++] = '/';
  }
  memcpy(out + pos, base, bl);
  out[pos + bl] = '\0';
  free(rdir);
  return out;
}

int lang_paths_refer_to_same_file(const char *a, const char *b) {
  if (a == NULL || b == NULL || a[0] == '\0' || b[0] == '\0') {
    return 0;
  }
  if (strcmp(a, b) == 0) {
    return 1;
  }
  struct stat sa;
  struct stat sb;
  int ha = stat(a, &sa) == 0;
  int hb = stat(b, &sb) == 0;
  if (ha && hb && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino) {
    return 1;
  }
  char *ca = canonical_target_path(a);
  char *cb = canonical_target_path(b);
  int same = ca != NULL && cb != NULL && strcmp(ca, cb) == 0;
  free(ca);
  free(cb);
  return same;
}

static int reject_same_path(const char *in_path, const char *out_path) {
  if (out_path == NULL) {
    return 0;
  }
  if (!lang_paths_refer_to_same_file(in_path, out_path)) {
    return 0;
  }
  fprintf(stderr,
          "lang: error: refusing to overwrite input '%s' with output '%s' "
          "(input and output must be distinct files)\n",
          in_path, out_path);
  return 2;
}

static int parent_dir_dup(const char *path, char **out_dir) {
  const char *slash = strrchr(path, '/');
  if (slash == NULL) {
    *out_dir = strdup(".");
  } else if (slash == path) {
    *out_dir = strdup("/");
  } else {
    size_t n = (size_t)(slash - path);
    *out_dir = (char *)malloc(n + 1u);
    if (*out_dir != NULL) {
      memcpy(*out_dir, path, n);
      (*out_dir)[n] = '\0';
    }
  }
  return *out_dir == NULL ? -1 : 0;
}

static int sync_file_fd(int fd) {
  if (fsync(fd) == 0) {
    return 0;
  }
  if (errno == EINVAL || errno == EROFS || errno == ENOTSUP) {
    return 0;
  }
  return -1;
}

static int fsync_parent_directory(const char *path) {
  char *dir = NULL;
  if (parent_dir_dup(path, &dir) != 0) {
    errno = ENOMEM;
    return -1;
  }
  int fd = open(dir, O_RDONLY | O_DIRECTORY);
  if (fd < 0) {
    int saved = errno;
    free(dir);
    errno = saved;
    return -1;
  }
  int rc = 0;
  int saved = 0;
  if (fsync(fd) != 0) {
    if (errno != EINVAL && errno != EROFS && errno != ENOTSUP) {
      saved = errno;
      rc = -1;
    }
  }
  if (close(fd) != 0 && rc == 0) {
    saved = errno;
    rc = -1;
  }
  free(dir);
  if (rc != 0) {
    errno = saved != 0 ? saved : EIO;
  }
  return rc;
}

/* Create a unique temporary file in the destination directory and keep its
 * descriptor open so all writes go through the mkstemp fd (no unlink +
 * reopen race). */
static int open_atomic_temp(const char *out_path, char **out_tmp,
                            int *out_fd) {
  char *dir = NULL;
  if (parent_dir_dup(out_path, &dir) != 0) {
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  size_t dlen = strlen(dir);
  static const char suffix[] = ".lang-out-XXXXXX";
  size_t need = dlen + sizeof(suffix) + 4u;
  char *tmpl = (char *)malloc(need);
  if (tmpl == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    free(dir);
    return 2;
  }
  int n;
  if (dlen > 0u && dir[dlen - 1u] == '/') {
    n = snprintf(tmpl, need, "%s%s", dir, suffix);
  } else {
    n = snprintf(tmpl, need, "%s/%s", dir, suffix);
  }
  if (n < 0 || (size_t)n >= need) {
    fprintf(stderr, "lang: error: output path too long\n");
    free(tmpl);
    free(dir);
    return 2;
  }
  int fd = mkstemp(tmpl);
  if (fd < 0) {
    int saved = errno;
    fprintf(stderr, "lang: error: cannot create temp output in '%s': %s\n",
            dir, strerror(saved));
    free(tmpl);
    free(dir);
    errno = saved;
    return 2;
  }
  free(dir);
  *out_tmp = tmpl;
  *out_fd = fd;
  return 0;
}

/* Flush, chmod, fsync, close and rename an open temp stream. On failure the
 * temp file is removed and the destination is left untouched. Returns 0 on
 * success, 2 on I/O failure. Takes ownership of `f` in all cases. */
static int finish_atomic_stream(FILE *f, const char *tmp_path,
                                const char *out_path, unsigned mode) {
  int saved = 0;
  if (fflush(f) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    (void)unlink(tmp_path);
    fprintf(stderr, "lang: error: failed writing '%s': %s\n", out_path,
            strerror(saved));
    errno = saved;
    return 2;
  }
  int fd = fileno(f);
  if (fchmod(fd, (mode_t)mode) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    (void)unlink(tmp_path);
    fprintf(stderr, "lang: error: cannot chmod '%s': %s\n", out_path,
            strerror(saved));
    errno = saved;
    return 2;
  }
  if (sync_file_fd(fd) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    (void)unlink(tmp_path);
    fprintf(stderr, "lang: error: cannot sync '%s': %s\n", out_path,
            strerror(saved));
    errno = saved;
    return 2;
  }
  if (fclose(f) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)unlink(tmp_path);
    fprintf(stderr, "lang: error: failed closing '%s': %s\n", out_path,
            strerror(saved));
    errno = saved;
    return 2;
  }
  if (rename(tmp_path, out_path) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)unlink(tmp_path);
    fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
            strerror(saved));
    errno = saved;
    return 2;
  }
  if (fsync_parent_directory(out_path) != 0) {
    saved = errno != 0 ? errno : EIO;
    fprintf(stderr,
            "lang: error: cannot sync destination directory for '%s': %s\n",
            out_path, strerror(saved));
    errno = saved;
    return 2;
  }
  return 0;
}

static int atomic_write_buffer(const char *out_path, const uint8_t *buf,
                               size_t len, unsigned mode, const char *what) {
  char *tmp = NULL;
  int fd = -1;
  int orc = open_atomic_temp(out_path, &tmp, &fd);
  if (orc != 0) {
    return orc;
  }
  FILE *f = fdopen(fd, "wb");
  if (f == NULL) {
    int saved = errno != 0 ? errno : EIO;
    (void)close(fd);
    (void)unlink(tmp);
    free(tmp);
    fprintf(stderr, "lang: error: fdopen failed for '%s': %s\n", out_path,
            strerror(saved));
    errno = saved;
    return 2;
  }
  if (len > 0u && fwrite(buf, 1, len, f) != len) {
    int saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    (void)unlink(tmp);
    free(tmp);
    fprintf(stderr, "lang: error: failed writing '%s' (%s): %s\n", out_path,
            what, strerror(saved));
    errno = saved;
    return 2;
  }
  int rc = finish_atomic_stream(f, tmp, out_path, mode);
  free(tmp);
  return rc;
}

typedef int (*StreamEmitFn)(FILE *out, void *ctx);

static int write_stream_output(const char *out_path, unsigned mode,
                               StreamEmitFn fn, void *ctx,
                               const char *what) {
  if (out_path == NULL) {
    int erc = fn(stdout, ctx);
    if (erc != 0) {
      return 1;
    }
    int saved = 0;
    if (fflush(stdout) != 0) {
      saved = errno != 0 ? errno : EIO;
    } else if (ferror(stdout)) {
      saved = errno != 0 ? errno : EIO;
    }
    if (saved != 0) {
      fprintf(stderr, "lang: error: failed to write %s to stdout: %s\n", what,
              strerror(saved));
      errno = saved;
      return 2;
    }
    return 0;
  }
  char *tmp = NULL;
  int fd = -1;
  int orc = open_atomic_temp(out_path, &tmp, &fd);
  if (orc != 0) {
    return orc;
  }
  FILE *f = fdopen(fd, "wb");
  if (f == NULL) {
    int saved = errno != 0 ? errno : EIO;
    (void)close(fd);
    (void)unlink(tmp);
    free(tmp);
    fprintf(stderr, "lang: error: fdopen failed for '%s': %s\n", out_path,
            strerror(saved));
    errno = saved;
    return 2;
  }
  int wrc = fn(f, ctx);
  if (wrc != 0) {
    (void)fclose(f);
    (void)unlink(tmp);
    free(tmp);
    return 1;
  }
  int rc = finish_atomic_stream(f, tmp, out_path, mode);
  free(tmp);
  return rc;
}

static int write_stdout_bytes(const uint8_t *buf, size_t len,
                              const char *what) {
  if (len > 0u && fwrite(buf, 1, len, stdout) != len) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: failed to write %s to stdout: %s\n", what,
            strerror(saved));
    errno = saved;
    return 2;
  }
  return check_stdout(what);
}

static const char *temp_dir(void) {
  const char *t = getenv("TMPDIR");
  if (t != NULL && t[0] != '\0' && access(t, W_OK) == 0) {
    return t;
  }
  return "/tmp";
}

/* Create a reserved unique path in `dir`. The file is kept in place; callers
 * install real content atomically via rename over this path. */
static int make_temp_path(const char *dir, const char *prefix, char **out) {
  size_t dlen = strlen(dir);
  size_t plen = strlen(prefix);
  size_t need = dlen + 1u + plen + 6u + 1u;
  char *tmpl = (char *)malloc(need);
  if (tmpl == NULL) {
    return -1;
  }
  (void)snprintf(tmpl, need, "%s%s%sXXXXXX", dir,
                 (dlen > 0u && dir[dlen - 1u] == '/') ? "" : "/", prefix);
  int fd = mkstemp(tmpl);
  if (fd < 0) {
    int saved = errno;
    free(tmpl);
    errno = saved;
    return -1;
  }
  if (close(fd) != 0) {
    int saved = errno;
    (void)unlink(tmpl);
    free(tmpl);
    errno = saved;
    return -1;
  }
  *out = tmpl;
  return 0;
}


/* ---------------------------------------------------------------------- */
/* Shared-runtime optional linkage (librt_x64.S / librt_arm64.S)          */
/* ---------------------------------------------------------------------- */

#define LANG_RT_PATH_MAX 4096

static int wait_child_retry(pid_t pid, int *status);

static int rt_path_readable(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
         access(path, R_OK) == 0;
}

static int rt_path_executable(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
         access(path, X_OK) == 0;
}

static int rt_join_path(const char *dir, const char *name, char *out,
                        size_t cap) {
  size_t dl = strlen(dir);
  size_t nl = strlen(name);
  int slash = !(dl > 0u && dir[dl - 1u] == '/');
  if (dl + (size_t)slash + nl + 1u > cap) {
    return -1;
  }
  memcpy(out, dir, dl);
  size_t pos = dl;
  if (slash) {
    out[pos++] = '/';
  }
  memcpy(out + pos, name, nl + 1u);
  return 0;
}

static int rt_try_runtime_under(const char *dir, const char *rel, char *out,
                                size_t cap) {
  return rt_join_path(dir, rel, out, cap) == 0 && rt_path_readable(out);
}

static int rt_try_runtime_ancestors(const char *start, const char *rel,
                                    char *out, size_t cap) {
  if (start == NULL || start[0] == '\0') {
    return 0;
  }
  char dir[LANG_RT_PATH_MAX];
  size_t len = strlen(start);
  if (len == 0u || len >= sizeof(dir)) {
    return 0;
  }
  memcpy(dir, start, len + 1u);
  for (;;) {
    if (rt_try_runtime_under(dir, rel, out, cap)) {
      return 1;
    }
    char *slash = strrchr(dir, '/');
    if (slash == NULL) {
      break;
    }
    if (slash == dir) {
      slash[1] = '\0';
      if (rt_try_runtime_under(dir, rel, out, cap)) {
        return 1;
      }
      break;
    }
    *slash = '\0';
  }
  return 0;
}

static int resolve_shared_runtime_source(int arm64, char *out, size_t cap) {
  const char *env = getenv("LANG_RUNTIME_SRC");
  if (env != NULL && env[0] != '\0') {
    if (rt_path_readable(env) && strlen(env) < cap) {
      memcpy(out, env, strlen(env) + 1u);
      return 1;
    }
    fprintf(stderr,
            "lang: error: LANG_RUNTIME_SRC='%s' is not a readable runtime "
            "source\n",
            env);
    return 0;
  }
  const char *rel = arm64 ? "src/runtime/librt_arm64.S"
                          : "src/runtime/librt_x64.S";
  char resolved[LANG_RT_PATH_MAX];
  const char *src = __FILE__;
  if (realpath(__FILE__, resolved) != NULL) {
    src = resolved;
  }
  char exe[LANG_RT_PATH_MAX];
  char cwd[LANG_RT_PATH_MAX];
  int found = 0;
  /* compiled source path ancestors */
  if (!found && strlen(src) < sizeof(resolved)) {
    char dir[LANG_RT_PATH_MAX];
    memcpy(dir, src, strlen(src) + 1u);
    char *slash = strrchr(dir, '/');
    if (slash != NULL) {
      *slash = '\0';
      found = rt_try_runtime_ancestors(dir, rel, out, cap);
    }
  }
  if (!found && getcwd(cwd, sizeof(cwd)) != NULL) {
    found = rt_try_runtime_ancestors(cwd, rel, out, cap);
  }
  if (!found) {
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
    if (n > 0) {
      exe[(size_t)n] = '\0';
      char *slash = strrchr(exe, '/');
      if (slash != NULL) {
        *slash = '\0';
        found = rt_try_runtime_ancestors(exe, rel, out, cap);
      }
    }
  }
  if (!found) {
    fprintf(stderr,
            "lang: error: cannot locate shared runtime source '%s' "
            "(set LANG_RUNTIME_SRC)\n",
            rel);
    return 0;
  }
  return 1;
}

static char *rt_find_executable(const char *name) {
  if (name == NULL || name[0] == '\0') {
    return NULL;
  }
  if (strchr(name, '/') != NULL) {
    if (rt_path_executable(name)) {
      return strdup(name);
    }
    return NULL;
  }
  const char *path = getenv("PATH");
  if (path == NULL) {
    path = "/usr/local/bin:/usr/bin:/bin";
  }
  const char *p = path;
  while (*p != '\0') {
    const char *colon = strchr(p, ':');
    size_t len = colon != NULL ? (size_t)(colon - p) : strlen(p);
    const char *seg = p;
    size_t seglen = len;
    if (seglen == 0u) {
      seg = ".";
      seglen = 1u;
    }
    size_t nl = strlen(name);
    char *cand = (char *)malloc(seglen + 1u + nl + 1u);
    if (cand == NULL) {
      return NULL;
    }
    memcpy(cand, seg, seglen);
    cand[seglen] = '/';
    memcpy(cand + seglen + 1u, name, nl + 1u);
    if (rt_path_executable(cand)) {
      return cand;
    }
    free(cand);
    if (colon == NULL) {
      break;
    }
    p = colon + 1;
  }
  return NULL;
}

static int rt_is_clang(const char *path) {
  const char *base = strrchr(path, '/');
  base = base != NULL ? base + 1 : path;
  return strstr(base, "clang") != NULL;
}

/* Tool candidates.  Assembler kinds: 1 = GNU as, 2 = clang integrated,
 * 3 = gcc-style compiler driver.  Linker kinds: 1 = GNU ld, 2 = lld
 * direct, 3 = clang driver, 4 = gcc driver. */
typedef struct RtToolCand {
  char *path;
  int kind;
} RtToolCand;

typedef struct RtToolList {
  RtToolCand v[10];
  size_t n;
} RtToolList;

static void rt_tool_list_free(RtToolList *list) {
  for (size_t i = 0; i < list->n; i++) {
    free(list->v[i].path);
  }
  memset(list, 0, sizeof(*list));
}

static void rt_tool_list_add(RtToolList *list, char *path, int kind) {
  if (path == NULL) {
    return;
  }
  for (size_t i = 0; i < list->n; i++) {
    if (strcmp(list->v[i].path, path) == 0) {
      free(path);
      return;
    }
  }
  if (list->n >= sizeof(list->v) / sizeof(list->v[0])) {
    free(path);
    return;
  }
  list->v[list->n].path = path;
  list->v[list->n].kind = kind;
  list->n++;
}

static int rt_is_gcc_driver(const char *path) {
  const char *base = strrchr(path, '/');
  base = base != NULL ? base + 1 : path;
  return strstr(base, "gcc") != NULL || strstr(base, "g++") != NULL ||
         strcmp(base, "cc") == 0;
}

static void rt_add_env_or_primary(RtToolList *list, const char *env_name,
                                  const char *const *defaults,
                                  size_t n_defaults) {
  const char *env = env_name != NULL ? getenv(env_name) : NULL;
  if (env != NULL && env[0] != '\0') {
    char *p = rt_find_executable(env);
    if (p != NULL) {
      int kind = rt_is_clang(p) ? 2 : (rt_is_gcc_driver(p) ? 3 : 1);
      rt_tool_list_add(list, p, kind);
    }
    return;
  }
  for (size_t i = 0; i < n_defaults; i++) {
    char *p = rt_find_executable(defaults[i]);
    if (p == NULL) {
      continue;
    }
    int kind = rt_is_clang(p) ? 2 : (rt_is_gcc_driver(p) ? 3 : 1);
    rt_tool_list_add(list, p, kind);
  }
}

/* Collect assembler candidates in preference order.  An explicit
 * LANG_RUNTIME_AS is authoritative (and must be executable); otherwise we
 * fall back from the native assembler to clang/gcc drivers so x86-64 works
 * with either GNU as or clang, and AArch64 works with whichever cross/GNU
 * or clang integrated assembler is installed. */
static int rt_collect_assemblers(int arm64, RtToolList *list) {
  memset(list, 0, sizeof(*list));
  const char *explicit_env = getenv("LANG_RUNTIME_AS");
  if (explicit_env != NULL && explicit_env[0] != '\0') {
    char *p = rt_find_executable(explicit_env);
    if (p == NULL) {
      fprintf(stderr,
              "lang: error: LANG_RUNTIME_AS='%s' is not executable\n",
              explicit_env);
      return 0;
    }
    int kind = rt_is_clang(p) ? 2 : (rt_is_gcc_driver(p) ? 3 : 1);
    rt_tool_list_add(list, p, kind);
    return 1;
  }
  if (!arm64) {
    static const char *const defaults[] = {"as"};
    rt_add_env_or_primary(list, "AS", defaults, 1u);
  } else {
    const char *as_env = getenv("AS");
    if (as_env != NULL && as_env[0] != '\0') {
      char *p = rt_find_executable(as_env);
      if (p != NULL) {
        int kind = rt_is_clang(p) ? 2 : (rt_is_gcc_driver(p) ? 3 : 1);
        rt_tool_list_add(list, p, kind);
      }
    }
    char *p = rt_find_executable("aarch64-linux-gnu-as");
    if (p != NULL) {
      rt_tool_list_add(list, p, 1);
    }
  }
  const char *clang_env = getenv("CLANG");
  if (clang_env != NULL && clang_env[0] != '\0') {
    rt_tool_list_add(list, rt_find_executable(clang_env), 2);
  }
  rt_tool_list_add(list, rt_find_executable("clang"), 2);
  if (arm64) {
    rt_tool_list_add(list, rt_find_executable("aarch64-linux-gnu-gcc"), 3);
    rt_tool_list_add(list, rt_find_executable("aarch64-linux-gnu-cc"), 3);
  }
  return list->n > 0;
}

typedef struct RtArgs {
  char *v[20];
  size_t n;
  int oom;
} RtArgs;

static void rt_args_add(RtArgs *a, const char *s) {
  if (a->oom || a->n + 1u >= sizeof(a->v) / sizeof(a->v[0])) {
    a->oom = 1;
    return;
  }
  char *dup = strdup(s);
  if (dup == NULL) {
    a->oom = 1;
    return;
  }
  a->v[a->n++] = dup;
  a->v[a->n] = NULL;
}

static void rt_args_free(RtArgs *a) {
  for (size_t i = 0; i < a->n; i++) {
    free(a->v[i]);
  }
  memset(a, 0, sizeof(*a));
}

/* Returns 0 on exit 0, 1 on failed child, 2 on exec/fork failure. */
static int rt_run_tool(char *const *argv) {
  if (argv == NULL || argv[0] == NULL) {
    return 2;
  }
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "lang: error: fork failed: %s\n", strerror(errno));
    return 2;
  }
  if (pid == 0) {
    (void)setenv("LC_ALL", "C", 1);
    (void)setenv("LANG", "C", 1);
    (void)setenv("TZ", "UTC", 1);
    (void)setenv("SOURCE_DATE_EPOCH", "0", 1);
    execv(argv[0], argv);
    _exit(127);
  }
  int status = 0;
  if (wait_child_retry(pid, &status) != 0) {
    fprintf(stderr, "lang: error: waitpid failed: %s\n", strerror(errno));
    return 2;
  }
  if (WIFEXITED(status)) {
    int code = WEXITSTATUS(status);
    if (code == 0) {
      return 0;
    }
    if (code == 127) {
      fprintf(stderr, "lang: error: cannot execute '%s'\n", argv[0]);
      return 2;
    }
    return 1;
  }
  if (WIFSIGNALED(status)) {
    fprintf(stderr, "lang: error: '%s' terminated by signal %d\n", argv[0],
            WTERMSIG(status));
    return 1;
  }
  return 1;
}

static int rt_write_text_file(const char *path, const char *text) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    fprintf(stderr, "lang: error: cannot create '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  size_t len = strlen(text);
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, text + off, len - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      fprintf(stderr, "lang: error: failed writing '%s': %s\n", path,
              strerror(errno));
      (void)close(fd);
      (void)unlink(path);
      return 2;
    }
    off += (size_t)n;
  }
  if (close(fd) != 0) {
    fprintf(stderr, "lang: error: failed closing '%s': %s\n", path,
            strerror(errno));
    (void)unlink(path);
    return 2;
  }
  return 0;
}

static int rt_append_text_file(const char *path, const char *text) {
  int fd = open(path, O_WRONLY | O_APPEND, 0600);
  if (fd < 0) {
    return 2;
  }
  size_t len = strlen(text);
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, text + off, len - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      (void)close(fd);
      return 2;
    }
    off += (size_t)n;
  }
  return close(fd) == 0 ? 0 : 2;
}

static int rt_make_workdir(char **out) {
  const char *base = temp_dir();
  static const char suffix[] = "lang-rt-XXXXXX";
  size_t need = strlen(base) + 1u + sizeof(suffix) + 1u;
  char *tmpl = (char *)malloc(need);
  if (tmpl == NULL) {
    return -1;
  }
  (void)snprintf(tmpl, need, "%s%s%s", base,
                 (base[0] != '\0' && base[strlen(base) - 1u] == '/') ? ""
                                                                    : "/",
                 suffix);
  if (mkdtemp(tmpl) == NULL) {
    int saved = errno;
    free(tmpl);
    errno = saved;
    return -1;
  }
  *out = tmpl;
  return 0;
}

/* Fixed-name adapter object sources.  Shared mode routes print/alloc/
 * assert/bounds/checked-arithmetic/trap calls directly to the lang_rt_*
 * ABI; the only genuinely ABI-specific shim is string concatenation, whose
 * inline descriptor-pointer convention differs from the shared ABI's
 * by-value LangStr arguments and return. */
static const char kRtWrapX64[] =
    ".text\n"
    ".globl __lang_rt_str_concat\n"
    ".type __lang_rt_str_concat,@function\n"
    "__lang_rt_str_concat:\n"
    "  pushq %rbx\n"
    "  pushq %r12\n"
    "  pushq %r13\n"
    "  movq %rdi, %rbx\n"
    "  movq %rsi, %r12\n"
    "  movq 0(%rbx), %rdi\n"
    "  movq 8(%rbx), %rsi\n"
    "  movq 0(%r12), %rdx\n"
    "  movq 8(%r12), %rcx\n"
    "  call lang_rt_str_concat\n"
    "  movq %rax, %r13\n"
    "  movq %rdx, %r12\n"
    "  movq $16, %rdi\n"
    "  call lang_rt_alloc\n"
    "  testq %rax, %rax\n"
    "  jz .L__rt_concat_oom\n"
    "  movq %r13, 0(%rax)\n"
    "  movq %r12, 8(%rax)\n"
    "  popq %r13\n"
    "  popq %r12\n"
    "  popq %rbx\n"
    "  ret\n"
    ".L__rt_concat_oom:\n"
    "  leaq .L__rt_msg_oom(%rip), %rdi\n"
    "  call lang_rt_fatal\n"
    "  ud2\n"
    ".size __lang_rt_str_concat, .-__lang_rt_str_concat\n"
    ".text\n"
    ".globl __lang_rt_str_eq\n"
    ".type __lang_rt_str_eq,@function\n"
    "__lang_rt_str_eq:\n"
    "  movq 0(%rsi), %rdx\n"
    "  movq 8(%rsi), %rcx\n"
    "  movq 8(%rdi), %rsi\n"
    "  movq 0(%rdi), %rdi\n"
    "  jmp lang_rt_str_eq\n"
    ".size __lang_rt_str_eq, .-__lang_rt_str_eq\n"
    ".globl __lang_rt_str_cmp\n"
    ".type __lang_rt_str_cmp,@function\n"
    "__lang_rt_str_cmp:\n"
    "  movq 0(%rsi), %rdx\n"
    "  movq 8(%rsi), %rcx\n"
    "  movq 8(%rdi), %rsi\n"
    "  movq 0(%rdi), %rdi\n"
    "  jmp lang_rt_str_cmp\n"
    ".size __lang_rt_str_cmp, .-__lang_rt_str_cmp\n"
    ".section .rodata\n"
    ".L__rt_msg_oom:\n"
    "  .asciz \"out of memory\"\n"
;

static const char kRtWrapConcX64[] =
    ".text\n"
    "  /* concurrency scalar wrappers (x86-64) */\n"
    ".globl __lang_chan_send_i64\n"
    ".type __lang_chan_send_i64,@function\n"
    "__lang_chan_send_i64:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  subq $16, %rsp\n"
    "  movq %rsi, -8(%rbp)\n"
    "  leaq -8(%rbp), %rsi\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_chan_send\n"
    "  leave\n"
    "  ret\n"
    ".size __lang_chan_send_i64, .-__lang_chan_send_i64\n"
    ".globl __lang_chan_try_send_i64\n"
    ".type __lang_chan_try_send_i64,@function\n"
    "__lang_chan_try_send_i64:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  subq $16, %rsp\n"
    "  movq %rsi, -8(%rbp)\n"
    "  leaq -8(%rbp), %rsi\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_chan_try_send\n"
    "  leave\n"
    "  ret\n"
    ".size __lang_chan_try_send_i64, .-__lang_chan_try_send_i64\n"
    ".globl __lang_chan_send_timeout_i64\n"
    ".type __lang_chan_send_timeout_i64,@function\n"
    "__lang_chan_send_timeout_i64:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  subq $16, %rsp\n"
    "  movq %rdx, %rcx\n"
    "  movq %rsi, -8(%rbp)\n"
    "  leaq -8(%rbp), %rsi\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_chan_send_timeout\n"
    "  leave\n"
    "  ret\n"
    ".size __lang_chan_send_timeout_i64, .-__lang_chan_send_timeout_i64\n"
    ".globl __lang_chan_recv_i64\n"
    ".type __lang_chan_recv_i64,@function\n"
    "__lang_chan_recv_i64:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  subq $16, %rsp\n"
    "  movq $0, -8(%rbp)\n"
    "  leaq -8(%rbp), %rsi\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_chan_recv\n"
    "  testq %rax, %rax\n"
    "  jne .L__chan_recv_zero\n"
    "  movq -8(%rbp), %rax\n"
    "  leave\n"
    "  ret\n"
    ".L__chan_recv_zero:\n"
    "  xorq %rax, %rax\n"
    "  leave\n"
    "  ret\n"
    ".size __lang_chan_recv_i64, .-__lang_chan_recv_i64\n"
    ".globl __lang_chan_try_recv_box\n"
    ".type __lang_chan_try_recv_box,@function\n"
    "__lang_chan_try_recv_box:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  pushq %rbx\n"
    "  pushq %r12\n"
    "  subq $16, %rsp\n"
    "  movq %rdi, %rbx\n"
    "  movq $16, %rdi\n"
    "  call lang_rt_alloc\n"
    "  testq %rax, %rax\n"
    "  je .L__try_recv_box_null\n"
    "  movq %rax, %r12\n"
    "  movq $0, (%r12)\n"
    "  movq $0, 8(%r12)\n"
    "  movq %rbx, %rdi\n"
    "  leaq 8(%r12), %rsi\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_chan_try_recv\n"
    "  movq %rax, (%r12)\n"
    "  movq %r12, %rax\n"
    "  jmp .L__try_recv_box_done\n"
    ".L__try_recv_box_null:\n"
    "  xorq %rax, %rax\n"
    ".L__try_recv_box_done:\n"
    "  addq $16, %rsp\n"
    "  popq %r12\n"
    "  popq %rbx\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_chan_try_recv_box, .-__lang_chan_try_recv_box\n"
    ".globl __lang_chan_recv_timeout_box\n"
    ".type __lang_chan_recv_timeout_box,@function\n"
    "__lang_chan_recv_timeout_box:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  pushq %rbx\n"
    "  pushq %r12\n"
    "  subq $16, %rsp\n"
    "  movq %rdi, %rbx\n"
    "  movq %rsi, -24(%rbp)\n"
    "  movq $16, %rdi\n"
    "  call lang_rt_alloc\n"
    "  testq %rax, %rax\n"
    "  je .L__recv_to_box_null\n"
    "  movq %rax, %r12\n"
    "  movq $0, (%r12)\n"
    "  movq $0, 8(%r12)\n"
    "  movq %rbx, %rdi\n"
    "  leaq 8(%r12), %rsi\n"
    "  movq $8, %rdx\n"
    "  movq -24(%rbp), %rcx\n"
    "  call lang_rt_chan_recv_timeout\n"
    "  movq %rax, (%r12)\n"
    "  movq %r12, %rax\n"
    "  jmp .L__recv_to_box_done\n"
    ".L__recv_to_box_null:\n"
    "  xorq %rax, %rax\n"
    ".L__recv_to_box_done:\n"
    "  addq $16, %rsp\n"
    "  popq %r12\n"
    "  popq %rbx\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_chan_recv_timeout_box, .-__lang_chan_recv_timeout_box\n"
    ".globl __lang_chan_box_ok\n"
    ".type __lang_chan_box_ok,@function\n"
    "__lang_chan_box_ok:\n"
    "  testq %rdi, %rdi\n"
    "  je .L__box_ok_false\n"
    "  cmpq $0, (%rdi)\n"
    "  sete %al\n"
    "  movzbl %al, %eax\n"
    "  ret\n"
    ".L__box_ok_false:\n"
    "  xorl %eax, %eax\n"
    "  ret\n"
    ".size __lang_chan_box_ok, .-__lang_chan_box_ok\n"
    ".globl __lang_chan_box_value\n"
    ".type __lang_chan_box_value,@function\n"
    "__lang_chan_box_value:\n"
    "  testq %rdi, %rdi\n"
    "  je .L__box_val_zero\n"
    "  movq 8(%rdi), %rax\n"
    "  ret\n"
    ".L__box_val_zero:\n"
    "  xorl %eax, %eax\n"
    "  ret\n"
    ".size __lang_chan_box_value, .-__lang_chan_box_value\n"
    ".globl __lang_chan_box_free\n"
    ".type __lang_chan_box_free,@function\n"
    "__lang_chan_box_free:\n"
    "  testq %rdi, %rdi\n"
    "  je .L__box_free_done\n"
    "  jmp lang_rt_free\n"
    ".L__box_free_done:\n"
    "  ret\n"
    ".size __lang_chan_box_free, .-__lang_chan_box_free\n"
    ".globl __lang_atomic_new_i64\n"
    ".type __lang_atomic_new_i64,@function\n"
    "__lang_atomic_new_i64:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  pushq %rbx\n"
    "  subq $8, %rsp\n"
    "  movq %rdi, %rbx\n"
    "  movq $8, %rdi\n"
    "  call lang_rt_alloc\n"
    "  testq %rax, %rax\n"
    "  je .L__atomic_new_done\n"
    "  movq %rbx, (%rax)\n"
    ".L__atomic_new_done:\n"
    "  addq $8, %rsp\n"
    "  popq %rbx\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_atomic_new_i64, .-__lang_atomic_new_i64\n";

static const char kRtWrapBoxX64[] =
    ".text\n"
    "  /* Task spawn argument/result boxes (8-byte slots). */\n"
    ".globl __lang_box_new\n"
    ".type __lang_box_new,@function\n"
    "__lang_box_new:\n"
    "  pushq %rbx\n"
    "  movq %rdi, %rbx\n"
    "  leaq (,%rbx,8), %rdi\n"
    "  call lang_rt_alloc\n"
    "  testq %rax, %rax\n"
    "  jz .L__box_new_done\n"
    "  xorl %ecx, %ecx\n"
    ".L__box_new_zero:\n"
    "  cmpq %rbx, %rcx\n"
    "  jae .L__box_new_done\n"
    "  movq $0, (%rax,%rcx,8)\n"
    "  incq %rcx\n"
    "  jmp .L__box_new_zero\n"
    ".L__box_new_done:\n"
    "  popq %rbx\n"
    "  ret\n"
    ".size __lang_box_new, .-__lang_box_new\n"
    ".globl __lang_box_get\n"
    ".type __lang_box_get,@function\n"
    "__lang_box_get:\n"
    "  movq (%rdi,%rsi,8), %rax\n"
    "  ret\n"
    ".size __lang_box_get, .-__lang_box_get\n"
    ".globl __lang_box_set\n"
    ".type __lang_box_set,@function\n"
    "__lang_box_set:\n"
    "  movq %rdx, (%rdi,%rsi,8)\n"
    "  movq %rdi, %rax\n"
    "  ret\n"
    ".size __lang_box_set, .-__lang_box_set\n"
    ".section .note.GNU-stack,\"\",@progbits\n";

static const char kRtWrapArm64[] =
    ".text\n"
    ".globl __lang_rt_str_concat\n"
    ".type __lang_rt_str_concat,%function\n"
    "__lang_rt_str_concat:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  str x0, [sp, #16]\n"
    "  str x1, [sp, #24]\n"
    "  ldr x2, [x1]\n"
    "  ldr x3, [x1, #8]\n"
    "  ldr x1, [x0, #8]\n"
    "  ldr x0, [x0]\n"
    "  bl lang_rt_str_concat\n"
    "  str x0, [sp, #16]\n"
    "  str x1, [sp, #24]\n"
    "  mov x0, #16\n"
    "  bl lang_rt_alloc\n"
    "  cbz x0, .L__rt_concat_oom\n"
    "  ldr x2, [sp, #16]\n"
    "  ldr x3, [sp, #24]\n"
    "  str x2, [x0]\n"
    "  str x3, [x0, #8]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".L__rt_concat_oom:\n"
    "  adrp x0, .L__rt_msg_oom\n"
    "  add x0, x0, :lo12:.L__rt_msg_oom\n"
    "  bl lang_rt_fatal\n"
    "  brk #0\n"
    ".size __lang_rt_str_concat, .-__lang_rt_str_concat\n"
    ".text\n"
    ".globl __lang_rt_str_eq\n"
    ".type __lang_rt_str_eq,%function\n"
    "__lang_rt_str_eq:\n"
    "  ldr x2, [x1]\n"
    "  ldr x3, [x1, #8]\n"
    "  ldr x1, [x0, #8]\n"
    "  ldr x0, [x0]\n"
    "  b lang_rt_str_eq\n"
    ".size __lang_rt_str_eq, .-__lang_rt_str_eq\n"
    ".globl __lang_rt_str_cmp\n"
    ".type __lang_rt_str_cmp,%function\n"
    "__lang_rt_str_cmp:\n"
    "  ldr x2, [x1]\n"
    "  ldr x3, [x1, #8]\n"
    "  ldr x1, [x0, #8]\n"
    "  ldr x0, [x0]\n"
    "  b lang_rt_str_cmp\n"
    ".size __lang_rt_str_cmp, .-__lang_rt_str_cmp\n"
    ".section .rodata\n"
    ".L__rt_msg_oom:\n"
    "  .asciz \"out of memory\"\n"
    ".section .note.GNU-stack,\"\",@progbits\n";


static const char kRtWrapConcArm64[] =
    ".text\n"
    "  /* Concurrency scalar wrappers (AArch64). */\n"
    ".globl __lang_chan_send_i64\n"
    ".type __lang_chan_send_i64,%function\n"
    "__lang_chan_send_i64:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  str x1, [sp, #16]\n"
    "  add x1, sp, #16\n"
    "  mov x2, #8\n"
    "  bl lang_rt_chan_send\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_chan_send_i64, .-__lang_chan_send_i64\n"
    ".globl __lang_chan_try_send_i64\n"
    ".type __lang_chan_try_send_i64,%function\n"
    "__lang_chan_try_send_i64:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  str x1, [sp, #16]\n"
    "  add x1, sp, #16\n"
    "  mov x2, #8\n"
    "  bl lang_rt_chan_try_send\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_chan_try_send_i64, .-__lang_chan_try_send_i64\n"
    ".globl __lang_chan_send_timeout_i64\n"
    ".type __lang_chan_send_timeout_i64,%function\n"
    "__lang_chan_send_timeout_i64:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  mov x3, x2\n"
    "  str x1, [sp, #16]\n"
    "  add x1, sp, #16\n"
    "  mov x2, #8\n"
    "  bl lang_rt_chan_send_timeout\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_chan_send_timeout_i64, .-__lang_chan_send_timeout_i64\n"
    ".globl __lang_chan_recv_i64\n"
    ".type __lang_chan_recv_i64,%function\n"
    "__lang_chan_recv_i64:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  str xzr, [sp, #16]\n"
    "  add x1, sp, #16\n"
    "  mov x2, #8\n"
    "  bl lang_rt_chan_recv\n"
    "  cbnz x0, .L__arm_chan_recv_zero\n"
    "  ldr x0, [sp, #16]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".L__arm_chan_recv_zero:\n"
    "  mov x0, #0\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_chan_recv_i64, .-__lang_chan_recv_i64\n"
    ".globl __lang_chan_try_recv_box\n"
    ".type __lang_chan_try_recv_box,%function\n"
    "__lang_chan_try_recv_box:\n"
    "  stp x29, x30, [sp, #-48]!\n"
    "  mov x29, sp\n"
    "  stp x19, x20, [sp, #16]\n"
    "  mov x19, x0\n"
    "  mov x0, #16\n"
    "  bl lang_rt_alloc\n"
    "  cbz x0, .L__arm_try_recv_null\n"
    "  mov x20, x0\n"
    "  str xzr, [x20]\n"
    "  str xzr, [x20, #8]\n"
    "  mov x0, x19\n"
    "  add x1, x20, #8\n"
    "  mov x2, #8\n"
    "  bl lang_rt_chan_try_recv\n"
    "  str x0, [x20]\n"
    "  mov x0, x20\n"
    "  b .L__arm_try_recv_done\n"
    ".L__arm_try_recv_null:\n"
    "  mov x0, #0\n"
    ".L__arm_try_recv_done:\n"
    "  ldp x19, x20, [sp, #16]\n"
    "  ldp x29, x30, [sp], #48\n"
    "  ret\n"
    ".size __lang_chan_try_recv_box, .-__lang_chan_try_recv_box\n"
    ".globl __lang_chan_recv_timeout_box\n"
    ".type __lang_chan_recv_timeout_box,%function\n"
    "__lang_chan_recv_timeout_box:\n"
    "  stp x29, x30, [sp, #-48]!\n"
    "  mov x29, sp\n"
    "  stp x19, x20, [sp, #16]\n"
    "  str x21, [sp, #32]\n"
    "  mov x19, x0\n"
    "  mov x20, x1\n"
    "  mov x0, #16\n"
    "  bl lang_rt_alloc\n"
    "  cbz x0, .L__arm_recv_to_null\n"
    "  mov x21, x0\n"
    "  str xzr, [x21]\n"
    "  str xzr, [x21, #8]\n"
    "  mov x0, x19\n"
    "  add x1, x21, #8\n"
    "  mov x2, #8\n"
    "  mov x3, x20\n"
    "  bl lang_rt_chan_recv_timeout\n"
    "  str x0, [x21]\n"
    "  mov x0, x21\n"
    "  b .L__arm_recv_to_done\n"
    ".L__arm_recv_to_null:\n"
    "  mov x0, #0\n"
    ".L__arm_recv_to_done:\n"
    "  ldr x21, [sp, #32]\n"
    "  ldp x19, x20, [sp, #16]\n"
    "  ldp x29, x30, [sp], #48\n"
    "  ret\n"
    ".size __lang_chan_recv_timeout_box, .-__lang_chan_recv_timeout_box\n"
    ".globl __lang_chan_box_ok\n"
    ".type __lang_chan_box_ok,%function\n"
    "__lang_chan_box_ok:\n"
    "  cbz x0, .L__arm_box_ok_false\n"
    "  ldr x1, [x0]\n"
    "  cmp x1, #0\n"
    "  cset x0, eq\n"
    "  ret\n"
    ".L__arm_box_ok_false:\n"
    "  mov x0, #0\n"
    "  ret\n"
    ".size __lang_chan_box_ok, .-__lang_chan_box_ok\n"
    ".globl __lang_chan_box_value\n"
    ".type __lang_chan_box_value,%function\n"
    "__lang_chan_box_value:\n"
    "  cbz x0, .L__arm_box_val_zero\n"
    "  ldr x0, [x0, #8]\n"
    "  ret\n"
    ".L__arm_box_val_zero:\n"
    "  mov x0, #0\n"
    "  ret\n"
    ".size __lang_chan_box_value, .-__lang_chan_box_value\n"
    ".globl __lang_chan_box_free\n"
    ".type __lang_chan_box_free,%function\n"
    "__lang_chan_box_free:\n"
    "  cbz x0, .L__arm_box_free_done\n"
    "  b lang_rt_free\n"
    ".L__arm_box_free_done:\n"
    "  ret\n"
    ".size __lang_chan_box_free, .-__lang_chan_box_free\n"
    ".globl __lang_atomic_new_i64\n"
    ".type __lang_atomic_new_i64,%function\n"
    "__lang_atomic_new_i64:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  str x19, [sp, #16]\n"
    "  mov x19, x0\n"
    "  mov x0, #8\n"
    "  bl lang_rt_alloc\n"
    "  cbz x0, .L__arm_atomic_new_done\n"
    "  str x19, [x0]\n"
    ".L__arm_atomic_new_done:\n"
    "  ldr x19, [sp, #16]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_atomic_new_i64, .-__lang_atomic_new_i64\n"
;

static const char kRtWrapBoxArm64[] =
    ".text\n"
    "  /* Task spawn argument/result boxes (AArch64, 8-byte slots). */\n"
    ".globl __lang_box_new\n"
    ".type __lang_box_new,%function\n"
    "__lang_box_new:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  stp x19, x20, [sp, #16]\n"
    "  mov x19, x0\n"
    "  lsl x0, x19, #3\n"
    "  bl lang_rt_alloc\n"
    "  cbz x0, .L__arm_box_new_done\n"
    "  mov x1, #0\n"
    ".L__arm_box_new_loop:\n"
    "  cmp x1, x19\n"
    "  b.hs .L__arm_box_new_done\n"
    "  str xzr, [x0, x1, lsl #3]\n"
    "  add x1, x1, #1\n"
    "  b .L__arm_box_new_loop\n"
    ".L__arm_box_new_done:\n"
    "  ldp x19, x20, [sp, #16]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_box_new, .-__lang_box_new\n"
    ".globl __lang_box_get\n"
    ".type __lang_box_get,%function\n"
    "__lang_box_get:\n"
    "  ldr x0, [x0, x1, lsl #3]\n"
    "  ret\n"
    ".size __lang_box_get, .-__lang_box_get\n"
    ".globl __lang_box_set\n"
    ".type __lang_box_set,%function\n"
    "__lang_box_set:\n"
    "  str x2, [x0, x1, lsl #3]\n"
    "  ret\n"
    ".size __lang_box_set, .-__lang_box_set\n"
    ".section .note.GNU-stack,\"\",@progbits\n"
    "\n"
;

int lang_runtime_write_wrapper_source(int arm64, const char *path) {
  if (path == NULL) {
    return 2;
  }
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    return 2;
  }
  const char *a = arm64 ? kRtWrapArm64 : kRtWrapX64;
  size_t alen = strlen(a);
  int ok = fwrite(a, 1, alen, f) == alen;
  if (ok) {
    const char *parts[2] = {arm64 ? kRtWrapConcArm64 : kRtWrapConcX64,
                            arm64 ? kRtWrapBoxArm64 : kRtWrapBoxX64};
    for (int i = 0; i < 2 && ok; i++) {
      size_t plen = strlen(parts[i]);
      ok = fwrite(parts[i], 1, plen, f) == plen;
    }
  }
  if (fclose(f) != 0) {
    ok = 0;
  }
  return ok ? 0 : 2;
}

static int rt_assemble_file(int arm64, const char *src, const char *obj,
                            const char *label) {
  RtToolList tools;
  if (!rt_collect_assemblers(arm64, &tools)) {
    fprintf(stderr,
            "lang: error: no assembler available for shared runtime '%s' "
            "(need %s or clang; set LANG_RUNTIME_AS)\n",
            label, arm64 ? "aarch64-linux-gnu-as" : "as");
    return 1;
  }
  int saw_exec_error = 0;
  for (size_t i = 0; i < tools.n; i++) {
    char *tool = tools.v[i].path;
    int kind = tools.v[i].kind;
    RtArgs a;
    memset(&a, 0, sizeof(a));
    rt_args_add(&a, tool);
    if (kind == 1) {
      if (!arm64) {
        rt_args_add(&a, "--64");
      }
      rt_args_add(&a, "--fatal-warnings");
      rt_args_add(&a, "-o");
      rt_args_add(&a, obj);
      rt_args_add(&a, src);
    } else {
      if (kind == 2 && arm64) {
        rt_args_add(&a, "--target=aarch64-linux-gnu");
        rt_args_add(&a, "-nostdlib");
        rt_args_add(&a, "-ffreestanding");
      }
      rt_args_add(&a, "-c");
      rt_args_add(&a, "-x");
      rt_args_add(&a, "assembler-with-cpp");
      if (kind == 2) {
        rt_args_add(&a, "-fno-ident");
      }
      rt_args_add(&a, "-o");
      rt_args_add(&a, obj);
      rt_args_add(&a, src);
    }
    int rc = a.oom ? 2 : rt_run_tool(a.v);
    rt_args_free(&a);
    if (rc == 0 && rt_path_readable(obj)) {
      rt_tool_list_free(&tools);
      return 0;
    }
    if (rc == 2) {
      saw_exec_error = 1;
    }
    (void)unlink(obj);
  }
  fprintf(stderr, "lang: error: failed to assemble %s (tried", label);
  for (size_t i = 0; i < tools.n; i++) {
    fprintf(stderr, " %s", tools.v[i].path);
  }
  fprintf(stderr, "; set LANG_RUNTIME_AS to override)\n");
  rt_tool_list_free(&tools);
  return saw_exec_error ? 2 : 1;
}

/* Emit a selected backend object with shared-runtime helper suppression and
 * link it with the target librt assembly object plus the fixed-name adapter
 * shim.  Returns 0/1/2 matching the build API convention. */
static int rt_emit_and_link_shared(const LangIrModule *mod,
                                   const char *out_path, int arm64,
                                   int backend_kind, int min_size,
                                   LangIrIssueList *issues) {
  uint8_t *prog = NULL;
  size_t prog_len = 0;
  int erc;
  if (backend_kind == 1 && arm64) { /* fast arm64 slice */
    erc = fast_arm64_emit_object_runtime(mod, 1, 1, &prog, &prog_len,
                                         issues);
  } else if (backend_kind == 1) { /* fast x86-64 */
    erc = fast_dev_emit_object_runtime(mod, 1, 1, &prog, &prog_len, issues);
  } else if (arm64) {
    erc = direct_arm64_emit_object_runtime(mod, 1, 1, &prog, &prog_len,
                                           issues);
  } else {
    erc = direct_x64_emit_object_runtime(mod, 1, 1, &prog, &prog_len, issues);
  }
  if (erc != 0) {
    return 1;
  }
  char rt_src[LANG_RT_PATH_MAX];
  if (!resolve_shared_runtime_source(arm64, rt_src, sizeof(rt_src))) {
    if (backend_kind == 1 && arm64) {
      fast_arm64_free(prog);
    } else if (backend_kind == 1) {
      fast_dev_free(prog);
    } else if (arm64) {
      direct_arm64_free(prog);
    } else {
      direct_x64_free(prog);
    }
    return 1;
  }
  char *workdir = NULL;
  if (rt_make_workdir(&workdir) != 0) {
    fprintf(stderr, "lang: error: cannot create shared-runtime work dir: %s\n",
            strerror(errno));
    if (backend_kind == 1 && arm64) {
      fast_arm64_free(prog);
    } else if (backend_kind == 1) {
      fast_dev_free(prog);
    } else if (arm64) {
      direct_arm64_free(prog);
    } else {
      direct_x64_free(prog);
    }
    return 2;
  }
  const char *rt_obj_name = arm64 ? "librt_arm64.o" : "librt_x64.o";
  const char *wrap_src_name = "librt_wrap.S";
  const char *wrap_obj_name = "librt_wrap.o";
  char rt_obj[LANG_RT_PATH_MAX];
  char wrap_src[LANG_RT_PATH_MAX];
  char wrap_obj[LANG_RT_PATH_MAX];
  if (rt_join_path(workdir, rt_obj_name, rt_obj, sizeof(rt_obj)) != 0 ||
      rt_join_path(workdir, wrap_src_name, wrap_src, sizeof(wrap_src)) != 0 ||
      rt_join_path(workdir, wrap_obj_name, wrap_obj, sizeof(wrap_obj)) != 0) {
    fprintf(stderr, "lang: error: temporary path too long\n");
    (void)rmdir(workdir);
    free(workdir);
    if (backend_kind == 1 && arm64) {
      fast_arm64_free(prog);
    } else if (backend_kind == 1) {
      fast_dev_free(prog);
    } else if (arm64) {
      direct_arm64_free(prog);
    } else {
      direct_x64_free(prog);
    }
    return 2;
  }
  int result = 1;
  int wrc = rt_write_text_file(wrap_src, arm64 ? kRtWrapArm64 : kRtWrapX64);
  if (wrc == 0) {
    wrc = rt_append_text_file(wrap_src,
                              arm64 ? kRtWrapConcArm64 : kRtWrapConcX64);
  }
  if (wrc == 0) {
    wrc = rt_append_text_file(wrap_src,
                              arm64 ? kRtWrapBoxArm64 : kRtWrapBoxX64);
  }
  if (wrc != 0) {
    result = wrc;
    goto cleanup;
  }
  int arc = rt_assemble_file(arm64, rt_src, rt_obj, rt_obj_name);
  if (arc != 0) {
    result = arc;
    goto cleanup;
  }
  arc = rt_assemble_file(arm64, wrap_src, wrap_obj, wrap_obj_name);
  if (arc != 0) {
    result = arc;
    goto cleanup;
  }
  char *rt_data = NULL;
  size_t rt_len = 0;
  char *wrap_data = NULL;
  size_t wrap_len = 0;
  if (read_whole_file(rt_obj, &rt_data, &rt_len) != 0) {
    fprintf(stderr, "lang: error: cannot read assembled runtime object: %s\n",
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  if (read_whole_file(wrap_obj, &wrap_data, &wrap_len) != 0) {
    fprintf(stderr, "lang: error: cannot read runtime wrapper object: %s\n",
            strerror(errno));
    free(rt_data);
    result = 2;
    goto cleanup;
  }
  LangLinkInput inputs[3];
  inputs[0].data = prog;
  inputs[0].size = prog_len;
  inputs[0].name = "prog.o";
  inputs[1].data = (const uint8_t *)rt_data;
  inputs[1].size = rt_len;
  inputs[1].name = rt_obj_name;
  inputs[2].data = (const uint8_t *)wrap_data;
  inputs[2].size = wrap_len;
  inputs[2].name = wrap_obj_name;
  LangLinkOptions opts;
  lang_link_options_init(&opts);
  opts.output_kind = LANG_LINK_OUTPUT_EXECUTABLE;
  opts.entry_mode = LANG_LINK_ENTRY_AUTO;
  opts.options = LANG_LINK_OPT_SECTION_TABLE | LANG_LINK_OPT_SYMBOL_TABLE;
  if (min_size != 0) {
    opts.link_flags |= LANG_LINK_FLAG_GC_SECTIONS | LANG_LINK_FLAG_ICF;
  }
  uint8_t *img = NULL;
  size_t img_len = 0;
  int lrc = lang_link_objects(inputs, 3u, &opts, &img, &img_len);
  if (lrc != LANG_LINK_OK) {
    fprintf(stderr, "lang: error: shared-runtime link failed (%s)\n",
            lang_link_error_name(lrc));
    result = (lrc == LANG_LINK_ERR_IO || lrc == LANG_LINK_ERR_INVALID) ? 2
                                                                       : 1;
  } else {
    result = atomic_write_buffer(out_path, img, img_len, 0755u, "executable");
    lang_link_free(img);
  }
  free(rt_data);
  free(wrap_data);
cleanup:
  (void)unlink(rt_obj);
  (void)unlink(wrap_src);
  (void)unlink(wrap_obj);
  (void)rmdir(workdir);
  free(workdir);
  if (backend_kind == 1 && arm64) {
    fast_arm64_free(prog);
  } else if (backend_kind == 1) {
    fast_dev_free(prog);
  } else if (arm64) {
    direct_arm64_free(prog);
  } else {
    direct_x64_free(prog);
  }
  return result;
}

/* ---------------------------------------------------------------------- */
/* Emit callbacks                                                         */
/* ---------------------------------------------------------------------- */

typedef struct {
  const LangIrModule *irm;
} ModuleEmitCtx;

static int write_ir_text(FILE *out, void *ctx) {
  const ModuleEmitCtx *c = (const ModuleEmitCtx *)ctx;
  return lang_ir_emit_text(c->irm, out);
}

typedef struct {
  const LangIrModule *irm;
  int opt_level;
  LangIrIssueList *issues;
} LlvmEmitCtx;

static int write_llvm_text(FILE *out, void *ctx) {
  const LlvmEmitCtx *c = (const LlvmEmitCtx *)ctx;
  return lang_emit_llvm(c->irm, out, c->opt_level, c->issues);
}

typedef struct {
  const LangIrModule *irm;
  LangIrIssueList *issues;
} AsmEmitCtx;

static int write_direct_asm(FILE *out, void *ctx) {
  const AsmEmitCtx *c = (const AsmEmitCtx *)ctx;
  return direct_x64_emit_asm(c->irm, out, c->issues);
}

static int write_arm64_asm(FILE *out, void *ctx) {
  const AsmEmitCtx *c = (const AsmEmitCtx *)ctx;
  return direct_arm64_emit_asm(c->irm, out, c->issues);
}

static int write_fast_asm(FILE *out, void *ctx) {
  const AsmEmitCtx *c = (const AsmEmitCtx *)ctx;
  return fast_dev_emit_asm(c->irm, out, c->issues);
}

static int write_fast_arm64_asm(FILE *out, void *ctx) {
  const AsmEmitCtx *c = (const AsmEmitCtx *)ctx;
  return fast_arm64_emit_asm(c->irm, out, c->issues);
}

/* ---------------------------------------------------------------------- */
/* Public API: IR / LLVM emit                                             */
/* ---------------------------------------------------------------------- */

int lang_emit_ir_file_opts_path(const char *path, int opt_level, int json,
                                int min_size, const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  ModuleEmitCtx ctx = {irm};
  int erc = write_stream_output(out_path, 0644u, write_ir_text, &ctx, "IR");
  if (erc == 1) {
    fprintf(stderr, "lang: error: failed to write IR\n");
  }
  lang_ir_module_free(irm);
  return erc;
}

int lang_emit_ir_file_opts(const char *path, int opt_level, int json,
                           int min_size) {
  return lang_emit_ir_file_opts_path(path, opt_level, json, min_size, NULL);
}

int lang_emit_ir_file_opt(const char *path, int opt_level, int json) {
  return lang_emit_ir_file_opts(path, opt_level, json, 0);
}

int lang_emit_ir_file(const char *path, int json) {
  return lang_emit_ir_file_opt(path, 1, json);
}

int lang_emit_llvm_file_opts_path(const char *path, int opt_level, int json,
                                  int min_size, const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LlvmEmitCtx ctx = {irm, opt_level, &issues};
  int erc = write_stream_output(out_path, 0644u, write_llvm_text, &ctx,
                                "LLVM IR");
  if (erc == 1) {
    int drc = print_issues(&issues, path, json);
    if (drc != 0) {
      erc = drc;
    }
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc;
}

int lang_emit_llvm_file_opts(const char *path, int opt_level, int json,
                             int min_size) {
  return lang_emit_llvm_file_opts_path(path, opt_level, json, min_size, NULL);
}

int lang_emit_llvm_file_opt(const char *path, int opt_level, int json) {
  return lang_emit_llvm_file_opts(path, opt_level, json, 0);
}

/* Thin wrapper over the deterministic LLVM release pipeline. */
int lang_build_llvm_file(const char *path, const char *out_path, int opt_level,
                         int json) {
  if (path == NULL || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  (void)json;
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangLlvmPipelineOptions opts;
  lang_llvm_pipeline_options_init(&opts);
  opts.opt_level = opt_level;
  return lang_llvm_pipeline_build_path(path, out_path, &opts, NULL);
}

/* ---------------------------------------------------------------------- */
/* Public API: direct x86-64 emit and build                               */
/* ---------------------------------------------------------------------- */

int lang_emit_asm_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  AsmEmitCtx ctx = {irm, &issues};
  int erc = write_stream_output(out_path, 0644u, write_direct_asm, &ctx,
                                "assembly");
  if (erc == 1) {
    int drc = print_issues(&issues, path, json);
    if (drc != 0) {
      erc = drc;
    }
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc;
}

int lang_emit_asm_file_opts(const char *path, int opt_level, int json,
                            int min_size) {
  return lang_emit_asm_file_opts_path(path, opt_level, json, min_size, NULL);
}

int lang_emit_asm_file_opt(const char *path, int opt_level, int json) {
  return lang_emit_asm_file_opts(path, opt_level, json, 0);
}

static int emit_direct_binary_to(const char *path, int opt_level, int json,
                                 int want_obj, int min_size,
                                 const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int erc;
  if (want_obj) {
    erc = direct_x64_emit_object(irm, &buf, &len, &issues);
  } else if (min_size != 0) {
    erc = direct_x64_emit_executable_min_size(irm, &buf, &len, &issues);
  } else {
    erc = direct_x64_emit_executable(irm, &buf, &len, &issues);
  }
  int wrc = 0;
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    wrc = drc != 0 ? drc : 1;
  } else if (out_path == NULL) {
    wrc = write_stdout_bytes(buf, len, want_obj ? "object" : "executable");
  } else {
    wrc = atomic_write_buffer(out_path, buf, len, want_obj ? 0644u : 0755u,
                              want_obj ? "object" : "executable");
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return wrc;
}

int lang_emit_obj_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path) {
  return emit_direct_binary_to(path, opt_level, json, 1, min_size, out_path);
}

int lang_emit_elf_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path) {
  return emit_direct_binary_to(path, opt_level, json, 0, min_size, out_path);
}

int lang_emit_obj_file_opts(const char *path, int opt_level, int json,
                            int min_size) {
  return lang_emit_obj_file_opts_path(path, opt_level, json, min_size, NULL);
}

int lang_emit_elf_file_opts(const char *path, int opt_level, int json,
                            int min_size) {
  return lang_emit_elf_file_opts_path(path, opt_level, json, min_size, NULL);
}

int lang_emit_obj_file_opt(const char *path, int opt_level, int json) {
  return lang_emit_obj_file_opts(path, opt_level, json, 0);
}

int lang_emit_elf_file_opt(const char *path, int opt_level, int json) {
  return lang_emit_elf_file_opts(path, opt_level, json, 0);
}

/* Concurrency and Box runtime entry points are provided by the shared
 * runtime (librt_x64.S/librt_arm64.S) plus its adapter wrappers; modules that
 * reference them cannot use the self-contained single-threaded inline
 * runtime. Select shared linkage automatically for executable builds. */
static int ir_requires_shared_runtime(const LangIrModule *irm) {
  if (irm == NULL) {
    return 0;
  }
  for (size_t i = 0; i < irm->n_funcs; i++) {
    const LangIrFunction *fn = &irm->funcs[i];
    if (fn->is_extern && fn->name != NULL) {
      if (strncmp(fn->name, "__lang_", 7u) == 0 ||
          strncmp(fn->name, "lang_rt_", 8u) == 0) {
        return 1;
      }
    }
    for (size_t j = 0; j < fn->n_instrs; j++) {
      const LangIrInstr *in = &fn->instrs[j];
      if (in->op == LIR_CALL_BUILTIN &&
          lang_ir_os_builtin_symbol(in->a) != NULL) {
        return 1;
      }
    }
  }
  return 0;
}

int lang_build_direct_file_runtime(const char *path, const char *out_path,
                                   int opt_level, int json, int min_size,
                                   int runtime_mode) {
  if (path == NULL || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  if (runtime_mode != LANG_RUNTIME_INLINE &&
      runtime_mode != LANG_RUNTIME_SHARED) {
    fprintf(stderr, "lang: error: unknown runtime mode %d\n", runtime_mode);
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  if (runtime_mode == LANG_RUNTIME_INLINE &&
      ir_requires_shared_runtime(irm)) {
    runtime_mode = LANG_RUNTIME_SHARED;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int result = 0;
  if (runtime_mode == LANG_RUNTIME_SHARED) {
    int erc = rt_emit_and_link_shared(irm, out_path, 0, 0, min_size, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : erc;
    } else {
      result = 0;
    }
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    int erc = min_size != 0
                  ? direct_x64_emit_executable_min_size(irm, &buf, &len,
                                                        &issues)
                  : direct_x64_emit_executable(irm, &buf, &len, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : 1;
    } else {
      result = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
    }
    direct_x64_free(buf);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return result;
}

int lang_build_direct_file_ex(const char *path, const char *out_path,
                              int opt_level, int json, int min_size) {
  return lang_build_direct_file_runtime(path, out_path, opt_level, json,
                                        min_size, LANG_RUNTIME_INLINE);
}

int lang_build_direct_file(const char *path, const char *out_path, int opt_level,
                           int json) {
  return lang_build_direct_file_ex(path, out_path, opt_level, json, 0);
}

int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json) {
  return lang_build_direct_file(path, out_path, opt_level, json);
}

/* ---------------------------------------------------------------------- */
/* Public API: arm64 emit and build                                       */
/* ---------------------------------------------------------------------- */

int lang_emit_arm64_asm_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  AsmEmitCtx ctx = {irm, &issues};
  int erc = write_stream_output(out_path, 0644u, write_arm64_asm, &ctx,
                                "AArch64 assembly");
  if (erc == 1) {
    int drc = print_issues(&issues, path, json);
    if (drc != 0) {
      erc = drc;
    }
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc;
}

int lang_emit_arm64_asm_file_opts(const char *path, int opt_level, int json,
                                  int min_size) {
  return lang_emit_arm64_asm_file_opts_path(path, opt_level, json, min_size,
                                            NULL);
}

static int emit_arm64_binary_to(const char *path, int opt_level, int json,
                                int want_obj, int min_size,
                                const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int wrc = 0;
  /* Concurrency/Box modules need the shared runtime: `--emit=elf` routes
   * through the same automatic shared-runtime link as `lang build`, and
   * `--emit=obj` emits the shared-runtime ABI object so the only unresolved
   * references are the `lang_rt_*`/`__lang_*` runtime entry points. */
  int shared = ir_requires_shared_runtime(irm);
  if (!want_obj && shared) {
    char *tmp_path = NULL;
    const char *target = out_path;
    if (target == NULL) {
      if (make_temp_path(temp_dir(), "lang-arm64-elf-", &tmp_path) != 0) {
        fprintf(stderr,
                "lang: error: cannot create temp output for shared runtime: "
                "%s\n",
                strerror(errno));
        lang_ir_issues_free(&issues);
        lang_ir_module_free(irm);
        return 2;
      }
      target = tmp_path;
    }
    int erc = rt_emit_and_link_shared(irm, target, 1, 0, min_size, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      wrc = drc != 0 ? drc : erc;
    } else if (out_path == NULL) {
      char *file_buf = NULL;
      if (read_whole_file(target, &file_buf, &len) != 0) {
        fprintf(stderr, "lang: error: failed to read temp executable: %s\n",
                strerror(errno));
        wrc = 2;
      } else {
        wrc = write_stdout_bytes((const uint8_t *)file_buf, len,
                                 "executable");
      }
      free(file_buf);
    }
    if (tmp_path != NULL) {
      (void)unlink(tmp_path);
      free(tmp_path);
    }
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return wrc;
  }
  int erc = want_obj
                ? (shared ? direct_arm64_emit_object_runtime(
                                irm, 0, 1, &buf, &len, &issues)
                          : direct_arm64_emit_object(irm, &buf, &len, &issues))
                : direct_arm64_emit_executable(irm, &buf, &len, &issues);
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    wrc = drc != 0 ? drc : 1;
  } else if (out_path == NULL) {
    wrc = write_stdout_bytes(buf, len, want_obj ? "object" : "executable");
  } else {
    wrc = atomic_write_buffer(out_path, buf, len, want_obj ? 0644u : 0755u,
                              want_obj ? "object" : "executable");
  }
  direct_arm64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return wrc;
}

int lang_emit_arm64_obj_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path) {
  return emit_arm64_binary_to(path, opt_level, json, 1, min_size, out_path);
}

int lang_emit_arm64_elf_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path) {
  return emit_arm64_binary_to(path, opt_level, json, 0, min_size, out_path);
}

int lang_emit_arm64_obj_file_opts(const char *path, int opt_level, int json,
                                  int min_size) {
  return lang_emit_arm64_obj_file_opts_path(path, opt_level, json, min_size,
                                            NULL);
}

int lang_emit_arm64_elf_file_opts(const char *path, int opt_level, int json,
                                  int min_size) {
  return lang_emit_arm64_elf_file_opts_path(path, opt_level, json, min_size,
                                            NULL);
}

int lang_build_arm64_file_runtime(const char *path, const char *out_path,
                                  int opt_level, int json, int min_size,
                                  int runtime_mode) {
  if (path == NULL || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  if (runtime_mode != LANG_RUNTIME_INLINE &&
      runtime_mode != LANG_RUNTIME_SHARED) {
    fprintf(stderr, "lang: error: unknown runtime mode %d\n", runtime_mode);
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  if (runtime_mode == LANG_RUNTIME_INLINE &&
      ir_requires_shared_runtime(irm)) {
    runtime_mode = LANG_RUNTIME_SHARED;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int result = 0;
  if (runtime_mode == LANG_RUNTIME_SHARED) {
    int erc = rt_emit_and_link_shared(irm, out_path, 1, 0, min_size, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : erc;
    }
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    int erc = direct_arm64_emit_executable(irm, &buf, &len, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : 1;
    } else {
      result = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
    }
    direct_arm64_free(buf);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return result;
}

int lang_build_arm64_file(const char *path, const char *out_path, int opt_level,
                          int json, int min_size) {
  return lang_build_arm64_file_runtime(path, out_path, opt_level, json,
                                       min_size, LANG_RUNTIME_INLINE);
}

/* ---------------------------------------------------------------------- */
/* Public API: fast development backend                                   */
/* ---------------------------------------------------------------------- */

/* Emit a freestanding fast executable; --min-size selects the compact layout
 * without a section table or debug metadata. */
static int emit_fast_executable(const LangIrModule *irm, int min_size,
                                uint8_t **buf, size_t *len,
                                LangIrIssueList *issues) {
  if (min_size != 0) {
    return fast_dev_emit_compact_executable(irm, buf, len, issues);
  }
  return fast_dev_emit_executable(irm, buf, len, issues);
}

int lang_build_fast_file_runtime(const char *path, const char *out_path,
                                 int opt_level, int json, int min_size,
                                 int runtime_mode) {
  if (path == NULL || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  if (runtime_mode != LANG_RUNTIME_INLINE &&
      runtime_mode != LANG_RUNTIME_SHARED) {
    fprintf(stderr, "lang: error: unknown runtime mode %d\n", runtime_mode);
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  if (runtime_mode == LANG_RUNTIME_INLINE &&
      ir_requires_shared_runtime(irm)) {
    runtime_mode = LANG_RUNTIME_SHARED;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int result = 0;
  if (runtime_mode == LANG_RUNTIME_SHARED) {
    int erc = rt_emit_and_link_shared(irm, out_path, 0, 1, min_size, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : erc;
    }
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    int erc = emit_fast_executable(irm, min_size, &buf, &len, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : 1;
    } else {
      result = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
    }
    fast_dev_free(buf);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return result;
}

int lang_build_fast_file(const char *path, const char *out_path, int opt_level,
                         int json, int min_size) {
  return lang_build_fast_file_runtime(path, out_path, opt_level, json,
                                      min_size, LANG_RUNTIME_INLINE);
}

int lang_emit_fast_asm_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  AsmEmitCtx ctx = {irm, &issues};
  int erc = write_stream_output(out_path, 0644u, write_fast_asm, &ctx,
                                "assembly");
  if (erc == 1) {
    int drc = print_issues(&issues, path, json);
    if (drc != 0) {
      erc = drc;
    }
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc;
}

int lang_emit_fast_obj_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int erc = fast_dev_emit_object(irm, &buf, &len, &issues);
  int wrc = 0;
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    wrc = drc != 0 ? drc : 1;
  } else if (out_path == NULL) {
    wrc = write_stdout_bytes(buf, len, "object");
  } else {
    wrc = atomic_write_buffer(out_path, buf, len, 0644u, "object");
  }
  fast_dev_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return wrc;
}

int lang_emit_fast_elf_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int erc = emit_fast_executable(irm, min_size, &buf, &len, &issues);
  int wrc = 0;
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    wrc = drc != 0 ? drc : 1;
  } else if (out_path == NULL) {
    wrc = write_stdout_bytes(buf, len, "executable");
  } else {
    wrc = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
  }
  fast_dev_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return wrc;
}


/* ---------------------------------------------------------------------- */
/* Public API: fast AArch64 backend slice                                 */
/* ---------------------------------------------------------------------- */

int lang_build_fast_arm64_file_runtime(const char *path, const char *out_path,
                                       int opt_level, int json, int min_size,
                                       int runtime_mode) {
  if (path == NULL || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  if (runtime_mode != LANG_RUNTIME_INLINE &&
      runtime_mode != LANG_RUNTIME_SHARED) {
    fprintf(stderr, "lang: error: unknown runtime mode %d\n", runtime_mode);
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  if (runtime_mode == LANG_RUNTIME_INLINE &&
      ir_requires_shared_runtime(irm)) {
    runtime_mode = LANG_RUNTIME_SHARED;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int result = 0;
  if (runtime_mode == LANG_RUNTIME_SHARED) {
    int erc = rt_emit_and_link_shared(irm, out_path, 1, 1, min_size, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : erc;
    }
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    int erc = fast_arm64_emit_executable(irm, &buf, &len, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : 1;
    } else {
      result = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
    }
    fast_arm64_free(buf);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return result;
}

int lang_emit_fast_arm64_asm_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  AsmEmitCtx ctx = {irm, &issues};
  int erc = write_stream_output(out_path, 0644u, write_fast_arm64_asm, &ctx,
                                "assembly");
  if (erc == 1) {
    int drc = print_issues(&issues, path, json);
    if (drc != 0) {
      erc = drc;
    }
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc;
}

static int emit_fast_arm64_binary_to(const char *path, int opt_level, int json,
                                     int want_obj, int min_size,
                                     const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  /* Concurrency/Box modules need the shared runtime: `--emit=elf` routes
   * through the same automatic shared-runtime link as `lang build`, and
   * `--emit=obj` emits the shared-runtime ABI object so the only unresolved
   * references are the `lang_rt_*`/`__lang_*` runtime entry points. */
  int shared = ir_requires_shared_runtime(irm);
  if (!want_obj && shared) {
    char *tmp_path = NULL;
    const char *target = out_path;
    if (target == NULL) {
      if (make_temp_path(temp_dir(), "lang-fast-arm64-elf-", &tmp_path) !=
          0) {
        fprintf(stderr,
                "lang: error: cannot create temp output for shared runtime: "
                "%s\n",
                strerror(errno));
        lang_ir_issues_free(&issues);
        lang_ir_module_free(irm);
        return 2;
      }
      target = tmp_path;
    }
    int erc = rt_emit_and_link_shared(irm, target, 1, 1, min_size, &issues);
    int wrc = 0;
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      wrc = drc != 0 ? drc : erc;
    } else if (out_path == NULL) {
      char *file_buf = NULL;
      if (read_whole_file(target, &file_buf, &len) != 0) {
        fprintf(stderr, "lang: error: failed to read temp executable: %s\n",
                strerror(errno));
        wrc = 2;
      } else {
        wrc = write_stdout_bytes((const uint8_t *)file_buf, len,
                                 "executable");
      }
      free(file_buf);
    }
    if (tmp_path != NULL) {
      (void)unlink(tmp_path);
      free(tmp_path);
    }
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return wrc;
  }
  int erc = want_obj
                ? (shared ? fast_arm64_emit_object_runtime(irm, 0, 1, &buf,
                                                           &len, &issues)
                          : fast_arm64_emit_object(irm, &buf, &len, &issues))
                : fast_arm64_emit_executable(irm, &buf, &len, &issues);
  int wrc = 0;
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    wrc = drc != 0 ? drc : 1;
  } else if (out_path == NULL) {
    wrc = write_stdout_bytes(buf, len, want_obj ? "object" : "executable");
  } else {
    wrc = atomic_write_buffer(out_path, buf, len, want_obj ? 0644u : 0755u,
                              want_obj ? "object" : "executable");
  }
  fast_arm64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return wrc;
}

int lang_emit_fast_arm64_obj_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path) {
  return emit_fast_arm64_binary_to(path, opt_level, json, 1, min_size,
                                   out_path);
}

int lang_emit_fast_arm64_elf_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path) {
  return emit_fast_arm64_binary_to(path, opt_level, json, 0, min_size,
                                   out_path);
}

/* ---------------------------------------------------------------------- */
/* Native execution helpers                                               */
/* ---------------------------------------------------------------------- */

static int make_cloexec_pipe(int fds[2]) {
  if (pipe(fds) != 0) {
    return -1;
  }
  if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 ||
      fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
    int saved = errno;
    (void)close(fds[0]);
    (void)close(fds[1]);
    errno = saved;
    return -1;
  }
  return 0;
}

static int wait_child_retry(pid_t pid, int *status) {
  for (;;) {
    pid_t w = waitpid(pid, status, 0);
    if (w == pid) {
      return 0;
    }
    if (w < 0 && errno == EINTR) {
      continue;
    }
    return -1;
  }
}

/* Read an errno reported by a child whose exec failed. Returns the errno, or
 * 0 when the pipe closed cleanly (exec succeeded). */
static int read_exec_errno(int read_fd) {
  uint8_t buf[sizeof(int)];
  size_t got = 0;
  while (got < sizeof(buf)) {
    ssize_t n = read(read_fd, buf + got, sizeof(buf) - got);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (n == 0) {
      break;
    }
    got += (size_t)n;
  }
  if (got != sizeof(buf)) {
    return 0;
  }
  int code = 0;
  memcpy(&code, buf, sizeof(code));
  return code;
}

static int run_binary_and_wait_opts(char *exe_path, FILE *err_sink) {
  int pipefd[2];
  if (make_cloexec_pipe(pipefd) != 0) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: cannot create exec-status pipe: %s\n",
            strerror(saved));
    return 2;
  }
  pid_t pid = fork();
  if (pid < 0) {
    int saved = errno;
    fprintf(stderr, "lang: error: fork failed: %s\n", strerror(saved));
    (void)close(pipefd[0]);
    (void)close(pipefd[1]);
    return 2;
  }
  if (pid == 0) {
    (void)close(pipefd[0]);
    if (err_sink != NULL) {
      (void)dup2(fileno(err_sink), STDERR_FILENO);
    }
    char *argv[2];
    argv[0] = exe_path;
    argv[1] = NULL;
    execv(exe_path, argv);
    int err = errno != 0 ? errno : EIO;
    const uint8_t *bytes = (const uint8_t *)&err;
    size_t off = 0;
    while (off < sizeof(err)) {
      ssize_t n = write(pipefd[1], bytes + off, sizeof(err) - off);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      off += (size_t)n;
    }
    _exit(127);
  }
  (void)close(pipefd[1]);
  int exec_errno = read_exec_errno(pipefd[0]);
  (void)close(pipefd[0]);
  if (exec_errno != 0) {
    int status = 0;
    (void)wait_child_retry(pid, &status);
    fprintf(stderr, "lang: error: cannot execute '%s': %s\n", exe_path,
            strerror(exec_errno));
    return 2;
  }
  int status = 0;
  int rc = 1;
  if (wait_child_retry(pid, &status) != 0) {
    fprintf(stderr, "lang: error: waitpid failed: %s\n", strerror(errno));
    rc = 2;
  } else if (WIFEXITED(status)) {
    rc = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    rc = 128 + WTERMSIG(status);
  } else {
    rc = 1;
  }
  return rc;
}

static int run_binary_and_wait(char *exe_path) {
  return run_binary_and_wait_opts(exe_path, NULL);
}

int lang_run_native_file(const char *path, int json) {
  char *tmp_out = NULL;
  if (make_temp_path(temp_dir(), "lang-run-", &tmp_out) != 0) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: cannot create temp path: %s\n",
            strerror(saved));
    return 2;
  }
  int brc = lang_build_file(path, tmp_out, 0, json);
  if (brc != 0) {
    (void)unlink(tmp_out);
    free(tmp_out);
    return brc;
  }
  int rc = run_binary_and_wait(tmp_out);
  (void)unlink(tmp_out);
  free(tmp_out);
  return rc;
}

int lang_run_native_test_item(const LangModule *mod, const char *path,
                              const char *src, size_t src_len,
                              size_t item_index, int json,
                              int *out_exit_code, char *out_trap_code,
                              size_t out_trap_cap) {
  if (out_exit_code != NULL) {
    *out_exit_code = 1;
  }
  if (out_trap_code != NULL && out_trap_cap > 0) {
    out_trap_code[0] = '\0';
  }
  if (mod == NULL || path == NULL || (src == NULL && src_len > 0)) {
    return 2;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_test_module(mod, src, src_len, item_index, &irm,
                                &issues) != 0) {
    int drc = print_issues(&issues, path, json);
    lang_ir_issues_free(&issues);
    return drc != 0 ? drc : 1;
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_set_source_path(irm, path);
  lang_ir_issues_init(&issues);
  if (lang_ir_get_layout_mode() != LANG_IR_LAYOUT_DECL) {
    if (lang_ir_layout_module(irm, lang_ir_get_layout_mode(), &issues,
                              NULL) != 0) {
      int drc = print_issues(&issues, path, json);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return drc != 0 ? drc : 1;
    }
  }
  if (lang_ir_verify_module(irm, &issues) != 0) {
    int drc = print_issues(&issues, path, json);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return drc != 0 ? drc : 1;
  }
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int erc = direct_x64_emit_executable(irm, &buf, &len, &issues);
  int result = 0;
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    result = drc != 0 ? drc : 1;
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  if (result != 0) {
    direct_x64_free(buf);
    return result;
  }
  char *tmp_out = NULL;
  if (make_temp_path(temp_dir(), "lang-test-", &tmp_out) != 0) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: cannot create temp path: %s\n",
            strerror(saved));
    direct_x64_free(buf);
    return 2;
  }
  int wrc = atomic_write_buffer(tmp_out, buf, len, 0755u, "executable");
  direct_x64_free(buf);
  if (wrc != 0) {
    (void)unlink(tmp_out);
    free(tmp_out);
    return wrc;
  }
  FILE *err_sink = tmpfile();
  int rc = run_binary_and_wait_opts(tmp_out, err_sink);
  (void)unlink(tmp_out);
  free(tmp_out);
  if (rc == 2) {
    if (err_sink != NULL) {
      (void)fclose(err_sink);
    }
    return 2;
  }
  if (out_exit_code != NULL) {
    *out_exit_code = rc;
  }
  if (err_sink != NULL) {
    char errbuf[1024];
    size_t got = 0;
    if (fseek(err_sink, 0, SEEK_SET) == 0) {
      got = fread(errbuf, 1, sizeof(errbuf) - 1u, err_sink);
    }
    errbuf[got] = '\0';
    (void)fclose(err_sink);
    if (got > 0) {
      (void)fwrite(errbuf, 1, got, stderr);
      fflush(stderr);
    }
    if (out_trap_code != NULL && out_trap_cap > 0 && rc == 101) {
      const char *p = strstr(errbuf, "[R");
      if (p != NULL && p[2] != '\0' && p[3] != '\0' && p[4] != '\0' &&
          p[5] != '\0') {
        (void)snprintf(out_trap_code, out_trap_cap, "%.5s", p + 1);
      } else {
        p = strstr(errbuf, "trap: R");
        if (p != NULL && p[6] != '\0' && p[7] != '\0' && p[8] != '\0' &&
            p[9] != '\0') {
          (void)snprintf(out_trap_code, out_trap_cap, "%.5s", p + 6);
        }
      }
    }
  }
  return 0;
}
