#define _POSIX_C_SOURCE 200809L

#include "build.h"
#include "llvm_pipeline.h"

#include "../codegen/emit_llvm.h"
#include "../backend/direct_x64.h"
#include "../backend/arm64_direct.h"
#include "../backend/fast_dev.h"
#include "../frontend/frontend.h"
#include "../frontend/loader.h"
#include "../ir/ir.h"
#include "../ir/min_size.h"
#include "../ir/optimize.h"
#include "../ir/verify.h"

#include <errno.h>
#include <fcntl.h>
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

int lang_build_direct_file_ex(const char *path, const char *out_path,
                              int opt_level, int json, int min_size) {
  if (path == NULL || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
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
  int erc = min_size != 0
                ? direct_x64_emit_executable_min_size(irm, &buf, &len,
                                                      &issues)
                : direct_x64_emit_executable(irm, &buf, &len, &issues);
  int result = 0;
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    result = drc != 0 ? drc : 1;
  } else {
    result = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  direct_x64_free(buf);
  return result;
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
  int erc = want_obj
                ? direct_arm64_emit_object(irm, &buf, &len, &issues)
                : direct_arm64_emit_executable(irm, &buf, &len, &issues);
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

int lang_build_arm64_file(const char *path, const char *out_path, int opt_level,
                          int json, int min_size) {
  if (path == NULL || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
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
  int erc = direct_arm64_emit_executable(irm, &buf, &len, &issues);
  int result = 0;
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    result = drc != 0 ? drc : 1;
  } else {
    result = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  direct_arm64_free(buf);
  return result;
}

/* ---------------------------------------------------------------------- */
/* Public API: fast development backend                                   */
/* ---------------------------------------------------------------------- */

int lang_build_fast_file(const char *path, const char *out_path, int opt_level,
                         int json, int min_size) {
  if (path == NULL || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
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
  int erc = fast_dev_emit_executable(irm, &buf, &len, &issues);
  int result = 0;
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    result = drc != 0 ? drc : 1;
  } else {
    result = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  fast_dev_free(buf);
  return result;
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
