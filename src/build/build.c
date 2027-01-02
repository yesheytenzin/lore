#define _POSIX_C_SOURCE 200809L

#include "build.h"
#include "../query/source_graph.h"
#include "c_header.h"
#include "link_pipeline.h"
#include "llvm_pipeline.h"

#include "../codegen/emit_llvm.h"
#include "../backend/direct_x64.h"
#include "../backend/arm64_direct.h"
#include "../backend/riscv64_direct.h"
#include "../backend/fast_dev.h"
#include "../backend/fast_arm64.h"
#include "../frontend/frontend.h"
#include "../frontend/loader.h"
#include "../frontend/par.h"
#include "build_cache.h"
#include "../ir/ir.h"
#include "../ir/layout.h"
#include "../ir/min_size.h"
#include "../ir/optimize.h"
#include "../ir/profile.h"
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

static unsigned g_build_jobs = 1u;
static char *g_ir_profile_path = NULL;
static char *g_profile_out_path = NULL;
static int atomic_write_buffer(const char *out_path, const uint8_t *buf,
                               size_t len, unsigned mode, const char *what);

void lang_build_set_jobs(unsigned jobs) { g_build_jobs = jobs < 1u ? 1u : jobs; }

unsigned lang_build_jobs(void) { return g_build_jobs; }

void lang_build_set_ir_profile(const char *path) {
  free(g_ir_profile_path);
  g_ir_profile_path = NULL;
  if (path != NULL && path[0] != '\0') {
    size_t n = strlen(path);
    g_ir_profile_path = (char *)malloc(n + 1u);
    if (g_ir_profile_path != NULL) {
      memcpy(g_ir_profile_path, path, n + 1u);
    }
  }
}

void lang_build_set_profile_out(const char *path) {
  free(g_profile_out_path);
  g_profile_out_path = NULL;
  if (path != NULL && path[0] != '\0') {
    size_t n = strlen(path);
    g_profile_out_path = (char *)malloc(n + 1u);
    if (g_profile_out_path != NULL) {
      memcpy(g_profile_out_path, path, n + 1u);
    }
  }
}

const char *lang_build_profile_out(void) { return g_profile_out_path; }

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

/* Read a source input through the active source query graph when one is
 * installed (build/emit), otherwise directly from disk. */
static int read_source_file(const char *path, char **out_buf,
                            size_t *out_len) {
  return lang_sgraph_read_active(path, out_buf, out_len);
}

/* Parse, load imports, inject builtins, and type-check one source file.
 * On success returns 0 with out_prog/out_src owned by the caller. On
 * failure prints the diagnostic and returns 1 with *out_rc set to the CLI
 * result code. */
static int load_program_only(const char *path, int json, unsigned parse_jobs,
                             LangProgram **out_prog, char **out_src,
                             size_t *out_len, int *out_rc) {
  *out_prog = NULL;
  *out_src = NULL;
  *out_len = 0;
  *out_rc = 1;
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file\n");
    *out_rc = 2;
    return 1;
  }
  char *src = NULL;
  size_t src_len = 0;
  int rr = read_source_file(path, &src, &src_len);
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
    *out_rc = drc != 0 ? drc : 1;
    return 1;
  }
  if (rr != 0) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(saved));
    *out_rc = 2;
    return 1;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  if (lang_program_load_source_jobs(path, src, src_len, parse_jobs, &prog,
                                  &diag) != 0) {
    int drc = print_diag(&diag, src, src_len, json);
    free(src);
    *out_rc = drc != 0 ? drc : 1;
    return 1;
  }
  *out_prog = prog;
  *out_src = src;
  *out_len = src_len;
  return 0;
}

static int check_loaded_program(const char *path, LangProgram *prog,
                                const char *src, size_t src_len, int json,
                                int *out_rc) {
  *out_rc = 1;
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
    *out_rc = drc != 0 ? drc : 1;
    return 1;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  if (lang_check_module(mod, &diag) != 0) {
    int drc = print_diag(&diag, src, src_len, json);
    *out_rc = drc != 0 ? drc : 1;
    return 1;
  }
  return 0;
}

static int load_checked_program(const char *path, int json,
                                LangProgram **out_prog, char **out_src,
                                size_t *out_len, int *out_rc) {
  LangProgram *prog = NULL;
  char *src = NULL;
  size_t src_len = 0;
  int lrc = 0;
  if (load_program_only(path, json, g_build_jobs, &prog, &src, &src_len,
                        &lrc) != 0) {
    *out_rc = lrc;
    return 1;
  }
  int crc = 0;
  if (check_loaded_program(path, prog, src, src_len, json, &crc) != 0) {
    lang_program_free(prog);
    free(src);
    *out_rc = crc;
    return 1;
  }
  *out_prog = prog;
  *out_src = src;
  *out_len = src_len;
  return 0;
}

/* Type-check an already loaded program, lower, verify and optionally
 * optimize/layout/min-size it. Returns 0 on success with *out_ir; on failure
 * prints diagnostics and returns the CLI result code. Caller owns prog/src. */
static int compile_program_to_ir(const char *path, LangProgram *prog,
                                 const char *src, size_t src_len,
                                 int opt_level, int json, int min_size,
                                 LangIrModule **out_ir) {
  if (out_ir != NULL) {
    *out_ir = NULL;
  }
  int crc = 0;
  if (check_loaded_program(path, prog, src, src_len, json, &crc) != 0) {
    return crc;
  }
  LangModule *mod = lang_program_module(prog);
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_module(mod, src, src_len, &irm, &issues) != 0) {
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
  if (g_ir_profile_path != NULL && opt_level < 1) {
    (void)lang_ir_issue_add(&issues, "E0372", NULL, SIZE_MAX,
                            "profile-guided IR layout requires -O1..-O3");
    int drc = print_issues(&issues, path, json);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return drc != 0 ? drc : 1;
  }
  if (opt_level >= 1) {
    LangIrProfile *profile = NULL;
    if (g_ir_profile_path != NULL &&
        lang_ir_profile_parse_file(g_ir_profile_path, &profile, &issues) != 0) {
      int drc = print_issues(&issues, path, json);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return drc != 0 ? drc : 1;
    }
    int orc = lang_ir_optimize_module_profile_opts(
        irm, opt_level, profile, &issues, NULL,
        g_profile_out_path != NULL);
    lang_ir_profile_free(profile);
    if (orc != 0) {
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
  if (g_profile_out_path != NULL) {
    if (lang_ir_instrument_profile(irm, g_profile_out_path, &issues) != 0 ||
        lang_ir_verify_module(irm, &issues) != 0) {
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

/* Parse, inject builtins, type-check, lower, verify and optionally optimize.
 * On success returns 0 and sets *out_ir (caller frees with
 * lang_ir_module_free). */
static int compile_to_ir_opts(const char *path, int opt_level, int json,
                              int min_size, LangIrModule **out_ir) {
  if (out_ir != NULL) {
    *out_ir = NULL;
  }
  LangProgram *prog = NULL;
  char *src = NULL;
  size_t src_len = 0;
  int lrc = 0;
  if (load_program_only(path, json, g_build_jobs, &prog, &src, &src_len,
                        &lrc) != 0) {
    return lrc;
  }
  int rc = compile_program_to_ir(path, prog, src, src_len, opt_level, json,
                                 min_size, out_ir);
  lang_program_free(prog);
  free(src);
  return rc;
}

/* ---------------------------------------------------------------------- */
/* Build cache helpers                                                    */
/* ---------------------------------------------------------------------- */

#define NATIVE_CACHE_PATH_MAX 4096

typedef struct NativeCacheFingerprint {
  char toolchain_path[NATIVE_CACHE_PATH_MAX];
  char runtime_path[NATIVE_CACHE_PATH_MAX];
  char pgo_profile_path[NATIVE_CACHE_PATH_MAX];
  char tag[1024];
} NativeCacheFingerprint;

static void native_fill_cache_toolchain(LangBuildCacheOptions *o,
                                        NativeCacheFingerprint *fp,
                                        int backend);

typedef struct CachedBuildCtx {
  LangProgram *prog;
  char *src;
  size_t src_len;
  LangBuildCacheOptions opts;
  NativeCacheFingerprint fp;
  unsigned char key[32];
  int key_valid;
  const char *unit_path;
  LangBuildCacheStatus status;
  uint8_t *cached_data;
  size_t cached_len;
  const char *artifact;
} CachedBuildCtx;

static void cached_ctx_free(CachedBuildCtx *ctx) {
  if (ctx == NULL) {
    return;
  }
  if (ctx->prog != NULL) {
    lang_program_free(ctx->prog);
  }
  free(ctx->src);
  free(ctx->cached_data);
  memset(ctx, 0, sizeof(*ctx));
}

static void cached_opts_init(LangBuildCacheOptions *o,
                             NativeCacheFingerprint *fp, int backend,
                             int target, int opt_level, int min_size,
                             int runtime_mode) {
  memset(o, 0, sizeof(*o));
  if (fp != NULL) {
    memset(fp, 0, sizeof(*fp));
  }
  o->backend = backend;
  o->target = target;
  o->opt_level = opt_level;
  o->min_size = min_size != 0;
  o->runtime_mode = runtime_mode;
  o->layout_mode = (int)lang_ir_get_layout_mode();
  o->debug_mode = 0;
  o->ir_profile_path = g_ir_profile_path;
  o->profile_out_path = g_profile_out_path;
  o->sysroot = getenv("LANG_SYSROOT");
  o->extra_tag = "native";
  native_fill_cache_toolchain(o, fp, backend);
}

/* Load the program graph (parse only) and consult the cache. On a cache hit
 * the cached artifact is installed atomically at out_path and *out_done is set
 * to 1. On a miss/stale/corrupt/disabled miss *out_done is 0 and ctx keeps the
 * loaded program for compilation. Returns 0 or a CLI result code. */
static int cached_build_prepare(const char *path, int json, int backend,
                                int target, int opt_level, int min_size,
                                int runtime_mode, const char *artifact,
                                const char *out_path, unsigned out_mode,
                                CachedBuildCtx *ctx, int *out_done) {
  memset(ctx, 0, sizeof(*ctx));
  *out_done = 0;
  ctx->artifact = artifact;
  ctx->status = LANG_BUILD_CACHE_DISABLED;
  int lrc = 0;
  if (load_program_only(path, json, g_build_jobs, &ctx->prog, &ctx->src,
                        &ctx->src_len, &lrc) != 0) {
    return lrc;
  }
  ctx->unit_path = lang_program_module_path(ctx->prog, 0);
  if (ctx->unit_path == NULL) {
    ctx->unit_path = path;
  }
  cached_opts_init(&ctx->opts, &ctx->fp, backend, target, opt_level, min_size,
                   runtime_mode);
  if (lang_build_cache_compute_key(ctx->prog, &ctx->opts, ctx->key) == 0) {
    ctx->key_valid = 1;
  }
  if (lang_build_cache_is_enabled() && ctx->key_valid) {
    uint8_t *data = NULL;
    size_t len = 0;
    LangBuildCacheStatus st = LANG_BUILD_CACHE_MISS;
    if (lang_build_cache_fetch(ctx->key, artifact, ctx->unit_path, &data,
                               &len, &st) == 0) {
      ctx->status = st;
      if (st == LANG_BUILD_CACHE_HIT) {
        int wrc = atomic_write_buffer(out_path, data, len, out_mode,
                                      strcmp(artifact, "object") == 0
                                          ? "object"
                                          : "executable");
        free(data);
        if (wrc != 0) {
          lang_build_cache_record(artifact, ctx->unit_path, ctx->prog,
                                  &ctx->opts, ctx->key, st, len, 0);
          cached_ctx_free(ctx);
          return wrc;
        }
        lang_build_cache_record(artifact, ctx->unit_path, ctx->prog,
                                &ctx->opts, ctx->key, st, len, 0);
        cached_ctx_free(ctx);
        *out_done = 1;
        return 0;
      }
      ctx->cached_data = data;
      ctx->cached_len = len;
    }
  } else {
    ctx->status = LANG_BUILD_CACHE_DISABLED;
  }
  return 0;
}

static void cached_build_finish(CachedBuildCtx *ctx, const uint8_t *bytes,
                                size_t len, int relinked) {
  if (ctx == NULL) {
    return;
  }
  int stored = 0;
  if (ctx->key_valid && len > 0) {
    stored = 1;
  }
  if (stored) {
    (void)lang_build_cache_store(ctx->key, ctx->artifact, ctx->unit_path,
                                 bytes, len);
  }
  LangBuildCacheStatus rec_status = ctx->status;
  if (rec_status == LANG_BUILD_CACHE_HIT) {
    rec_status = LANG_BUILD_CACHE_MISS;
  }
  lang_build_cache_record(ctx->artifact, ctx->unit_path, ctx->prog,
                          &ctx->opts, ctx->key, rec_status, len, relinked);
}

static void cached_build_finish_file(CachedBuildCtx *ctx,
                                     const char *out_path, int relinked) {
  char *buf = NULL;
  size_t len = 0;
  if (read_whole_file(out_path, &buf, &len) != 0) {
    LangBuildCacheStatus rec_status = ctx->status;
    lang_build_cache_record(ctx->artifact, ctx->unit_path, ctx->prog,
                            &ctx->opts, ctx->key, rec_status, 0, relinked);
    return;
  }
  cached_build_finish(ctx, (const uint8_t *)buf, len, relinked);
  free(buf);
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
/* Cached standalone emit wrappers                                        */
/* ---------------------------------------------------------------------- */

typedef int (*EmitPathFn)(const char *path, int opt_level, int json,
                          int min_size, const char *out_path);

static int cached_emit_path(const char *path, int opt_level, int json,
                            int min_size, const char *out_path, int backend,
                            int target, const char *artifact,
                            const char *tag, unsigned out_mode,
                            const char *what, EmitPathFn raw_fn) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangProgram *prog = NULL;
  char *src = NULL;
  size_t src_len = 0;
  int lrc = 0;
  if (load_program_only(path, json, g_build_jobs, &prog, &src, &src_len,
                        &lrc) != 0) {
    return lrc;
  }
  const char *unit = lang_program_module_path(prog, 0);
  if (unit == NULL) {
    unit = path;
  }
  NativeCacheFingerprint fp;
  LangBuildCacheOptions opts;
  cached_opts_init(&opts, &fp, backend, target, opt_level, min_size, 0);
  opts.extra_tag = tag;
  unsigned char key[32];
  int key_valid = lang_build_cache_compute_key(prog, &opts, key) == 0;
  LangBuildCacheStatus status = LANG_BUILD_CACHE_DISABLED;
  if (lang_build_cache_is_enabled() && key_valid) {
    uint8_t *data = NULL;
    size_t len = 0;
    LangBuildCacheStatus st = LANG_BUILD_CACHE_MISS;
    if (lang_build_cache_fetch(key, artifact, unit, &data, &len, &st) == 0) {
      status = st;
      if (st == LANG_BUILD_CACHE_HIT) {
        int wrc = out_path == NULL
                      ? write_stdout_bytes(data, len, what)
                      : atomic_write_buffer(out_path, data, len, out_mode,
                                            what);
        if (wrc == 0) {
          lang_build_cache_record(artifact, unit, prog, &opts, key, st, len,
                                  0);
        }
        free(data);
        lang_program_free(prog);
        free(src);
        return wrc;
      }
      free(data);
    }
  }
  int rc = 1;
  char *captured = NULL;
  size_t captured_len = 0;
  char *tmp_path = NULL;
  if (out_path == NULL && lang_build_cache_is_enabled() && key_valid) {
    if (make_temp_path(temp_dir(), "lang-emit-", &tmp_path) != 0) {
      fprintf(stderr, "lang: error: cannot create temporary output path: "
                      "%s\n", strerror(errno));
      return 2;
    }
    rc = raw_fn(path, opt_level, json, min_size, tmp_path);
    if (rc == 0) {
      if (read_whole_file(tmp_path, &captured, &captured_len) != 0) {
        fprintf(stderr, "lang: error: failed to read emitted output: %s\n",
                strerror(errno));
        rc = 2;
      }
    }
    (void)unlink(tmp_path);
    free(tmp_path);
  } else {
    rc = raw_fn(path, opt_level, json, min_size, out_path);
    if (rc == 0 && out_path != NULL && key_valid) {
      if (read_whole_file(out_path, &captured, &captured_len) != 0) {
        fprintf(stderr, "lang: error: failed to read emitted output '%s': "
                        "%s\n", out_path, strerror(errno));
        rc = 2;
      }
    }
  }
  if (rc != 0) {
    free(captured);
    lang_program_free(prog);
    free(src);
    return rc;
  }
  if (key_valid) {
    if (lang_build_cache_is_enabled() && captured != NULL) {
      (void)lang_build_cache_store(key, artifact, unit,
                                   (const uint8_t *)captured, captured_len);
    }
    lang_build_cache_record(artifact, unit, prog, &opts, key, status,
                            captured != NULL ? captured_len : 0, 0);
  }
  int wrc = 0;
  if (out_path == NULL && captured != NULL) {
    wrc = write_stdout_bytes((const uint8_t *)captured, captured_len, what);
  }
  free(captured);
  lang_program_free(prog);
  free(src);
  return wrc;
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

static int resolve_shared_runtime_source(int arch, char *out, size_t cap) {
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
  const char *rel = arch == 1 ? "src/runtime/librt_arm64.S"
                    : arch == 2 ? "src/runtime/librt_riscv64.S"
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
static int rt_collect_assemblers(int arch, RtToolList *list) {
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
  const char *cross_as = arch == 1 ? "aarch64-linux-gnu-as"
                         : arch == 2 ? "riscv64-linux-gnu-as" : NULL;
  const char *cross_gcc = arch == 1 ? "aarch64-linux-gnu-gcc"
                          : arch == 2 ? "riscv64-linux-gnu-gcc" : NULL;
  const char *cross_cc = arch == 1 ? "aarch64-linux-gnu-cc"
                         : arch == 2 ? "riscv64-linux-gnu-cc" : NULL;
  if (arch == 0) {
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
    char *p = cross_as != NULL ? rt_find_executable(cross_as) : NULL;
    if (p != NULL) {
      rt_tool_list_add(list, p, 1);
    }
  }
  const char *clang_env = getenv("CLANG");
  if (clang_env != NULL && clang_env[0] != '\0') {
    rt_tool_list_add(list, rt_find_executable(clang_env), 2);
  }
  rt_tool_list_add(list, rt_find_executable("clang"), 2);
  if (cross_gcc != NULL) {
    rt_tool_list_add(list, rt_find_executable(cross_gcc), 3);
  }
  if (cross_cc != NULL) {
    rt_tool_list_add(list, rt_find_executable(cross_cc), 3);
  }
  return list->n > 0;
}

static const char *cache_env_or_empty(const char *name) {
  const char *v = getenv(name);
  return v != NULL ? v : "";
}

static int cache_copy_exec_path(const char *name, char *out, size_t cap,
                                int require_path_only) {
  if (name == NULL || name[0] == '\0') {
    return 0;
  }
  char *p = rt_find_executable(name);
  if (p == NULL) {
    return 0;
  }
  (void)require_path_only;
  size_t n = strlen(p);
  if (n < cap) {
    memcpy(out, p, n + 1u);
    free(p);
    return 1;
  }
  free(p);
  return 0;
}

/* Silently fingerprint the toolchain inputs that can affect a native build:
 * the target shared-runtime source and the first assembler/compiler driver
 * selected by the shared-runtime assembler probe. Missing/invalid explicit
 * overrides are also represented in the tag so changing them invalidates. */
static void native_fill_cache_toolchain(LangBuildCacheOptions *o,
                                        NativeCacheFingerprint *fp,
                                        int backend) {
  if (o == NULL || fp == NULL) {
    return;
  }
  int arch = (backend == 2 || backend == 3) ? 1 : backend == 4 ? 2 : 0;
  fp->toolchain_path[0] = '\0';
  fp->runtime_path[0] = '\0';
  fp->pgo_profile_path[0] = '\0';
  {
    const char *env_src = getenv("LANG_RUNTIME_SRC");
    if (env_src != NULL && env_src[0] != '\0') {
      if (strlen(env_src) < sizeof(fp->runtime_path)) {
        memcpy(fp->runtime_path, env_src, strlen(env_src) + 1u);
      }
    } else {
      const char *rel = arch == 1 ? "src/runtime/librt_arm64.S"
                        : arch == 2 ? "src/runtime/librt_riscv64.S"
                                    : "src/runtime/librt_x64.S";
      char resolved[LANG_RT_PATH_MAX];
      const char *src = __FILE__;
      if (realpath(__FILE__, resolved) != NULL) {
        src = resolved;
      }
      char cwd[LANG_RT_PATH_MAX];
      char exe[LANG_RT_PATH_MAX];
      int found = 0;
      if (strlen(src) < sizeof(resolved)) {
        char dir[LANG_RT_PATH_MAX];
        size_t sl = strlen(src);
        if (sl < sizeof(dir)) {
          memcpy(dir, src, sl + 1u);
          char *slash = strrchr(dir, '/');
          if (slash != NULL) {
            *slash = '\0';
            found = rt_try_runtime_ancestors(dir, rel, fp->runtime_path,
                                             sizeof(fp->runtime_path));
          }
        }
      }
      if (!found && getcwd(cwd, sizeof(cwd)) != NULL) {
        found = rt_try_runtime_ancestors(cwd, rel, fp->runtime_path,
                                         sizeof(fp->runtime_path));
      }
      if (!found) {
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
        if (n > 0) {
          exe[(size_t)n] = '\0';
          char *slash = strrchr(exe, '/');
          if (slash != NULL) {
            *slash = '\0';
            found = rt_try_runtime_ancestors(exe, rel, fp->runtime_path,
                                             sizeof(fp->runtime_path));
          }
        }
      }
    }
    if (fp->runtime_path[0] != '\0') {
      o->runtime_path = fp->runtime_path;
    }
    const char *rt_as = getenv("LANG_RUNTIME_AS");
    int picked = 0;
    if (rt_as != NULL && rt_as[0] != '\0') {
      picked = cache_copy_exec_path(rt_as, fp->toolchain_path,
                                    sizeof(fp->toolchain_path), 0);
    } else if (arch == 0) {
      const char *as_env = getenv("AS");
      if (as_env != NULL && as_env[0] != '\0') {
        picked = cache_copy_exec_path(as_env, fp->toolchain_path,
                                      sizeof(fp->toolchain_path), 0);
      } else {
        picked = cache_copy_exec_path("as", fp->toolchain_path,
                                      sizeof(fp->toolchain_path), 0);
      }
      if (!picked) {
        const char *clang_env = getenv("CLANG");
        if (clang_env != NULL && clang_env[0] != '\0') {
          picked = cache_copy_exec_path(clang_env, fp->toolchain_path,
                                        sizeof(fp->toolchain_path), 0);
        } else {
          picked = cache_copy_exec_path("clang", fp->toolchain_path,
                                        sizeof(fp->toolchain_path), 0);
        }
      }
    } else {
      const char *as_env = getenv("AS");
      if (as_env != NULL && as_env[0] != '\0') {
        picked = cache_copy_exec_path(as_env, fp->toolchain_path,
                                      sizeof(fp->toolchain_path), 0);
      }
      if (!picked) {
        picked = cache_copy_exec_path(arch == 1 ? "aarch64-linux-gnu-as"
                                                : "riscv64-linux-gnu-as",
                                      fp->toolchain_path,
                                      sizeof(fp->toolchain_path), 0);
      }
      if (!picked) {
        const char *clang_env = getenv("CLANG");
        if (clang_env != NULL && clang_env[0] != '\0') {
          picked = cache_copy_exec_path(clang_env, fp->toolchain_path,
                                        sizeof(fp->toolchain_path), 0);
        } else {
          picked = cache_copy_exec_path("clang", fp->toolchain_path,
                                        sizeof(fp->toolchain_path), 0);
        }
      }
      if (!picked) {
        picked = cache_copy_exec_path(arch == 1 ? "aarch64-linux-gnu-gcc"
                                                : "riscv64-linux-gnu-gcc",
                                      fp->toolchain_path,
                                      sizeof(fp->toolchain_path), 0);
      }
    }
    if (fp->toolchain_path[0] != '\0') {
      o->toolchain_path = fp->toolchain_path;
    }
  }
  (void)snprintf(fp->tag, sizeof(fp->tag),
                 "rt-as=%.180s;as=%.180s;clang=%.180s;rt-src=%.180s;"
                 "rt=%.180s",
                 cache_env_or_empty("LANG_RUNTIME_AS"),
                 cache_env_or_empty("AS"), cache_env_or_empty("CLANG"),
                 cache_env_or_empty("LANG_RUNTIME_SRC"),
                 fp->runtime_path);
  o->toolchain_tag = fp->tag;
  o->pgo_profile_path = fp->pgo_profile_path[0] != '\0'
                            ? fp->pgo_profile_path
                            : NULL;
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
    ".size __lang_atomic_new_i64, .-__lang_atomic_new_i64\n"
;

static const char kRtWrapGuardX64[] =
    "  /* Linear mutex/rwlock guard wrappers (x86-64). */\n"
    ".globl __lang_mutex_guard_lock\n"
    ".type __lang_mutex_guard_lock,@function\n"
    "__lang_mutex_guard_lock:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  pushq %rbx\n"
    "  subq $8, %rsp\n"
    "  movq %rdi, %rbx\n"
    "  call lang_rt_mutex_lock\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  movq %rbx, %rax\n"
    "  addq $8, %rsp\n"
    "  popq %rbx\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_mutex_guard_lock, .-__lang_mutex_guard_lock\n"
    ".globl __lang_rwlock_read_guard\n"
    ".type __lang_rwlock_read_guard,@function\n"
    "__lang_rwlock_read_guard:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  pushq %rbx\n"
    "  subq $8, %rsp\n"
    "  movq %rdi, %rbx\n"
    "  call lang_rt_rwlock_read_lock\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  movq %rbx, %rax\n"
    "  btsq $62, %rax\n"
    "  addq $8, %rsp\n"
    "  popq %rbx\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_rwlock_read_guard, .-__lang_rwlock_read_guard\n"
    ".globl __lang_rwlock_write_guard\n"
    ".type __lang_rwlock_write_guard,@function\n"
    "__lang_rwlock_write_guard:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  pushq %rbx\n"
    "  subq $8, %rsp\n"
    "  movq %rdi, %rbx\n"
    "  call lang_rt_rwlock_write_lock\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  movq %rbx, %rax\n"
    "  addq $8, %rsp\n"
    "  popq %rbx\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_rwlock_write_guard, .-__lang_rwlock_write_guard\n"
    ".globl __lang_mutex_guard_get\n"
    ".type __lang_mutex_guard_get,@function\n"
    "__lang_mutex_guard_get:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_mutex_guard_get\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  xorl %eax, %eax\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_mutex_guard_get, .-__lang_mutex_guard_get\n"
    ".globl __lang_mutex_guard_set\n"
    ".type __lang_mutex_guard_set,@function\n"
    "__lang_mutex_guard_set:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_mutex_guard_set\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  xorl %eax, %eax\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_mutex_guard_set, .-__lang_mutex_guard_set\n"
    ".globl __lang_rwlock_guard_get\n"
    ".type __lang_rwlock_guard_get,@function\n"
    "__lang_rwlock_guard_get:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  btrq $62, %rdi\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_rwlock_guard_get\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  xorl %eax, %eax\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_rwlock_guard_get, .-__lang_rwlock_guard_get\n"
    ".globl __lang_rwlock_guard_set\n"
    ".type __lang_rwlock_guard_set,@function\n"
    "__lang_rwlock_guard_set:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  btq $62, %rdi\n"
    "  jc .L__lang_gc_rw_trap\n"
    "  btrq $62, %rdi\n"
    "  movq $8, %rdx\n"
    "  call lang_rt_rwlock_guard_set\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  xorl %eax, %eax\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_rwlock_guard_set, .-__lang_rwlock_guard_set\n";

static const char kRtWrapGuardTX64[] =
    ".globl __lang_mutex_guard_unlock\n"
    ".type __lang_mutex_guard_unlock,@function\n"
    "__lang_mutex_guard_unlock:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  call lang_rt_mutex_unlock\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  xorl %eax, %eax\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_mutex_guard_unlock, .-__lang_mutex_guard_unlock\n"
    ".globl __lang_mutex_guard_drop\n"
    ".type __lang_mutex_guard_drop,@function\n"
    "__lang_mutex_guard_drop:\n"
    "  jmp __lang_mutex_guard_unlock\n"
    ".size __lang_mutex_guard_drop, .-__lang_mutex_guard_drop\n"
    ".globl __lang_rwlock_guard_unlock\n"
    ".type __lang_rwlock_guard_unlock,@function\n"
    "__lang_rwlock_guard_unlock:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  btq $62, %rdi\n"
    "  jc .L__lang_gc_unlock_read\n"
    "  btrq $62, %rdi\n"
    "  call lang_rt_rwlock_write_unlock\n"
    "  jmp .L__lang_gc_unlock_check\n"
    ".L__lang_gc_unlock_read:\n"
    "  btrq $62, %rdi\n"
    "  call lang_rt_rwlock_read_unlock\n"
    ".L__lang_gc_unlock_check:\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_gc_fail_trap\n"
    "  xorl %eax, %eax\n"
    "  popq %rbp\n"
    "  ret\n"
    ".size __lang_rwlock_guard_unlock, .-__lang_rwlock_guard_unlock\n"
    ".globl __lang_rwlock_guard_drop\n"
    ".type __lang_rwlock_guard_drop,@function\n"
    "__lang_rwlock_guard_drop:\n"
    "  jmp __lang_rwlock_guard_unlock\n"
    ".size __lang_rwlock_guard_drop, .-__lang_rwlock_guard_drop\n"
    ".L__lang_gc_fail_trap:\n"
    "  leaq .L__lang_gc_code(%rip), %rdi\n"
    "  leaq .L__lang_gc_msg_fail(%rip), %rsi\n"
    "  jmp lang_rt_trap\n"
    ".L__lang_gc_rw_trap:\n"
    "  leaq .L__lang_gc_code(%rip), %rdi\n"
    "  leaq .L__lang_gc_msg_rw(%rip), %rsi\n"
    "  jmp lang_rt_trap\n"
    ".section .rodata\n"
    ".L__lang_gc_code:\n"
    "  .asciz \"R0006\"\n"
    ".L__lang_gc_msg_fail:\n"
    "  .asciz \"lock guard operation failed\"\n"
    ".L__lang_gc_msg_rw:\n"
    "  .asciz \"write through read guard\"\n"
    ".text\n";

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
    "  /* Concurrency guard wrappers: delayed spawn and timer handles. */\n"
    ".globl __lang_task_spawn_delayed\n"
    ".type __lang_task_spawn_delayed,@function\n"
    "__lang_task_spawn_delayed:\n"
    "  testq %rdx, %rdx\n"
    "  js .L__lang_guard_delay_trap\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  call lang_rt_task_spawn_delayed\n"
    "  popq %rbp\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_guard_resource_trap\n"
    "  ret\n"
    ".size __lang_task_spawn_delayed, .-__lang_task_spawn_delayed\n"
    ".globl __lang_timer_create\n"
    ".type __lang_timer_create,@function\n"
    "__lang_timer_create:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  leaq .L__lang_timer_box_free(%rip), %rdx\n"
    "  call lang_rt_timer_create_owned\n"
    "  popq %rbp\n"
    "  testq %rax, %rax\n"
    "  js .L__lang_guard_resource_trap\n"
    "  ret\n"
    ".size __lang_timer_create, .-__lang_timer_create\n"
    ".globl __lang_timer_arm\n"
    ".type __lang_timer_arm,@function\n"
    "__lang_timer_arm:\n"
    "  testq %rsi, %rsi\n"
    "  js .L__lang_guard_delay_trap\n"
    "  jmp lang_rt_timer_arm\n"
    ".size __lang_timer_arm, .-__lang_timer_arm\n"
    ".globl __lang_timer_join_timeout\n"
    ".type __lang_timer_join_timeout,@function\n"
    "__lang_timer_join_timeout:\n"
    "  testq %rsi, %rsi\n"
    "  js .L__lang_guard_delay_trap\n"
    "  jmp lang_rt_timer_join_timeout\n"
    ".size __lang_timer_join_timeout, .-__lang_timer_join_timeout\n"
    ".globl __lang_timer_scope_close\n"
    ".type __lang_timer_scope_close,@function\n"
    "__lang_timer_scope_close:\n"
    "  pushq %rbp\n"
    "  movq %rsp, %rbp\n"
    "  call lang_rt_timer_close\n"
    "  popq %rbp\n"
    "  testq %rax, %rax\n"
    "  jns .L__lang_timer_scope_close_ok\n"
    "  cmpq $-22, %rax\n"
    "  je .L__lang_timer_scope_close_ok\n"
    "  leaq .L__lang_guard_code_r0006(%rip), %rdi\n"
    "  leaq .L__lang_guard_msg_resource(%rip), %rsi\n"
    "  jmp lang_rt_trap\n"
    ".L__lang_timer_scope_close_ok:\n"
    "  xorl %eax, %eax\n"
    "  ret\n"
    ".size __lang_timer_scope_close, .-__lang_timer_scope_close\n"
    ".L__lang_timer_box_free:\n"
    "  testq %rdi, %rdi\n"
    "  jz .L__lang_timer_box_free_done\n"
    "  jmp lang_rt_free\n"
    ".L__lang_timer_box_free_done:\n"
    "  ret\n"
    ".L__lang_guard_delay_trap:\n"
    "  leaq .L__lang_guard_code_r0006(%rip), %rdi\n"
    "  leaq .L__lang_guard_msg_delay(%rip), %rsi\n"
    "  jmp lang_rt_trap\n"
    ".L__lang_guard_resource_trap:\n"
    "  leaq .L__lang_guard_code_r0006(%rip), %rdi\n"
    "  leaq .L__lang_guard_msg_resource(%rip), %rsi\n"
    "  jmp lang_rt_trap\n"
    ".section .rodata\n"
    ".L__lang_guard_code_r0006:\n"
    "  .asciz \"R0006\"\n"
    ".L__lang_guard_msg_delay:\n"
    "  .asciz \"invalid delay\"\n"
    ".L__lang_guard_msg_resource:\n"
    "  .asciz \"concurrency resource failure\"\n"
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


static const char kRtWrapRiscv[] =
    ".text\n"
    ".globl __lang_rt_str_concat\n"
    ".type __lang_rt_str_concat,@function\n"
    "__lang_rt_str_concat:\n"
    "  addi sp, sp, -32\n"
    "  sd ra, 24(sp)\n"
    "  mv t0, a0\n"
    "  mv t1, a1\n"
    "  ld a0, 0(t0)\n"
    "  ld a1, 8(t0)\n"
    "  ld a2, 0(t1)\n"
    "  ld a3, 8(t1)\n"
    "  call lang_rt_str_concat\n"
    "  sd a0, 0(sp)\n"
    "  sd a1, 8(sp)\n"
    "  li a0, 16\n"
    "  call lang_rt_alloc\n"
    "  beq a0, zero, .L__rv_concat_oom\n"
    "  ld t0, 0(sp)\n"
    "  ld t1, 8(sp)\n"
    "  sd t0, 0(a0)\n"
    "  sd t1, 8(a0)\n"
    "  ld ra, 24(sp)\n"
    "  addi sp, sp, 32\n"
    "  ret\n"
    ".L__rv_concat_oom:\n"
    "  la a0, .L__rv_msg_oom\n"
    "  call lang_rt_fatal\n"
    "  ebreak\n"
    ".size __lang_rt_str_concat, .-__lang_rt_str_concat\n"
    ".section .rodata\n"
    ".L__rv_msg_oom:\n"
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

static const char kRtWrapGuardArm64[] =
    "  /* Linear mutex/rwlock guard wrappers (AArch64). */\n"
    ".globl __lang_mutex_guard_lock\n"
    ".type __lang_mutex_guard_lock,%function\n"
    "__lang_mutex_guard_lock:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  str x19, [sp, #16]\n"
    "  mov x19, x0\n"
    "  bl lang_rt_mutex_lock\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, x19\n"
    "  ldr x19, [sp, #16]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_mutex_guard_lock, .-__lang_mutex_guard_lock\n"
    ".globl __lang_rwlock_read_guard\n"
    ".type __lang_rwlock_read_guard,%function\n"
    "__lang_rwlock_read_guard:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  str x19, [sp, #16]\n"
    "  mov x19, x0\n"
    "  bl lang_rt_rwlock_read_lock\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, x19\n"
    "  movz x9, #0x4000, lsl #48\n"
    "  orr x0, x0, x9\n"
    "  ldr x19, [sp, #16]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_rwlock_read_guard, .-__lang_rwlock_read_guard\n"
    ".globl __lang_rwlock_write_guard\n"
    ".type __lang_rwlock_write_guard,%function\n"
    "__lang_rwlock_write_guard:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  mov x29, sp\n"
    "  str x19, [sp, #16]\n"
    "  mov x19, x0\n"
    "  bl lang_rt_rwlock_write_lock\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, x19\n"
    "  ldr x19, [sp, #16]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n"
    ".size __lang_rwlock_write_guard, .-__lang_rwlock_write_guard\n"
    ".globl __lang_mutex_guard_get\n"
    ".type __lang_mutex_guard_get,%function\n"
    "__lang_mutex_guard_get:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  mov x2, #8\n"
    "  bl lang_rt_mutex_guard_get\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, #0\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n"
    ".size __lang_mutex_guard_get, .-__lang_mutex_guard_get\n"
    ".globl __lang_mutex_guard_set\n"
    ".type __lang_mutex_guard_set,%function\n"
    "__lang_mutex_guard_set:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  mov x2, #8\n"
    "  bl lang_rt_mutex_guard_set\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, #0\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n"
    ".size __lang_mutex_guard_set, .-__lang_mutex_guard_set\n"
    ".globl __lang_rwlock_guard_get\n"
    ".type __lang_rwlock_guard_get,%function\n"
    "__lang_rwlock_guard_get:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  movz x9, #0x4000, lsl #48\n"
    "  bic x0, x0, x9\n"
    "  mov x2, #8\n"
    "  bl lang_rt_rwlock_guard_get\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, #0\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n"
    ".size __lang_rwlock_guard_get, .-__lang_rwlock_guard_get\n"
    ".globl __lang_rwlock_guard_set\n"
    ".type __lang_rwlock_guard_set,%function\n"
    "__lang_rwlock_guard_set:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  movz x9, #0x4000, lsl #48\n"
    "  tst x0, x9\n"
    "  b.ne .L__lang_gc_rw_trap\n"
    "  bic x0, x0, x9\n"
    "  mov x2, #8\n"
    "  bl lang_rt_rwlock_guard_set\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, #0\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n"
    ".size __lang_rwlock_guard_set, .-__lang_rwlock_guard_set\n";

static const char kRtWrapGuardTArm64[] =
    ".globl __lang_mutex_guard_unlock\n"
    ".type __lang_mutex_guard_unlock,%function\n"
    "__lang_mutex_guard_unlock:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  bl lang_rt_mutex_unlock\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, #0\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n"
    ".size __lang_mutex_guard_unlock, .-__lang_mutex_guard_unlock\n"
    ".globl __lang_mutex_guard_drop\n"
    ".type __lang_mutex_guard_drop,%function\n"
    "__lang_mutex_guard_drop:\n"
    "  b __lang_mutex_guard_unlock\n"
    ".size __lang_mutex_guard_drop, .-__lang_mutex_guard_drop\n"
    ".globl __lang_rwlock_guard_unlock\n"
    ".type __lang_rwlock_guard_unlock,%function\n"
    "__lang_rwlock_guard_unlock:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  movz x9, #0x4000, lsl #48\n"
    "  tst x0, x9\n"
    "  b.ne .L__lang_gc_unlock_read\n"
    "  bic x0, x0, x9\n"
    "  bl lang_rt_rwlock_write_unlock\n"
    "  b .L__lang_gc_unlock_check\n"
    ".L__lang_gc_unlock_read:\n"
    "  bic x0, x0, x9\n"
    "  bl lang_rt_rwlock_read_unlock\n"
    ".L__lang_gc_unlock_check:\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_gc_fail_trap\n"
    "  mov x0, #0\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n"
    ".size __lang_rwlock_guard_unlock, .-__lang_rwlock_guard_unlock\n"
    ".globl __lang_rwlock_guard_drop\n"
    ".type __lang_rwlock_guard_drop,%function\n"
    "__lang_rwlock_guard_drop:\n"
    "  b __lang_rwlock_guard_unlock\n"
    ".size __lang_rwlock_guard_drop, .-__lang_rwlock_guard_drop\n"
    ".L__lang_gc_fail_trap:\n"
    "  adrp x0, .L__lang_gc_code\n"
    "  add x0, x0, :lo12:.L__lang_gc_code\n"
    "  adrp x1, .L__lang_gc_msg_fail\n"
    "  add x1, x1, :lo12:.L__lang_gc_msg_fail\n"
    "  b lang_rt_trap\n"
    ".L__lang_gc_rw_trap:\n"
    "  adrp x0, .L__lang_gc_code\n"
    "  add x0, x0, :lo12:.L__lang_gc_code\n"
    "  adrp x1, .L__lang_gc_msg_rw\n"
    "  add x1, x1, :lo12:.L__lang_gc_msg_rw\n"
    "  b lang_rt_trap\n"
    ".section .rodata\n"
    ".L__lang_gc_code:\n"
    "  .asciz \"R0006\"\n"
    ".L__lang_gc_msg_fail:\n"
    "  .asciz \"lock guard operation failed\"\n"
    ".L__lang_gc_msg_rw:\n"
    "  .asciz \"write through read guard\"\n"
    ".text\n"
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
    "  /* Concurrency guard wrappers: delayed spawn and timer handles. */\n"
    ".globl __lang_task_spawn_delayed\n"
    ".type __lang_task_spawn_delayed,%function\n"
    "__lang_task_spawn_delayed:\n"
    "  cmp x2, #0\n"
    "  b.lt .L__lang_guard_delay_trap\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  bl lang_rt_task_spawn_delayed\n"
    "  ldp x29, x30, [sp], #16\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_guard_resource_trap\n"
    "  ret\n"
    ".size __lang_task_spawn_delayed, .-__lang_task_spawn_delayed\n"
    ".globl __lang_timer_create\n"
    ".type __lang_timer_create,%function\n"
    "__lang_timer_create:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  adrp x2, .L__arm_timer_box_free\n"
    "  add x2, x2, :lo12:.L__arm_timer_box_free\n"
    "  bl lang_rt_timer_create_owned\n"
    "  ldp x29, x30, [sp], #16\n"
    "  cmp x0, #0\n"
    "  b.lt .L__lang_guard_resource_trap\n"
    "  ret\n"
    ".size __lang_timer_create, .-__lang_timer_create\n"
    ".globl __lang_timer_arm\n"
    ".type __lang_timer_arm,%function\n"
    "__lang_timer_arm:\n"
    "  cmp x1, #0\n"
    "  b.lt .L__lang_guard_delay_trap\n"
    "  b lang_rt_timer_arm\n"
    ".size __lang_timer_arm, .-__lang_timer_arm\n"
    ".globl __lang_timer_join_timeout\n"
    ".type __lang_timer_join_timeout,%function\n"
    "__lang_timer_join_timeout:\n"
    "  cmp x1, #0\n"
    "  b.lt .L__lang_guard_delay_trap\n"
    "  b lang_rt_timer_join_timeout\n"
    ".size __lang_timer_join_timeout, .-__lang_timer_join_timeout\n"
    ".globl __lang_timer_scope_close\n"
    ".type __lang_timer_scope_close,%function\n"
    "__lang_timer_scope_close:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  bl lang_rt_timer_close\n"
    "  ldp x29, x30, [sp], #16\n"
    "  cmp x0, #0\n"
    "  b.ge .L__arm_timer_scope_close_ok\n"
    "  cmn x0, #22\n"
    "  b.eq .L__arm_timer_scope_close_ok\n"
    "  adrp x0, .L__lang_guard_code_r0006\n"
    "  add x0, x0, :lo12:.L__lang_guard_code_r0006\n"
    "  adrp x1, .L__lang_guard_msg_resource\n"
    "  add x1, x1, :lo12:.L__lang_guard_msg_resource\n"
    "  b lang_rt_trap\n"
    ".L__arm_timer_scope_close_ok:\n"
    "  mov x0, #0\n"
    "  ret\n"
    ".size __lang_timer_scope_close, .-__lang_timer_scope_close\n"
    ".L__arm_timer_box_free:\n"
    "  cbz x0, .L__arm_timer_box_free_done\n"
    "  b lang_rt_free\n"
    ".L__arm_timer_box_free_done:\n"
    "  ret\n"
    ".L__lang_guard_delay_trap:\n"
    "  adrp x0, .L__lang_guard_code_r0006\n"
    "  add x0, x0, :lo12:.L__lang_guard_code_r0006\n"
    "  adrp x1, .L__lang_guard_msg_delay\n"
    "  add x1, x1, :lo12:.L__lang_guard_msg_delay\n"
    "  b lang_rt_trap\n"
    ".L__lang_guard_resource_trap:\n"
    "  adrp x0, .L__lang_guard_code_r0006\n"
    "  add x0, x0, :lo12:.L__lang_guard_code_r0006\n"
    "  adrp x1, .L__lang_guard_msg_resource\n"
    "  add x1, x1, :lo12:.L__lang_guard_msg_resource\n"
    "  b lang_rt_trap\n"
    ".section .rodata\n"
    ".L__lang_guard_code_r0006:\n"
    "  .asciz \"R0006\"\n"
    ".L__lang_guard_msg_delay:\n"
    "  .asciz \"invalid delay\"\n"
    ".L__lang_guard_msg_resource:\n"
    "  .asciz \"concurrency resource failure\"\n"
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
    const char *parts[4] = {arm64 ? kRtWrapConcArm64 : kRtWrapConcX64,
                            arm64 ? kRtWrapGuardArm64 : kRtWrapGuardX64,
                            arm64 ? kRtWrapGuardTArm64 : kRtWrapGuardTX64,
                            arm64 ? kRtWrapBoxArm64 : kRtWrapBoxX64};
    for (int i = 0; i < 4 && ok; i++) {
      size_t plen = strlen(parts[i]);
      ok = fwrite(parts[i], 1, plen, f) == plen;
    }
  }
  if (fclose(f) != 0) {
    ok = 0;
  }
  return ok ? 0 : 2;
}

static const char *rt_sysroot(void) {
  const char *sr = getenv("LANG_SYSROOT");
  return (sr != NULL && sr[0] != '\0') ? sr : NULL;
}

static int rt_assemble_file(int arch, const char *src, const char *obj,
                            const char *label) {
  RtToolList tools;
  if (!rt_collect_assemblers(arch, &tools)) {
    fprintf(stderr,
            "lang: error: no assembler available for shared runtime '%s' "
            "(need %s or clang; set LANG_RUNTIME_AS)\n",
            label, arch == 1 ? "aarch64-linux-gnu-as"
                   : arch == 2 ? "riscv64-linux-gnu-as" : "as");
    return 1;
  }
  int saw_exec_error = 0;
  for (size_t i = 0; i < tools.n; i++) {
    char *tool = tools.v[i].path;
    int kind = tools.v[i].kind;
    RtArgs a;
    memset(&a, 0, sizeof(a));
    rt_args_add(&a, tool);
    const char *sysroot = rt_sysroot();
    if (kind == 1) {
      if (arch == 0) {
        rt_args_add(&a, "--64");
      }
      rt_args_add(&a, "--fatal-warnings");
      rt_args_add(&a, "-o");
      rt_args_add(&a, obj);
      rt_args_add(&a, src);
    } else {
      if (kind == 2 && arch == 1) {
        rt_args_add(&a, "--target=aarch64-linux-gnu");
        rt_args_add(&a, "-nostdlib");
        rt_args_add(&a, "-ffreestanding");
      } else if (kind == 2 && arch == 2) {
        rt_args_add(&a, "--target=riscv64-linux-gnu");
        rt_args_add(&a, "-march=rv64ima");
        rt_args_add(&a, "-mabi=lp64");
        rt_args_add(&a, "-nostdlib");
        rt_args_add(&a, "-ffreestanding");
      }
      if (sysroot != NULL && kind != 1) {
        char sr_arg[4096];
        if (snprintf(sr_arg, sizeof(sr_arg), "--sysroot=%s", sysroot) >=
            (int)sizeof(sr_arg)) {
          rt_args_free(&a);
          rt_tool_list_free(&tools);
          fprintf(stderr, "lang: error: LANG_SYSROOT path is too long\n");
          return 2;
        }
        rt_args_add(&a, sr_arg);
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
                                   const char *out_path, int arch,
                                   int backend_kind, int min_size,
                                   LangIrIssueList *issues) {
  uint8_t *prog = NULL;
  size_t prog_len = 0;
  int erc;
  int arm64 = arch == 1;
  int riscv64 = arch == 2;
  const char *rt_obj_name = arm64 ? "librt_arm64.o"
                             : riscv64 ? "librt_riscv64.o" : "librt_x64.o";
  if (riscv64) {
    erc = direct_riscv64_emit_object_runtime(mod, 1, 1, &prog, &prog_len,
                                             issues);
  } else if (backend_kind == 1 && arm64) { /* fast arm64 slice */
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
  if (!resolve_shared_runtime_source(arch, rt_src, sizeof(rt_src))) {
    if (riscv64) {
      direct_riscv64_free(prog);
    } else if (backend_kind == 1 && arm64) {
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
    if (riscv64) {
      direct_riscv64_free(prog);
    } else if (backend_kind == 1 && arm64) {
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
    if (riscv64) {
      direct_riscv64_free(prog);
    } else if (backend_kind == 1 && arm64) {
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
  int wrc = 1;
  if (riscv64) {
    wrc = rt_write_text_file(wrap_src, kRtWrapRiscv);
  } else {
    wrc = rt_write_text_file(wrap_src, arm64 ? kRtWrapArm64 : kRtWrapX64);
    if (wrc == 0) {
      wrc = rt_append_text_file(wrap_src,
                                arm64 ? kRtWrapConcArm64 : kRtWrapConcX64);
    }
    if (wrc == 0) {
      wrc = rt_append_text_file(wrap_src,
                                arm64 ? kRtWrapGuardArm64 : kRtWrapGuardX64);
    }
    if (wrc == 0) {
      wrc = rt_append_text_file(wrap_src,
                                arm64 ? kRtWrapGuardTArm64 : kRtWrapGuardTX64);
    }
    if (wrc == 0) {
      wrc = rt_append_text_file(wrap_src,
                                arm64 ? kRtWrapBoxArm64 : kRtWrapBoxX64);
    }
  }
  if (wrc != 0) {
    result = wrc;
    goto cleanup;
  }
  int arc = rt_assemble_file(arch, rt_src, rt_obj, rt_obj_name);
  if (arc != 0) {
    result = arc;
    goto cleanup;
  }
  arc = rt_assemble_file(arch, wrap_src, wrap_obj, wrap_obj_name);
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
  if (riscv64) {
    direct_riscv64_free(prog);
  } else if (backend_kind == 1 && arm64) {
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

static int write_ir_json_text(FILE *out, void *ctx) {
  const ModuleEmitCtx *c = (const ModuleEmitCtx *)ctx;
  return lang_ir_emit_json(c->irm, out) == 0 ? 0 : 1;
}

typedef struct {
  const LangModule *mod;
  LangIrIssueList *issues;
} CHeaderEmitCtx;

static int write_c_header(FILE *out, void *ctx) {
  const CHeaderEmitCtx *c = (const CHeaderEmitCtx *)ctx;
  return lang_c_header_emit_module(c->mod, out, c->issues) == 0 ? 0 : 1;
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

static int write_riscv64_asm(FILE *out, void *ctx) {
  const AsmEmitCtx *c = (const AsmEmitCtx *)ctx;
  return direct_riscv64_emit_asm(c->irm, out, c->issues);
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

static int raw_emit_ir_file(const char *path, int opt_level, int json,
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

int lang_emit_ir_file_opts_path(const char *path, int opt_level, int json,
                                int min_size, const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 0, 0,
                          "emit-ir", "emit-ir", 0644u, "IR",
                          raw_emit_ir_file);
}

static int raw_emit_ir_json_file(const char *path, int opt_level, int json,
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
  int erc =
      write_stream_output(out_path, 0644u, write_ir_json_text, &ctx,
                                "IR JSON");
  if (erc == 1) {
    fprintf(stderr, "lang: error: failed to write IR JSON\n");
  }
  lang_ir_module_free(irm);
  return erc;
}

int lang_emit_ir_json_file_opts_path(const char *path, int opt_level,
                                     int json, int min_size,
                                     const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 0, 0,
                          "emit-ir-json", "emit-ir-json", 0644u, "IR JSON",
                          raw_emit_ir_json_file);
}

int lang_emit_ir_file_opts(const char *path, int opt_level, int json,
                           int min_size) {
  return lang_emit_ir_file_opts_path(path, opt_level, json, min_size, NULL);
}

static int raw_emit_c_header_file(const char *path, int opt_level, int json,
                                  int min_size, const char *out_path) {
  (void)opt_level;
  (void)min_size;
  int same = reject_same_path(path, out_path);
  if (same != 0) {
    return same;
  }
  LangProgram *prog = NULL;
  char *src = NULL;
  size_t src_len = 0;
  int lrc = 0;
  if (load_checked_program(path, json, &prog, &src, &src_len, &lrc) != 0) {
    return lrc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  CHeaderEmitCtx ctx = {lang_program_module(prog), &issues};
  int erc = write_stream_output(out_path, 0644u, write_c_header, &ctx,
                                "C header");
  if (erc == 1) {
    int drc = print_issues(&issues, path, json);
    if (drc != 0) {
      erc = drc;
    }
  }
  lang_ir_issues_free(&issues);
  lang_program_free(prog);
  free(src);
  return erc;
}

int lang_emit_c_header_file_opts_path(const char *path, int json,
                                      const char *out_path) {
  return cached_emit_path(path, 0, json, 0, out_path, 0, 0,
                          "emit-c-header", "emit-c-header", 0644u,
                          "C header", raw_emit_c_header_file);
}

int lang_emit_ir_file_opt(const char *path, int opt_level, int json) {
  return lang_emit_ir_file_opts(path, opt_level, json, 0);
}

int lang_emit_ir_file(const char *path, int json) {
  return lang_emit_ir_file_opt(path, 1, json);
}

static int raw_emit_llvm_text_file(const char *path, int opt_level, int json,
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

int lang_emit_llvm_file_opts_path(const char *path, int opt_level, int json,
                                  int min_size, const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 5, 0,
                          "emit-llvm-ir", "emit-llvm-ir", 0644u, "LLVM IR",
                          raw_emit_llvm_text_file);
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

static int raw_emit_direct_asm_file(const char *path, int opt_level, int json,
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

int lang_emit_asm_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 0, 0,
                          "emit-asm", "emit-asm", 0644u, "assembly",
                          raw_emit_direct_asm_file);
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

static int raw_emit_direct_obj_file(const char *path, int opt_level, int json,
                                    int min_size, const char *out_path) {
  return emit_direct_binary_to(path, opt_level, json, 1, min_size, out_path);
}

static int raw_emit_direct_elf_file(const char *path, int opt_level, int json,
                                    int min_size, const char *out_path) {
  return emit_direct_binary_to(path, opt_level, json, 0, min_size, out_path);
}

int lang_emit_obj_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 0, 0,
                          "emit-obj", "emit-obj", 0644u, "object",
                          raw_emit_direct_obj_file);
}

int lang_emit_elf_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 0, 0,
                          "emit-elf", "emit-elf", 0755u, "executable",
                          raw_emit_direct_elf_file);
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
  CachedBuildCtx ctx;
  int done = 0;
  int prc = cached_build_prepare(path, json, 0, 0, opt_level, min_size,
                                 runtime_mode, "executable", out_path, 0755u,
                                 &ctx, &done);
  if (prc != 0) {
    return prc;
  }
  if (done) {
    return 0;
  }
  LangIrModule *irm = NULL;
  int rc = compile_program_to_ir(path, ctx.prog, ctx.src, ctx.src_len,
                                 opt_level, json, min_size, &irm);
  if (rc != 0) {
    cached_ctx_free(&ctx);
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
  if (result == 0) {
    cached_build_finish_file(&ctx, out_path, 0);
  }
  cached_ctx_free(&ctx);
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

static int raw_emit_arm64_asm_file(const char *path, int opt_level, int json,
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

int lang_emit_arm64_asm_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 2, 1,
                          "emit-asm", "emit-arm64-asm", 0644u,
                          "AArch64 assembly", raw_emit_arm64_asm_file);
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

static int raw_emit_arm64_obj_file(const char *path, int opt_level, int json,
                                   int min_size, const char *out_path) {
  return emit_arm64_binary_to(path, opt_level, json, 1, min_size, out_path);
}

static int raw_emit_arm64_elf_file(const char *path, int opt_level, int json,
                                   int min_size, const char *out_path) {
  return emit_arm64_binary_to(path, opt_level, json, 0, min_size, out_path);
}

int lang_emit_arm64_obj_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 2, 1,
                          "emit-obj", "emit-arm64-obj", 0644u, "object",
                          raw_emit_arm64_obj_file);
}

int lang_emit_arm64_elf_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 2, 1,
                          "emit-elf", "emit-arm64-elf", 0755u, "executable",
                          raw_emit_arm64_elf_file);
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
  CachedBuildCtx ctx;
  int done = 0;
  int prc = cached_build_prepare(path, json, 2, 1, opt_level, min_size,
                                 runtime_mode, "executable", out_path, 0755u,
                                 &ctx, &done);
  if (prc != 0) {
    return prc;
  }
  if (done) {
    return 0;
  }
  LangIrModule *irm = NULL;
  int rc = compile_program_to_ir(path, ctx.prog, ctx.src, ctx.src_len,
                                 opt_level, json, min_size, &irm);
  if (rc != 0) {
    cached_ctx_free(&ctx);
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
  if (result == 0) {
    cached_build_finish_file(&ctx, out_path, 0);
  }
  cached_ctx_free(&ctx);
  return result;
}

int lang_build_arm64_file(const char *path, const char *out_path, int opt_level,
                          int json, int min_size) {
  return lang_build_arm64_file_runtime(path, out_path, opt_level, json,
                                       min_size, LANG_RUNTIME_INLINE);
}

/* ---------------------------------------------------------------------- */
/* Public API: direct RV64I emit and build                                */
/* ---------------------------------------------------------------------- */

static int raw_emit_riscv64_asm_file(const char *path, int opt_level,
                                     int json, int min_size,
                                     const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) return same;
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) return rc;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  AsmEmitCtx ctx = {irm, &issues};
  int erc = write_stream_output(out_path, 0644u, write_riscv64_asm, &ctx,
                                "RISC-V assembly");
  if (erc == 1) {
    int drc = print_issues(&issues, path, json);
    if (drc != 0) erc = drc;
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc;
}

int lang_emit_riscv64_asm_file_opts_path(const char *path, int opt_level,
                                         int json, int min_size,
                                         const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 4, 2,
                          "emit-asm", "emit-riscv64-asm", 0644u,
                          "RISC-V assembly", raw_emit_riscv64_asm_file);
}

static int emit_riscv64_binary_to(const char *path, int opt_level, int json,
                                  int want_obj, int min_size,
                                  const char *out_path) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  int same = reject_same_path(path, out_path);
  if (same != 0) return same;
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) return rc;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int wrc = 0;
  int shared = ir_requires_shared_runtime(irm);
  if (!want_obj && shared) {
    char *tmp_path = NULL;
    const char *target = out_path;
    if (target == NULL) {
      if (make_temp_path(temp_dir(), "lang-riscv64-elf-", &tmp_path) != 0) {
        fprintf(stderr,
                "lang: error: cannot create temp output for shared runtime: "
                "%s\n", strerror(errno));
        lang_ir_issues_free(&issues);
        lang_ir_module_free(irm);
        return 2;
      }
      target = tmp_path;
    }
    int erc = rt_emit_and_link_shared(irm, target, 2, 0, min_size, &issues);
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
                ? (shared ? direct_riscv64_emit_object_runtime(
                                irm, 0, 1, &buf, &len, &issues)
                          : direct_riscv64_emit_object(irm, &buf, &len,
                                                       &issues))
                : direct_riscv64_emit_executable(irm, &buf, &len, &issues);
  if (erc != 0) {
    int drc = print_issues(&issues, path, json);
    wrc = drc != 0 ? drc : 1;
  } else if (out_path == NULL) {
    wrc = write_stdout_bytes(buf, len, want_obj ? "object" : "executable");
  } else {
    wrc = atomic_write_buffer(out_path, buf, len, want_obj ? 0644u : 0755u,
                              want_obj ? "object" : "executable");
  }
  direct_riscv64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return wrc;
}

static int raw_emit_riscv64_obj_file(const char *path, int opt_level,
                                     int json, int min_size,
                                     const char *out_path) {
  return emit_riscv64_binary_to(path, opt_level, json, 1, min_size, out_path);
}

static int raw_emit_riscv64_elf_file(const char *path, int opt_level,
                                     int json, int min_size,
                                     const char *out_path) {
  return emit_riscv64_binary_to(path, opt_level, json, 0, min_size, out_path);
}

int lang_emit_riscv64_obj_file_opts_path(const char *path, int opt_level,
                                         int json, int min_size,
                                         const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 4, 2,
                          "emit-obj", "emit-riscv64-obj", 0644u, "object",
                          raw_emit_riscv64_obj_file);
}

int lang_emit_riscv64_elf_file_opts_path(const char *path, int opt_level,
                                         int json, int min_size,
                                         const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 4, 2,
                          "emit-elf", "emit-riscv64-elf", 0755u,
                          "executable", raw_emit_riscv64_elf_file);
}

int lang_build_riscv64_file_runtime(const char *path, const char *out_path,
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
  if (same != 0) return same;
  CachedBuildCtx ctx;
  int done = 0;
  int prc = cached_build_prepare(path, json, 4, 2, opt_level, min_size,
                                 runtime_mode, "executable", out_path,
                                 0755u, &ctx, &done);
  if (prc != 0) return prc;
  if (done) return 0;
  LangIrModule *irm = NULL;
  int rc = compile_program_to_ir(path, ctx.prog, ctx.src, ctx.src_len,
                                 opt_level, json, min_size, &irm);
  if (rc != 0) {
    cached_ctx_free(&ctx);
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
    int erc = rt_emit_and_link_shared(irm, out_path, 2, 0, min_size,
                                      &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : erc;
    }
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    int erc = direct_riscv64_emit_executable(irm, &buf, &len, &issues);
    if (erc != 0) {
      int drc = print_issues(&issues, path, json);
      result = drc != 0 ? drc : 1;
    } else {
      result = atomic_write_buffer(out_path, buf, len, 0755u, "executable");
    }
    direct_riscv64_free(buf);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  if (result == 0) {
    cached_build_finish_file(&ctx, out_path, 0);
  }
  cached_ctx_free(&ctx);
  return result;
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
  CachedBuildCtx ctx;
  int done = 0;
  int prc = cached_build_prepare(path, json, 1, 0, opt_level, min_size,
                                 runtime_mode, "executable", out_path, 0755u,
                                 &ctx, &done);
  if (prc != 0) {
    return prc;
  }
  if (done) {
    return 0;
  }
  LangIrModule *irm = NULL;
  int rc = compile_program_to_ir(path, ctx.prog, ctx.src, ctx.src_len,
                                 opt_level, json, min_size, &irm);
  if (rc != 0) {
    cached_ctx_free(&ctx);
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
  if (result == 0) {
    cached_build_finish_file(&ctx, out_path, 0);
  }
  cached_ctx_free(&ctx);
  return result;
}

int lang_build_fast_file(const char *path, const char *out_path, int opt_level,
                         int json, int min_size) {
  return lang_build_fast_file_runtime(path, out_path, opt_level, json,
                                      min_size, LANG_RUNTIME_INLINE);
}

static int raw_emit_fast_asm_file(const char *path, int opt_level, int json,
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

int lang_emit_fast_asm_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 1, 0,
                          "emit-asm", "emit-fast-asm", 0644u, "assembly",
                          raw_emit_fast_asm_file);
}

static int raw_emit_fast_obj_file(const char *path, int opt_level, int json,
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

int lang_emit_fast_obj_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 1, 0,
                          "emit-obj", "emit-fast-obj", 0644u, "object",
                          raw_emit_fast_obj_file);
}

static int raw_emit_fast_elf_file(const char *path, int opt_level, int json,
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

int lang_emit_fast_elf_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 1, 0,
                          "emit-elf", "emit-fast-elf", 0755u, "executable",
                          raw_emit_fast_elf_file);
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
  CachedBuildCtx ctx;
  int done = 0;
  int prc = cached_build_prepare(path, json, 3, 1, opt_level, min_size,
                                 runtime_mode, "executable", out_path, 0755u,
                                 &ctx, &done);
  if (prc != 0) {
    return prc;
  }
  if (done) {
    return 0;
  }
  LangIrModule *irm = NULL;
  int rc = compile_program_to_ir(path, ctx.prog, ctx.src, ctx.src_len,
                                 opt_level, json, min_size, &irm);
  if (rc != 0) {
    cached_ctx_free(&ctx);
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
  if (result == 0) {
    cached_build_finish_file(&ctx, out_path, 0);
  }
  cached_ctx_free(&ctx);
  return result;
}

static int raw_emit_fast_arm64_asm_file(const char *path, int opt_level,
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

int lang_emit_fast_arm64_asm_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 3, 1,
                          "emit-asm", "emit-fast-arm64-asm", 0644u,
                          "assembly", raw_emit_fast_arm64_asm_file);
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

static int raw_emit_fast_arm64_obj_file(const char *path, int opt_level,
                                        int json, int min_size,
                                        const char *out_path) {
  return emit_fast_arm64_binary_to(path, opt_level, json, 1, min_size,
                                   out_path);
}

static int raw_emit_fast_arm64_elf_file(const char *path, int opt_level,
                                        int json, int min_size,
                                        const char *out_path) {
  return emit_fast_arm64_binary_to(path, opt_level, json, 0, min_size,
                                   out_path);
}

int lang_emit_fast_arm64_obj_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 3, 1,
                          "emit-obj", "emit-fast-arm64-obj", 0644u,
                          "object", raw_emit_fast_arm64_obj_file);
}

int lang_emit_fast_arm64_elf_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path) {
  return cached_emit_path(path, opt_level, json, min_size, out_path, 3, 1,
                          "emit-elf", "emit-fast-arm64-elf", 0755u,
                          "executable", raw_emit_fast_arm64_elf_file);
}

/* ---------------------------------------------------------------------- */
/* Cached standalone PIE emit                                             */
/* ---------------------------------------------------------------------- */

static int raw_emit_pie_backend(const char *path, int opt_level, int json,
                                int min_size, const char *out_path,
                                int backend) {
  char *tmpl = NULL;
  if (make_temp_path(temp_dir(), "lang-pie-", &tmpl) != 0) {
    fprintf(stderr, "lang: error: cannot create temporary object: %s\n",
            strerror(errno));
    return 1;
  }
  int erc;
  if (backend == 1) {
    erc = raw_emit_fast_obj_file(path, opt_level, json, min_size, tmpl);
  } else if (backend == 2) {
    erc = raw_emit_arm64_obj_file(path, opt_level, json, min_size, tmpl);
  } else if (backend == 3) {
    erc = raw_emit_fast_arm64_obj_file(path, opt_level, json, min_size, tmpl);
  } else {
    erc = raw_emit_direct_obj_file(path, opt_level, json, min_size, tmpl);
  }
  if (erc != 0) {
    (void)unlink(tmpl);
    free(tmpl);
    return erc;
  }
  LangLinkOptions opts;
  lang_link_options_init(&opts);
  opts.output_kind = LANG_LINK_OUTPUT_PIE;
  if (min_size != 0) {
    opts.link_flags |= LANG_LINK_FLAG_GC_SECTIONS | LANG_LINK_FLAG_ICF;
  }
  const char *paths[1] = {tmpl};
  int rc;
  if (out_path != NULL) {
    rc = lang_link_files(paths, 1, &opts, out_path);
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    rc = lang_link_object_files(paths, 1, &opts, &buf, &len);
    if (rc == LANG_LINK_OK) {
      int wrc = write_stdout_bytes(buf, len, "pie executable");
      if (wrc != 0) {
        rc = LANG_LINK_ERR_IO;
      }
    }
    lang_link_free(buf);
  }
  (void)unlink(tmpl);
  free(tmpl);
  if (rc == LANG_LINK_OK) {
    return 0;
  }
  if (rc == LANG_LINK_ERR_IO || rc == LANG_LINK_ERR_INVALID) {
    return 2;
  }
  return 1;
}

static int raw_emit_pie_direct(const char *path, int opt_level, int json,
                               int min_size, const char *out_path) {
  return raw_emit_pie_backend(path, opt_level, json, min_size, out_path, 0);
}

static int raw_emit_pie_fast(const char *path, int opt_level, int json,
                             int min_size, const char *out_path) {
  return raw_emit_pie_backend(path, opt_level, json, min_size, out_path, 1);
}

static int raw_emit_pie_arm64(const char *path, int opt_level, int json,
                              int min_size, const char *out_path) {
  return raw_emit_pie_backend(path, opt_level, json, min_size, out_path, 2);
}

static int raw_emit_pie_fast_arm64(const char *path, int opt_level, int json,
                                   int min_size, const char *out_path) {
  return raw_emit_pie_backend(path, opt_level, json, min_size, out_path, 3);
}

int lang_emit_pie_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path,
                                 int backend) {
  if (backend == 1) {
    return cached_emit_path(path, opt_level, json, min_size, out_path, 1, 0,
                            "emit-pie", "emit-fast-pie", 0755u,
                            "pie executable", raw_emit_pie_fast);
  }
  if (backend == 2) {
    return cached_emit_path(path, opt_level, json, min_size, out_path, 2, 1,
                            "emit-pie", "emit-arm64-pie", 0755u,
                            "pie executable", raw_emit_pie_arm64);
  }
  if (backend == 3) {
    return cached_emit_path(path, opt_level, json, min_size, out_path, 3, 1,
                            "emit-pie", "emit-fast-arm64-pie", 0755u,
                            "pie executable", raw_emit_pie_fast_arm64);
  }
  return cached_emit_path(path, opt_level, json, min_size, out_path, 0, 0,
                          "emit-pie", "emit-direct-pie", 0755u,
                          "pie executable", raw_emit_pie_direct);
}

/* ---------------------------------------------------------------------- */
/* Multi-input native object emit cache + link                           */
/* ---------------------------------------------------------------------- */

typedef struct MultiLinkTask {
  const char *input;
  int is_source;
  int json;
  int backend;
  int opt_level;
  int min_size;
  char *obj_path;
  int rc;
  int has_diag;
  LangDiag diag;
  char *diag_src;
  size_t diag_src_len;
  int has_issues;
  LangIrIssueList issues;
  char io_msg[512];
  LangProgram *prog;
  LangBuildCacheOptions opts;
  NativeCacheFingerprint fp;
  unsigned char key[32];
  int key_valid;
  LangBuildCacheStatus status;
  size_t artifact_bytes;
} MultiLinkTask;

static int path_has_suffix(const char *path, const char *suffix) {
  size_t n = strlen(path);
  size_t m = strlen(suffix);
  return n >= m && strcmp(path + n - m, suffix) == 0;
}

static int multi_input_is_source(const char *path) {
  if (path == NULL) {
    return 0;
  }
  if (path_has_suffix(path, ".lore")) {
    return 1;
  }
  if (path_has_suffix(path, ".o") || path_has_suffix(path, ".obj") ||
      path_has_suffix(path, ".a") || path_has_suffix(path, ".so") ||
      path_has_suffix(path, ".dylib") || path_has_suffix(path, ".lo")) {
    return 0;
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return 1;
  }
  unsigned char magic[8];
  size_t got = fread(magic, 1u, sizeof(magic), f);
  (void)fclose(f);
  if (got >= 4u && magic[0] == 0x7fu && magic[1] == 'E' &&
      magic[2] == 'L' && magic[3] == 'F') {
    return 0;
  }
  if (got >= 8u && (memcmp(magic, "!<arch>\n", 8u) == 0 ||
                    memcmp(magic, "!<thin>\n", 8u) == 0)) {
    return 0;
  }
  return 1;
}

static char *multi_obj_path(const char *workdir, size_t index) {
  char name[64];
  int n = snprintf(name, sizeof(name), "m%zu.o", index);
  if (n < 0 || (size_t)n >= sizeof(name)) {
    return NULL;
  }
  size_t need = strlen(workdir) + 1u + strlen(name) + 1u;
  char *out = (char *)malloc(need);
  if (out == NULL) {
    return NULL;
  }
  (void)snprintf(out, need, "%s/%s", workdir, name);
  return out;
}

static void multi_capture_issues(MultiLinkTask *t, LangIrIssueList *issues) {
  t->has_issues = 1;
  t->issues = *issues;
  memset(issues, 0, sizeof(*issues));
  t->rc = 1;
}

static void multi_fail_diag(MultiLinkTask *t, const LangDiag *diag, char *src,
                            size_t src_len) {
  t->has_diag = 1;
  t->diag = *diag;
  t->diag_src = src;
  t->diag_src_len = src_len;
  t->rc = 1;
}

static void multi_task_free_result(MultiLinkTask *t) {
  if (t->prog != NULL) {
    lang_program_free(t->prog);
    t->prog = NULL;
  }
  if (t->has_issues) {
    lang_ir_issues_free(&t->issues);
    t->has_issues = 0;
  }
  free(t->diag_src);
  t->diag_src = NULL;
  free(t->obj_path);
  t->obj_path = NULL;
}

static void multi_task_compile(MultiLinkTask *t) {
  if (!t->is_source) {
    return;
  }
  t->status = LANG_BUILD_CACHE_DISABLED;
  char *src = NULL;
  size_t src_len = 0;
  int rr = read_source_file(t->input, &src, &src_len);
  if (rr != 0) {
    int saved = errno != 0 ? errno : EIO;
    if (rr == -2) {
      (void)snprintf(t->io_msg, sizeof(t->io_msg),
                     "%s: file exceeds maximum size (256 MiB)", t->input);
      t->rc = 1;
    } else {
      (void)snprintf(t->io_msg, sizeof(t->io_msg), "cannot read '%s': %s",
                     t->input, strerror(saved));
      t->rc = 2;
    }
    return;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  if (lang_program_load_source_jobs(t->input, src, src_len, 1u, &prog,
                                    &diag) != 0) {
    multi_fail_diag(t, &diag, src, src_len);
    return;
  }
  t->prog = prog;
  const char *unit = lang_program_module_path(prog, 0);
  if (unit == NULL) {
    unit = t->input;
  }
  cached_opts_init(&t->opts, &t->fp, t->backend,
                   t->backend == 2 || t->backend == 3 || t->backend == 4
                       ? (t->backend == 4 ? 2 : 1)
                       : 0,
                   t->opt_level, t->min_size, 0);
  t->opts.extra_tag = "object";
  if (lang_build_cache_compute_key(prog, &t->opts, t->key) == 0) {
    t->key_valid = 1;
  }
  if (lang_build_cache_is_enabled() && t->key_valid) {
    uint8_t *cdata = NULL;
    size_t clen = 0;
    LangBuildCacheStatus st = LANG_BUILD_CACHE_MISS;
    if (lang_build_cache_fetch(t->key, "object", unit, &cdata, &clen, &st) ==
        0) {
      t->status = st;
      if (st == LANG_BUILD_CACHE_HIT) {
        int wrc = atomic_write_buffer(t->obj_path, cdata, clen, 0644u,
                                      "object");
        free(cdata);
        free(src);
        t->artifact_bytes = clen;
        t->rc = wrc;
        return;
      }
      free(cdata);
    }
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
    (void)lang_diag_set(&oom, "E0000", t->input, sp,
                        "out of memory preparing builtins");
    multi_fail_diag(t, &oom, src, src_len);
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  lang_diag_init(&diag);
  if (lang_check_module(mod, &diag) != 0) {
    multi_fail_diag(t, &diag, src, src_len);
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_library_module(mod, src, src_len, &irm, &issues) != 0) {
    multi_capture_issues(t, &issues);
    free(src);
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  free(src);
  lang_ir_issues_free(&issues);
  lang_ir_module_set_source_path(irm, t->input);
  lang_ir_issues_init(&issues);
  if (lang_ir_get_layout_mode() != LANG_IR_LAYOUT_DECL &&
      lang_ir_layout_module(irm, lang_ir_get_layout_mode(), &issues, NULL) !=
          0) {
    multi_capture_issues(t, &issues);
    lang_ir_module_free(irm);
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  if (lang_ir_verify_module(irm, &issues) != 0) {
    multi_capture_issues(t, &issues);
    lang_ir_module_free(irm);
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  if (g_ir_profile_path != NULL && t->opt_level < 1) {
    (void)lang_ir_issue_add(&issues, "E0372", NULL, SIZE_MAX,
                            "profile-guided IR layout requires -O1..-O3");
    multi_capture_issues(t, &issues);
    lang_ir_module_free(irm);
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  if (t->opt_level >= 1) {
    LangIrProfile *profile = NULL;
    if (g_ir_profile_path != NULL &&
        lang_ir_profile_parse_file(g_ir_profile_path, &profile, &issues) !=
            0) {
      multi_capture_issues(t, &issues);
      lang_ir_module_free(irm);
      lang_program_free(prog);
      t->prog = NULL;
      return;
    }
    int orc = lang_ir_optimize_module_profile_opts(
        irm, t->opt_level, profile, &issues, NULL,
        g_profile_out_path != NULL);
    lang_ir_profile_free(profile);
    if (orc != 0) {
      multi_capture_issues(t, &issues);
      lang_ir_module_free(irm);
      lang_program_free(prog);
      t->prog = NULL;
      return;
    }
  }
  if (t->min_size &&
      lang_ir_min_size_module(irm, NULL, &issues) != 0) {
    multi_capture_issues(t, &issues);
    lang_ir_module_free(irm);
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  lang_ir_issues_free(&issues);
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int erc = 1;
  if (t->backend == 0) {
    erc = direct_x64_emit_object(irm, &buf, &len, &issues);
  } else if (t->backend == 1) {
    erc = fast_dev_emit_object(irm, &buf, &len, &issues);
  } else if (t->backend == 2) {
    erc = direct_arm64_emit_object(irm, &buf, &len, &issues);
  } else if (t->backend == 3) {
    erc = fast_arm64_emit_object(irm, &buf, &len, &issues);
  } else if (t->backend == 4) {
    erc = direct_riscv64_emit_object(irm, &buf, &len, &issues);
  }
  if (erc != 0) {
    multi_capture_issues(t, &issues);
    lang_ir_module_free(irm);
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  int wrc = atomic_write_buffer(t->obj_path, buf, len, 0644u, "object");
  if (wrc != 0) {
    free(buf);
    t->rc = wrc;
    lang_program_free(prog);
    t->prog = NULL;
    return;
  }
  if (t->key_valid && lang_build_cache_is_enabled()) {
    (void)lang_build_cache_store(t->key, "object", unit, buf, len);
  }
  t->artifact_bytes = len;
  free(buf);
  t->rc = 0;
}

typedef struct MultiTaskCtx {
  MultiLinkTask *tasks;
} MultiTaskCtx;

static void multi_task_entry(void *ctx, size_t index) {
  MultiTaskCtx *mc = (MultiTaskCtx *)ctx;
  multi_task_compile(&mc->tasks[index]);
}

static char *multi_make_workdir(void) {
  const char *base = temp_dir();
  static const char suffix[] = "lang-obj-XXXXXX";
  size_t need = strlen(base) + 1u + sizeof(suffix) + 1u;
  char *tmpl = (char *)malloc(need);
  if (tmpl == NULL) {
    return NULL;
  }
  (void)snprintf(tmpl, need, "%s%s%s", base,
                 (base[0] != '\0' && base[strlen(base) - 1u] == '/') ? ""
                                                                    : "/",
                 suffix);
  if (mkdtemp(tmpl) == NULL) {
    int saved = errno;
    free(tmpl);
    errno = saved;
    return NULL;
  }
  return tmpl;
}

int lang_build_link_multi_files(const char *const *inputs, size_t n_inputs,
                                const char *out_path, int backend,
                                int opt_level, int json, int min_size) {
  if (inputs == NULL || n_inputs == 0 || out_path == NULL) {
    fprintf(stderr, "lang: error: missing input or output path\n");
    return 2;
  }
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  if (backend < 0 || backend > 4) {
    fprintf(stderr, "lang: error: unsupported multi-input backend %d\n",
            backend);
    return 2;
  }
  char *workdir = multi_make_workdir();
  if (workdir == NULL) {
    fprintf(stderr, "lang: error: cannot create temporary object directory: "
                    "%s\n",
            strerror(errno != 0 ? errno : EIO));
    return 2;
  }
  MultiLinkTask *tasks =
      (MultiLinkTask *)calloc(n_inputs, sizeof(MultiLinkTask));
  if (tasks == NULL) {
    (void)rmdir(workdir);
    free(workdir);
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  size_t n_sources = 0;
  int setup_rc = 0;
  for (size_t i = 0; i < n_inputs; i++) {
    tasks[i].input = inputs[i];
    tasks[i].is_source = multi_input_is_source(inputs[i]);
    tasks[i].json = json;
    tasks[i].backend = backend;
    tasks[i].opt_level = opt_level;
    tasks[i].min_size = min_size;
    if (tasks[i].is_source) {
      n_sources++;
      tasks[i].obj_path = multi_obj_path(workdir, i);
      if (tasks[i].obj_path == NULL) {
        setup_rc = 2;
        break;
      }
    }
  }
  int result = 0;
  const char **paths = NULL;
  if (setup_rc != 0) {
    result = setup_rc;
    goto cleanup;
  }
  if (n_sources == 0) {
    /* All inputs are objects/archives: link them directly. */
  } else if (g_build_jobs > 1u && n_sources > 1u) {
    LangParPool *pool = lang_par_pool_new(g_build_jobs);
    if (pool == NULL) {
      fprintf(stderr, "lang: error: out of memory creating build worker "
                      "pool\n");
      result = 2;
      goto cleanup;
    }
    MultiTaskCtx mc;
    mc.tasks = tasks;
    lang_par_pool_map(pool, n_inputs, multi_task_entry, &mc);
    lang_par_pool_free(pool);
  } else {
    MultiTaskCtx mc;
    mc.tasks = tasks;
    for (size_t i = 0; i < n_inputs; i++) {
      multi_task_entry(&mc, i);
    }
  }
  for (size_t i = 0; i < n_inputs; i++) {
    MultiLinkTask *t = &tasks[i];
    if (!t->is_source || t->rc == 0) {
      continue;
    }
    if (t->has_diag) {
      int drc = print_diag(&t->diag, t->diag_src, t->diag_src_len, json);
      result = drc != 0 ? drc : t->rc;
    } else if (t->has_issues) {
      int drc = print_issues(&t->issues, t->input, json);
      result = drc != 0 ? drc : t->rc;
    } else if (t->io_msg[0] != '\0') {
      fprintf(stderr, "lang: error: %s\n", t->io_msg);
      result = t->rc;
    } else {
      result = t->rc != 0 ? t->rc : 1;
    }
    goto record_receipts;
  }
  NativeCacheFingerprint link_fp;
  LangBuildCacheOptions link_opts;
  cached_opts_init(&link_opts, &link_fp, backend,
                   backend == 2 || backend == 3 ? 1 : 0, opt_level, min_size,
                   0);
  link_opts.extra_tag = "link";
  unsigned char link_key[32];
  {
    LangBuildCacheKey lk;
    lang_build_cache_key_init(&lk);
    lang_build_cache_key_str(&lk, "link");
    lang_build_cache_key_u32(&lk, (uint32_t)backend);
    lang_build_cache_key_u32(&lk, (uint32_t)link_opts.target);
    lang_build_cache_key_u32(&lk, (uint32_t)opt_level);
    lang_build_cache_key_u32(&lk, (uint32_t)(min_size != 0));
    lang_build_cache_key_u32(&lk, (uint32_t)link_opts.layout_mode);
    lang_build_cache_key_u32(&lk, (uint32_t)n_inputs);
    for (size_t i = 0; i < n_inputs; i++) {
      MultiLinkTask *t = &tasks[i];
      if (t->is_source) {
        lang_build_cache_key_str(&lk, "source");
        if (t->key_valid) {
          lang_build_cache_key_bytes(&lk, t->key, 32u);
        } else {
          lang_build_cache_key_str(&lk, "nokey");
          lang_build_cache_key_str(&lk, t->input);
        }
      } else {
        lang_build_cache_key_str(&lk, "file");
        lang_build_cache_key_file(&lk, t->input);
      }
    }
    lang_build_cache_key_final(&lk, link_key);
  }
  LangBuildCacheStatus link_status = LANG_BUILD_CACHE_DISABLED;
  if (lang_build_cache_is_enabled()) {
    uint8_t *ldata = NULL;
    size_t llen = 0;
    LangBuildCacheStatus lst = LANG_BUILD_CACHE_MISS;
    const char *link_unit = inputs[0] != NULL ? inputs[0] : out_path;
    if (lang_build_cache_fetch(link_key, "link", link_unit, &ldata, &llen,
                               &lst) == 0) {
      link_status = lst;
      if (lst == LANG_BUILD_CACHE_HIT) {
        int wrc = atomic_write_buffer(out_path, ldata, llen, 0755u,
                                      "executable");
        if (wrc == 0) {
          for (size_t i = 0; i < n_inputs; i++) {
            MultiLinkTask *t = &tasks[i];
            if (!t->is_source || t->rc != 0) {
              continue;
            }
            const char *unit = t->prog != NULL
                                   ? lang_program_module_path(t->prog, 0)
                                   : t->input;
            if (unit == NULL) {
              unit = t->input;
            }
            lang_build_cache_record("object", unit, t->prog, &t->opts,
                                    t->key, t->status, t->artifact_bytes, 0);
          }
          lang_build_cache_record("link", link_unit, NULL, &link_opts,
                                  link_key, LANG_BUILD_CACHE_HIT, llen, 0);
        }
        free(ldata);
        result = wrc;
        goto cleanup;
      }
      free(ldata);
    }
  }
  paths = (const char **)calloc(n_inputs, sizeof(const char *));
  if (paths == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    result = 2;
    goto cleanup;
  }
  for (size_t i = 0; i < n_inputs; i++) {
    paths[i] = tasks[i].is_source ? tasks[i].obj_path : tasks[i].input;
  }
  {
    LangLinkOptions opts;
    lang_link_options_init(&opts);
    opts.output_kind = LANG_LINK_OUTPUT_EXECUTABLE;
    if (min_size != 0) {
      opts.link_flags |= LANG_LINK_FLAG_GC_SECTIONS | LANG_LINK_FLAG_ICF;
    }
    int lrc = lang_link_files(paths, n_inputs, &opts, out_path);
    if (lrc == LANG_LINK_OK) {
      result = 0;
    } else if (lrc == LANG_LINK_ERR_IO || lrc == LANG_LINK_ERR_INVALID) {
      result = 2;
    } else {
      result = 1;
    }
    char *link_bytes = NULL;
    size_t link_len = 0;
    if (result == 0) {
      if (read_whole_file(out_path, &link_bytes, &link_len) != 0) {
        free(link_bytes);
        link_bytes = NULL;
        link_len = 0;
      }
      const char *link_unit = inputs[0] != NULL ? inputs[0] : out_path;
      if (link_bytes != NULL && lang_build_cache_is_enabled()) {
        (void)lang_build_cache_store(link_key, "link", link_unit,
                                     (const uint8_t *)link_bytes, link_len);
      }
    }
    for (size_t i = 0; i < n_inputs; i++) {
      MultiLinkTask *t = &tasks[i];
      if (!t->is_source || t->rc != 0) {
        continue;
      }
      const char *unit = t->prog != NULL
                             ? lang_program_module_path(t->prog, 0)
                             : t->input;
      if (unit == NULL) {
        unit = t->input;
      }
      int obj_relinked =
          t->status == LANG_BUILD_CACHE_HIT ? 0 : 1;
      lang_build_cache_record("object", unit, t->prog, &t->opts, t->key,
                              t->status, t->artifact_bytes, obj_relinked);
    }
    if (result == 0) {
      const char *link_unit = inputs[0] != NULL ? inputs[0] : out_path;
      lang_build_cache_record("link", link_unit, NULL, &link_opts, link_key,
                              link_status, link_len, 1);
    }
    free(link_bytes);
  }
  goto cleanup;

record_receipts:
  for (size_t i = 0; i < n_inputs; i++) {
    MultiLinkTask *t = &tasks[i];
    if (!t->is_source || t->rc != 0) {
      continue;
    }
    const char *unit = t->prog != NULL
                           ? lang_program_module_path(t->prog, 0)
                           : t->input;
    if (unit == NULL) {
      unit = t->input;
    }
    lang_build_cache_record("object", unit, t->prog, &t->opts, t->key,
                            t->status, t->artifact_bytes, 0);
  }

cleanup:
  free(paths);
  if (tasks != NULL) {
    for (size_t i = 0; i < n_inputs; i++) {
      if (tasks[i].obj_path != NULL) {
        (void)unlink(tasks[i].obj_path);
      }
      multi_task_free_result(&tasks[i]);
    }
    free(tasks);
  }
  if (workdir != NULL) {
    (void)rmdir(workdir);
    free(workdir);
  }
  return result;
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

static char *dup_exec_arg(const char *text) {
  size_t n = strlen(text) + 1u;
  char *copy = (char *)malloc(n);
  if (copy != NULL) {
    memcpy(copy, text, n);
  }
  return copy;
}

static int run_binary_and_wait_argv(const char *exe_path,
                                    const char *const argv_in[],
                                    int argc_in, FILE *err_sink,
                                    char **out_stdout) {
  int pipefd[2];
  if (make_cloexec_pipe(pipefd) != 0) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: cannot create exec-status pipe: %s\n",
            strerror(saved));
    return 2;
  }
  int argc = argc_in;
  char **exec_argv = (char **)calloc((size_t)(argc > 0 ? argc : 1) + 1u,
                                     sizeof(char *));
  if (exec_argv == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    (void)close(pipefd[0]);
    (void)close(pipefd[1]);
    return 2;
  }
  if (argc <= 0) {
    exec_argv[0] = dup_exec_arg(exe_path);
    if (exec_argv[0] == NULL) {
      free(exec_argv);
      (void)close(pipefd[0]);
      (void)close(pipefd[1]);
      fprintf(stderr, "lang: error: out of memory\n");
      return 2;
    }
  } else {
    for (int i = 0; i < argc; i++) {
      const char *src = argv_in != NULL && argv_in[i] != NULL
                            ? argv_in[i]
                            : "";
      exec_argv[i] = dup_exec_arg(src);
      if (exec_argv[i] == NULL) {
        for (int k = 0; k < i; k++) {
          free(exec_argv[k]);
        }
        free(exec_argv);
        (void)close(pipefd[0]);
        (void)close(pipefd[1]);
        fprintf(stderr, "lang: error: out of memory\n");
        return 2;
      }
    }
  }
  FILE *out_sink = NULL;
  if (out_stdout != NULL) {
    out_sink = tmpfile();
    if (out_sink == NULL) {
      fprintf(stderr, "lang: error: cannot create stdout capture file: %s\n",
              strerror(errno));
      (void)close(pipefd[0]);
      (void)close(pipefd[1]);
      for (int i = 0; i <= argc; i++) {
        free(exec_argv[i]);
      }
      free(exec_argv);
      return 2;
    }
  }
  pid_t pid = fork();
  if (pid < 0) {
    int saved = errno;
    fprintf(stderr, "lang: error: fork failed: %s\n", strerror(saved));
    (void)close(pipefd[0]);
    (void)close(pipefd[1]);
    if (out_sink != NULL) {
      (void)fclose(out_sink);
    }
    for (int i = 0; i <= argc; i++) {
      free(exec_argv[i]);
    }
    free(exec_argv);
    return 2;
  }
  if (pid == 0) {
    (void)close(pipefd[0]);
    if (err_sink != NULL) {
      if (dup2(fileno(err_sink), STDERR_FILENO) < 0) {
        _exit(127);
      }
    }
    if (out_sink != NULL) {
      if (dup2(fileno(out_sink), STDOUT_FILENO) < 0) {
        _exit(127);
      }
      (void)fclose(out_sink);
    }
    execv(exe_path, exec_argv);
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
  if (out_sink != NULL) {
    /* Parent keeps its own copy of the capture file position independent of
     * the child descriptor; the child's dup2/inherited descriptor is closed
     * after fork in the parent only by closing the original below. */
  }
  int exec_errno = read_exec_errno(pipefd[0]);
  (void)close(pipefd[0]);
  int status = 0;
  int rc = 1;
  if (exec_errno != 0) {
    (void)wait_child_retry(pid, &status);
    fprintf(stderr, "lang: error: cannot execute '%s': %s\n", exe_path,
            strerror(exec_errno));
    rc = 2;
  } else if (wait_child_retry(pid, &status) != 0) {
    fprintf(stderr, "lang: error: waitpid failed: %s\n", strerror(errno));
    rc = 2;
  } else if (WIFEXITED(status)) {
    rc = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    rc = 128 + WTERMSIG(status);
  } else {
    rc = 1;
  }
  for (int i = 0; i <= argc; i++) {
    free(exec_argv[i]);
  }
  free(exec_argv);
  if (out_sink != NULL) {
    if (rc != 2 && out_stdout != NULL && fflush(out_sink) == 0 &&
        fseek(out_sink, 0, SEEK_SET) == 0) {
      size_t cap = 4096u;
      size_t n = 0;
      char *buf = (char *)malloc(cap);
      if (buf != NULL) {
        for (;;) {
          if (n + 1u >= cap) {
            size_t ncap = cap * 2u;
            char *grown = (char *)realloc(buf, ncap);
            if (grown == NULL) {
              free(buf);
              buf = NULL;
              break;
            }
            buf = grown;
            cap = ncap;
          }
          size_t got = fread(buf + n, 1, cap - n - 1u, out_sink);
          n += got;
          if (got == 0) {
            break;
          }
        }
        if (buf != NULL) {
          buf[n] = '\0';
          *out_stdout = buf;
        }
      }
    }
    (void)fclose(out_sink);
  }
  return rc;
}

static int run_binary_and_wait_opts(char *exe_path, FILE *err_sink) {
  return run_binary_and_wait_argv(exe_path, NULL, 0, err_sink, NULL);
}

static int run_binary_and_wait(char *exe_path) {
  return run_binary_and_wait_opts(exe_path, NULL);
}

static int run_built_executable(const char *exe_path, int argc,
                                const char *const *argv, FILE *err_sink,
                                char **out_stdout) {
  if (argc < 0 || (argc > 0 && argv == NULL)) {
    return 2;
  }
  return run_binary_and_wait_argv(exe_path, argv, argc, err_sink,
                                  out_stdout);
}

int lang_run_native_file_args(const char *path, int json, int argc,
                              const char *const *argv) {
  char *tmp_out = NULL;
  if (make_temp_path(temp_dir(), "lang-run-", &tmp_out) != 0) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: cannot create temp path: %s\n",
            strerror(saved));
    return 2;
  }
  int cache_saved = lang_build_cache_is_enabled();
  lang_build_set_cache_enabled(0);
  int brc = lang_build_file(path, tmp_out, 0, json);
  lang_build_set_cache_enabled(cache_saved);
  if (brc != 0) {
    (void)unlink(tmp_out);
    free(tmp_out);
    return brc;
  }
  int rc = (argc > 0) ? run_built_executable(tmp_out, argc, argv, NULL, NULL)
                      : run_binary_and_wait(tmp_out);
  (void)unlink(tmp_out);
  free(tmp_out);
  return rc;
}

int lang_run_native_file(const char *path, int json) {
  return lang_run_native_file_args(path, json, 0, NULL);
}

int lang_run_native_source(const char *path, const char *src, size_t len,
                           int *out_exit_code, char **out_stdout) {
  if (out_exit_code != NULL) {
    *out_exit_code = 1;
  }
  if (out_stdout != NULL) {
    *out_stdout = NULL;
  }
  if ((src == NULL && len > 0)) {
    return 2;
  }
  char *tmp_reserved = NULL;
  if (make_temp_path(temp_dir(), "lang-doc-src-", &tmp_reserved) != 0) {
    fprintf(stderr, "lang: error: cannot create temp path: %s\n",
            strerror(errno));
    return 2;
  }
  size_t src_name_len = strlen(tmp_reserved) + 6u;
  char *tmp_src = (char *)malloc(src_name_len);
  char *tmp_exe = NULL;
  if (tmp_src == NULL) {
    (void)unlink(tmp_reserved);
    free(tmp_reserved);
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  (void)snprintf(tmp_src, src_name_len, "%s.lore", tmp_reserved);
  (void)unlink(tmp_reserved);
  free(tmp_reserved);
  FILE *sf = fopen(tmp_src, "wb");
  if (sf == NULL) {
    fprintf(stderr, "lang: error: cannot write temp source '%s': %s\n",
            tmp_src, strerror(errno));
    free(tmp_src);
    return 2;
  }
  if (len > 0 && fwrite(src, 1, len, sf) != len) {
    fprintf(stderr, "lang: error: failed writing temp source '%s'\n",
            tmp_src);
    (void)fclose(sf);
    (void)unlink(tmp_src);
    free(tmp_src);
    return 2;
  }
  if (fclose(sf) != 0) {
    fprintf(stderr, "lang: error: failed closing temp source '%s'\n",
            tmp_src);
    (void)unlink(tmp_src);
    free(tmp_src);
    return 2;
  }
  if (make_temp_path(temp_dir(), "lang-doc-exe-", &tmp_exe) != 0) {
    fprintf(stderr, "lang: error: cannot create temp path: %s\n",
            strerror(errno));
    (void)unlink(tmp_src);
    free(tmp_src);
    return 2;
  }
  int cache_saved = lang_build_cache_is_enabled();
  lang_build_set_cache_enabled(0);
  int brc = lang_build_file(tmp_src, tmp_exe, 0, 0);
  lang_build_set_cache_enabled(cache_saved);
  if (brc != 0) {
    (void)unlink(tmp_src);
    (void)unlink(tmp_exe);
    free(tmp_src);
    free(tmp_exe);
    return brc == 2 ? 2 : 1;
  }
  char *argv0 = tmp_src;
  const char *args[1];
  args[0] = argv0;
  int rc = run_built_executable(tmp_exe, 1, args, NULL, out_stdout);
  (void)unlink(tmp_src);
  (void)unlink(tmp_exe);
  free(tmp_src);
  free(tmp_exe);
  if (out_exit_code != NULL) {
    *out_exit_code = rc;
  }
  if (rc == 2) {
    return 2;
  }
  if (rc == 101) {
    return 101;
  }
  if (rc != 0) {
    /* program main returned nonzero: VM's run_source reports status 0 with
     * the exit code; a trap status is 101. Match that contract. */
    return 0;
  }
  (void)path;
  return 0;
}

int lang_run_native_test_item(const LangModule *mod, const char *path,
                              const char *src, size_t src_len,
                              size_t item_index, int json,
                              int *out_exit_code, char *out_trap_code,
                              size_t out_trap_cap, char *out_message,
                              size_t out_message_cap) {
  if (out_exit_code != NULL) {
    *out_exit_code = 1;
  }
  if (out_trap_code != NULL && out_trap_cap > 0) {
    out_trap_code[0] = '\0';
  }
  if (out_message != NULL && out_message_cap > 0) {
    out_message[0] = '\0';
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
    char errbuf[4096];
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
    if (out_message != NULL && out_message_cap > 0 && got > 0) {
      size_t n = 0;
      while (n < got && errbuf[n] != '\n' && errbuf[n] != '\r') {
        n++;
      }
      if (n >= out_message_cap) {
        n = out_message_cap - 1u;
      }
      memcpy(out_message, errbuf, n);
      out_message[n] = '\0';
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
