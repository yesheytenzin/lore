#define _POSIX_C_SOURCE 200809L

#include "llvm_pipeline.h"
#include "build.h"
#include "build_cache.h"
#pragma weak lang_runtime_write_wrapper_source

#include "../codegen/emit_llvm.h"
#include "../frontend/diag.h"
#include "../frontend/lexer.h"
#include "../frontend/loader.h"
#include "../frontend/sema.h"
#include "../ir/ir.h"
#include "../ir/layout.h"
#include "../ir/min_size.h"
#include "../ir/optimize.h"
#include "../ir/profile.h"
#include "../ir/verify.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define LANG_LLVM_TOOL_PATH_MAX LANG_LLVM_PIPELINE_TOOL_PATH_MAX
#define LANG_LLVM_ARG_MAX 1024
#define LANG_LLVM_MAX_PGO_RUNS 1000
#define LANG_LLVM_RUNTIME_ENV "LANG_LLVM_RUNTIME"
#define LANG_LLVM_LLD_ENV "LANG_LLVM_LLD"
#define LANG_LLVM_RUNTIME_REL_X86_64 "src/runtime/librt_x64.S"
#define LANG_LLVM_RUNTIME_REL_AARCH64 "src/runtime/librt_arm64.S"
#define LANG_LLVM_TARGET_TRIPLE_AARCH64 "aarch64-linux-gnu"
#define LANG_LLVM_TARGET_TRIPLE_RISCV64 "riscv64-linux-gnu"

/* ---------------------------------------------------------------------- */
/* Options / report helpers                                               */
/* ---------------------------------------------------------------------- */

void lang_llvm_pipeline_options_init(LangLlvmPipelineOptions *options) {
  if (options == NULL) {
    return;
  }
  memset(options, 0, sizeof(*options));
  options->opt_level = 2;
  options->jobs = 1u;
  options->target = LANG_LLVM_TARGET_X86_64;
  options->input_kind = LANG_LLVM_INPUT_AUTO;
  options->pgo_mode = LANG_LLVM_PGO_NONE;
  options->pgo_runs = 1;
  options->random_seed = LANG_LLVM_PIPELINE_DEFAULT_SEED;
}

void lang_llvm_pipeline_report_init(LangLlvmPipelineReport *report) {
  if (report == NULL) {
    return;
  }
  memset(report, 0, sizeof(*report));
  report->target = LANG_LLVM_TARGET_X86_64;
  report->lto = LANG_LLVM_STAGE_SKIPPED;
  report->pgo = LANG_LLVM_STAGE_SKIPPED;
  report->autofdo = LANG_LLVM_STAGE_SKIPPED;
  report->bolt = LANG_LLVM_STAGE_SKIPPED;
  snprintf(report->bolt_detail, sizeof(report->bolt_detail), "%s", "disabled");
  snprintf(report->pgo_detail, sizeof(report->pgo_detail), "%s", "disabled");
  snprintf(report->autofdo_detail, sizeof(report->autofdo_detail), "%s",
           "disabled");
}

const char *lang_llvm_pipeline_stage_status_name(LangLlvmStageStatus status) {
  switch (status) {
  case LANG_LLVM_STAGE_SKIPPED:
    return "skipped";
  case LANG_LLVM_STAGE_USED:
    return "used";
  case LANG_LLVM_STAGE_FALLBACK:
    return "fallback";
  case LANG_LLVM_STAGE_FAILED:
    return "failed";
  }
  return "unknown";
}

const char *lang_llvm_pipeline_target_name(LangLlvmTarget target) {
  switch (target) {
  case LANG_LLVM_TARGET_X86_64:
    return "x86_64";
  case LANG_LLVM_TARGET_AARCH64:
    return "aarch64";
  case LANG_LLVM_TARGET_RISCV64:
    return "riscv64";
  }
  return "unknown";
}

const char *lang_llvm_pipeline_output_name(LangLlvmOutputKind output) {
  switch (output) {
  case LANG_LLVM_OUTPUT_EXECUTABLE:
    return "executable";
  case LANG_LLVM_OUTPUT_OBJECT:
    return "object";
  case LANG_LLVM_OUTPUT_ASSEMBLY:
    return "assembly";
  case LANG_LLVM_OUTPUT_IR:
    return "ir";
  case LANG_LLVM_OUTPUT_SHARED:
    return "shared";
  }
  return "unknown";
}

/* ---------------------------------------------------------------------- */
/* Small file/path helpers                                                */
/* ---------------------------------------------------------------------- */

static int read_whole_file(const char *path, char **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = 0;
  if (len > 0) {
    got = fread(buf, 1, len, f);
  }
  if (got != len || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[len] = '\0';
  *out_buf = buf;
  *out_len = len;
  return 0;
}

static int is_regular_readable(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  struct stat st;
  if (stat(path, &st) != 0) {
    return 0;
  }
  if (!S_ISREG(st.st_mode)) {
    return 0;
  }
  return access(path, R_OK) == 0;
}

static int is_nonempty_file(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  struct stat st;
  if (stat(path, &st) != 0) {
    return 0;
  }
  return S_ISREG(st.st_mode) && st.st_size > 0;
}

static int is_executable_file(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  struct stat st;
  if (stat(path, &st) != 0) {
    return 0;
  }
  if (!S_ISREG(st.st_mode)) {
    return 0;
  }
  return access(path, X_OK) == 0;
}

static char *join_path(const char *dir, const char *name) {
  size_t dl = strlen(dir);
  size_t nl = strlen(name);
  int need_slash = !(dl > 0 && dir[dl - 1u] == '/');
  size_t total = dl + (size_t)need_slash + nl + 1u;
  char *out = (char *)malloc(total);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, dir, dl);
  size_t pos = dl;
  if (need_slash) {
    out[pos++] = '/';
  }
  memcpy(out + pos, name, nl + 1u);
  return out;
}

/* ---------------------------------------------------------------------- */
/* Shared runtime source discovery                                        */
/* ---------------------------------------------------------------------- */

static int try_runtime_candidate(const char *candidate, char *out,
                                 size_t out_size) {
  if (!is_regular_readable(candidate)) {
    return 0;
  }
  size_t len = strlen(candidate);
  if (len == 0 || len >= out_size) {
    return 0;
  }
  memcpy(out, candidate, len + 1u);
  return 1;
}

static const char *runtime_rel_for_target(LangLlvmTarget target) {
  if (target == LANG_LLVM_TARGET_AARCH64) {
    return LANG_LLVM_RUNTIME_REL_AARCH64;
  }
  if (target == LANG_LLVM_TARGET_RISCV64) {
    return "src/runtime/librt_riscv64.S";
  }
  return LANG_LLVM_RUNTIME_REL_X86_64;
}

static int try_runtime_under(const char *dir, const char *rel, char *out,
                             size_t out_size) {
  if (dir == NULL || dir[0] == '\0') {
    return 0;
  }
  char *candidate = join_path(dir, rel);
  if (candidate == NULL) {
    return 0;
  }
  int ok = try_runtime_candidate(candidate, out, out_size);
  free(candidate);
  return ok;
}

static int strip_last_component(char *path) {
  char *slash = strrchr(path, '/');
  if (slash == NULL) {
    return 0;
  }
  if (slash == path) {
    slash[1] = '\0';
  } else {
    *slash = '\0';
  }
  return 1;
}

static int try_runtime_ancestors(const char *start, const char *rel,
                                 char *out, size_t out_size) {
  if (start == NULL || start[0] == '\0') {
    return 0;
  }
  size_t len = strlen(start);
  char *dir = (char *)malloc(len + 1u);
  if (dir == NULL) {
    return 0;
  }
  memcpy(dir, start, len + 1u);
  int found = 0;
  for (;;) {
    if (try_runtime_under(dir, rel, out, out_size)) {
      found = 1;
      break;
    }
    char *slash = strrchr(dir, '/');
    if (slash == NULL) {
      break;
    }
    if (slash == dir) {
      slash[1] = '\0';
      if (try_runtime_under(dir, rel, out, out_size)) {
        found = 1;
      }
      break;
    }
    *slash = '\0';
  }
  free(dir);
  return found;
}

static int try_runtime_compile_source(const char *rel, char *out,
                                      size_t out_size) {
  char resolved[LANG_LLVM_TOOL_PATH_MAX];
  const char *src = __FILE__;
  if (realpath(__FILE__, resolved) != NULL) {
    src = resolved;
  }
  if (strlen(src) >= LANG_LLVM_TOOL_PATH_MAX) {
    return 0;
  }
  char dir[LANG_LLVM_TOOL_PATH_MAX];
  strcpy(dir, src);
  if (!strip_last_component(dir)) {
    return 0;
  }
  return try_runtime_ancestors(dir, rel, out, out_size);
}

static int try_runtime_cwd(const char *rel, char *out, size_t out_size) {
  char cwd[LANG_LLVM_TOOL_PATH_MAX];
  if (getcwd(cwd, sizeof(cwd)) == NULL) {
    return 0;
  }
  return try_runtime_ancestors(cwd, rel, out, out_size);
}

static int try_runtime_executable(const char *rel, char *out,
                                  size_t out_size) {
  char exe[LANG_LLVM_TOOL_PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
  if (n <= 0) {
    return 0;
  }
  exe[(size_t)n] = '\0';
  char dir[LANG_LLVM_TOOL_PATH_MAX];
  size_t len = strlen(exe);
  if (len >= sizeof(dir)) {
    return 0;
  }
  memcpy(dir, exe, len + 1u);
  if (!strip_last_component(dir)) {
    return 0;
  }
  return try_runtime_ancestors(dir, rel, out, out_size);
}

/* Locate the target-shared runtime (`src/runtime/librt_x64.S` or
 * `src/runtime/librt_arm64.S`) from an explicit option, the
 * LANG_LLVM_RUNTIME environment variable, or repository-root discovery
 * relative to the compiled source path, cwd, and executable path. */
static int resolve_runtime_source(const LangLlvmPipelineOptions *options,
                                  char *out, size_t out_size) {
  const char *rel = runtime_rel_for_target(options->target);
  if (options->runtime_path != NULL && options->runtime_path[0] != '\0') {
    if (try_runtime_candidate(options->runtime_path, out, out_size)) {
      return 1;
    }
    fprintf(stderr,
            "lang: error: Lang runtime source '%s' is not a readable file\n",
            options->runtime_path);
    return 0;
  }
  const char *env = getenv(LANG_LLVM_RUNTIME_ENV);
  if (env != NULL && env[0] != '\0') {
    if (try_runtime_candidate(env, out, out_size)) {
      return 1;
    }
    fprintf(stderr,
            "lang: error: %s='%s' does not name a readable Lang runtime "
            "source\n",
            LANG_LLVM_RUNTIME_ENV, env);
    return 0;
  }
  if (try_runtime_compile_source(rel, out, out_size) ||
      try_runtime_cwd(rel, out, out_size) ||
      try_runtime_executable(rel, out, out_size)) {
    return 1;
  }
  fprintf(stderr,
          "lang: error: cannot locate Lang runtime source '%s' "
          "(set %s or options->runtime_path)\n",
          rel, LANG_LLVM_RUNTIME_ENV);
  return 0;
}

static char *concat_strings(const char *a, const char *b) {
  size_t al = strlen(a);
  size_t bl = strlen(b);
  char *out = (char *)malloc(al + bl + 1u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, a, al);
  memcpy(out + al, b, bl + 1u);
  return out;
}

static int split_out_path(const char *out_path, char **out_dir,
                          char **out_base) {
  const char *slash = strrchr(out_path, '/');
  if (slash == NULL) {
    *out_dir = (char *)malloc(2u);
    if (*out_dir == NULL) {
      return -1;
    }
    (*out_dir)[0] = '.';
    (*out_dir)[1] = '\0';
    *out_base = (char *)malloc(strlen(out_path) + 1u);
    if (*out_base == NULL) {
      free(*out_dir);
      *out_dir = NULL;
      return -1;
    }
    strcpy(*out_base, out_path);
    return 0;
  }
  size_t dlen = (size_t)(slash - out_path);
  if (dlen == 0) {
    dlen = 1; /* root directory */
  }
  *out_dir = (char *)malloc(dlen + 1u);
  if (*out_dir == NULL) {
    return -1;
  }
  memcpy(*out_dir, out_path, dlen);
  (*out_dir)[dlen] = '\0';
  *out_base = (char *)malloc(strlen(slash + 1) + 1u);
  if (*out_base == NULL) {
    free(*out_dir);
    *out_dir = NULL;
    return -1;
  }
  strcpy(*out_base, slash + 1);
  return 0;
}

static int copy_file_bytes(const char *src, const char *dst) {
  FILE *in = fopen(src, "rb");
  if (in == NULL) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", src,
            strerror(errno));
    return 2;
  }
  FILE *out = fopen(dst, "wb");
  if (out == NULL) {
    fprintf(stderr, "lang: error: cannot create '%s': %s\n", dst,
            strerror(errno));
    fclose(in);
    return 2;
  }
  unsigned char buf[65536];
  int rc = 0;
  for (;;) {
    size_t got = fread(buf, 1, sizeof(buf), in);
    if (got > 0) {
      if (fwrite(buf, 1, got, out) != got) {
        fprintf(stderr, "lang: error: failed writing '%s': %s\n", dst,
                strerror(errno));
        rc = 2;
        break;
      }
    }
    if (got < sizeof(buf)) {
      if (ferror(in)) {
        fprintf(stderr, "lang: error: failed reading '%s': %s\n", src,
                strerror(errno));
        rc = 2;
      }
      break;
    }
  }
  if (fclose(in) != 0 && rc == 0) {
    rc = 2;
  }
  if (fclose(out) != 0 && rc == 0) {
    fprintf(stderr, "lang: error: failed closing '%s': %s\n", dst,
            strerror(errno));
    rc = 2;
  }
  if (rc != 0) {
    (void)unlink(dst);
  }
  return rc;
}

static int llvm_install_atomic(const char *out_path, const uint8_t *data,
                               size_t len, unsigned mode) {
  char *dir = NULL;
  char *base = NULL;
  if (split_out_path(out_path, &dir, &base) != 0) {
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  free(base);
  char *tmpl = join_path(dir, ".lang-cache-XXXXXX");
  free(dir);
  if (tmpl == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  int fd = mkstemp(tmpl);
  if (fd < 0) {
    int saved = errno;
    free(tmpl);
    fprintf(stderr, "lang: error: cannot create temporary output: %s\n",
            strerror(saved));
    return 2;
  }
  int rc = 0;
  int saved = 0;
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, data + off, len - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      saved = errno;
      rc = 1;
      break;
    }
    if (n == 0) {
      saved = EIO;
      rc = 1;
      break;
    }
    off += (size_t)n;
  }
  if (rc == 0 && fchmod(fd, (mode_t)mode) != 0) {
    saved = errno;
    rc = 1;
  }
  if (rc == 0) {
    while (fsync(fd) != 0) {
      if (errno == EINTR) {
        continue;
      }
      if (errno == EINVAL || errno == EROFS || errno == ENOTSUP) {
        break;
      }
      saved = errno;
      rc = 1;
      break;
    }
  }
  if (close(fd) != 0 && rc == 0) {
    saved = errno;
    rc = 1;
  }
  if (rc == 0 && rename(tmpl, out_path) != 0) {
    saved = errno;
    rc = 1;
  }
  if (rc != 0) {
    (void)unlink(tmpl);
    fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
            strerror(saved != 0 ? saved : EIO));
  }
  free(tmpl);
  return rc == 0 ? 0 : 2;
}

/* Write the freestanding AArch64 entry stub. The LLVM pipeline links the
 * emitted IR with `--target=aarch64-linux-gnu -nostdlib`, so unlike the x86-64
 * build (which uses the host CRT) it must supply `_start`: call the emitted
 * C-ABI `main` (which initializes globals) and exit_group with its i32
 * result. The fixed text keeps the assembled object deterministic. */
static int write_arm64_startup_file(const char *path) {
  static const char text[] =
      ".text\n"
      ".globl _start\n"
      ".type _start,%function\n"
      "_start:\n"
      "  mov x29, #0\n"
      "  mov x30, #0\n"
      "  bl main\n"
      "  mov x8, #94\n"
      "  svc #0\n"
      ".size _start, .-_start\n"
      ".section .note.GNU-stack,\"\",@progbits\n";
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    fprintf(stderr, "lang: error: cannot create temp AArch64 startup '%s': "
                    "%s\n", path, strerror(errno));
    return 2;
  }
  size_t len = sizeof(text) - 1u;
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, text + off, len - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      fprintf(stderr, "lang: error: failed writing '%s': %s\n", path,
              strerror(errno));
      close(fd);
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

/* ---------------------------------------------------------------------- */
/* Source compilation (module input path)                                 */
/* ---------------------------------------------------------------------- */

static int compile_source_to_module(const char *path, int opt_level,
                                    int min_size, unsigned jobs, int library,
                                    const char *ir_profile_path,
                                    const char *profile_out_path,
                                    LangIrModule **out_ir) {
  *out_ir = NULL;
  char *src = NULL;
  size_t src_len = 0;
  int rr = read_whole_file(path, &src, &src_len);
  if (rr == -2) {
    fprintf(stderr,
            "lang: error: '%s' exceeds maximum source size (%u bytes)\n", path,
            (unsigned)LANG_MAX_FILE_SIZE);
    return 1;
  }
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  int lrc = lang_program_load_source_jobs(path, src, src_len, jobs, &prog,
                                          &diag);
  if (lrc != 0) {
    if (diag.has_error) {
      lang_diag_render_human(stderr, &diag, src, src_len);
    } else {
      fprintf(stderr, "lang: error: failed to load '%s'\n", path);
    }
    free(src);
    return 1;
  }
  LangModule *mod = lang_program_module(prog);
  if (lang_ir_inject_builtins(mod) != 0) {
    fprintf(stderr,
            "lang: error: out of memory preparing builtins for '%s'\n", path);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    if (diag.has_error) {
      lang_diag_render_human(stderr, &diag, src, src_len);
    } else {
      fprintf(stderr, "lang: error: type checking failed for '%s'\n", path);
    }
    lang_program_free(prog);
    free(src);
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int lrc_lower = library
                      ? lang_ir_lower_library_module(mod, src, src_len, &irm,
                                                     &issues)
                      : lang_ir_lower_module(mod, src, src_len, &irm, &issues);
  if (lrc_lower != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  lang_program_free(prog);
  free(src);
  lang_ir_module_set_source_path(irm, path);
  lang_ir_issues_init(&issues);
  if (lang_ir_get_layout_mode() != LANG_IR_LAYOUT_DECL) {
    if (lang_ir_layout_module(irm, lang_ir_get_layout_mode(), &issues,
                              NULL) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  if (lang_ir_verify_module(irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return 1;
  }
  if (ir_profile_path != NULL && opt_level < 1) {
    (void)lang_ir_issue_add(&issues, "E0372", NULL, SIZE_MAX,
                            "profile-guided IR layout requires -O1..-O3");
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return 1;
  }
  if (opt_level >= 1) {
    LangIrProfile *profile = NULL;
    if (ir_profile_path != NULL &&
        lang_ir_profile_parse_file(ir_profile_path, &profile, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
    int orc = lang_ir_optimize_module_profile_opts(
        irm, opt_level, profile, &issues, NULL, profile_out_path != NULL);
    lang_ir_profile_free(profile);
    if (orc != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  if (min_size) {
    if (lang_ir_min_size_module(irm, NULL, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  if (profile_out_path != NULL) {
    if (lang_ir_instrument_profile(irm, profile_out_path, &issues) != 0 ||
        lang_ir_verify_module(irm, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  lang_ir_issues_free(&issues);
  *out_ir = irm;
  return 0;
}

static int emit_module_ir_file(const LangIrModule *mod, const char *ll_path,
                               int opt_level, LangLlvmTarget target,
                               int library, int shared) {
  int fd = open(ll_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    fprintf(stderr, "lang: error: cannot create temp LLVM IR '%s': %s\n",
            ll_path, strerror(errno));
    return 2;
  }
  FILE *f = fdopen(fd, "wb");
  if (f == NULL) {
    close(fd);
    (void)unlink(ll_path);
    fprintf(stderr, "lang: error: fdopen failed: %s\n", strerror(errno));
    return 2;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  unsigned flags =
      LANG_LLVM_EMIT_DEBUG_INFO |
      (target == LANG_LLVM_TARGET_AARCH64
           ? LANG_LLVM_EMIT_TARGET_AARCH64
           : (target == LANG_LLVM_TARGET_RISCV64
                  ? LANG_LLVM_EMIT_TARGET_RISCV64
                  : LANG_LLVM_EMIT_TARGET_X86_64));
  if (library) {
    flags |= LANG_LLVM_EMIT_LIBRARY;
  }
  if (shared) {
    flags |= LANG_LLVM_EMIT_SHARED;
  }
  int erc = lang_emit_llvm_ex(mod, f, opt_level, flags, &issues);
  if (erc != 0) {
    lang_ir_issues_print(stderr, &issues, ll_path, 0);
  }
  lang_ir_issues_free(&issues);
  if (fclose(f) != 0 && erc == 0) {
    fprintf(stderr, "lang: error: failed writing temp LLVM IR: %s\n",
            strerror(errno));
    erc = 1;
  }
  if (erc != 0) {
    (void)unlink(ll_path);
    return erc == 2 ? 2 : 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Input kind detection                                                    */
/* ---------------------------------------------------------------------- */

static int has_llvm_ir_extension(const char *path) {
  size_t n = strlen(path);
  if (n >= 3u) {
    char a = (char)tolower((unsigned char)path[n - 3u]);
    char b = (char)tolower((unsigned char)path[n - 2u]);
    char c = (char)tolower((unsigned char)path[n - 1u]);
    if (a == '.' && b == 'l' && c == 'l') {
      return 1;
    }
  }
  if (n >= 5u) {
    char a = (char)tolower((unsigned char)path[n - 5u]);
    char b = (char)tolower((unsigned char)path[n - 4u]);
    char c = (char)tolower((unsigned char)path[n - 3u]);
    char d = (char)tolower((unsigned char)path[n - 2u]);
    char e = (char)tolower((unsigned char)path[n - 1u]);
    if (a == '.' && b == 'l' && c == 'l' && d == 'v' && e == 'm') {
      return 1;
    }
  }
  return 0;
}

static int looks_like_llvm_ir(const char *path) {
  if (has_llvm_ir_extension(path)) {
    return 1;
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return 0;
  }
  char buf[4096];
  size_t got = fread(buf, 1, sizeof(buf) - 1u, f);
  fclose(f);
  buf[got] = '\0';
  if (strstr(buf, "source_filename") != NULL ||
      strstr(buf, "target triple") != NULL) {
    return 1;
  }
  size_t i = 0;
  while (i < got && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\n' ||
                     buf[i] == '\r')) {
    i++;
  }
  return i < got && buf[i] == ';';
}

/* ---------------------------------------------------------------------- */
/* Tool lookup and process execution                                      */
/* ---------------------------------------------------------------------- */

static int search_path_for_exact(const char *name, char *out,
                                 size_t out_size) {
  const char *path_env = getenv("PATH");
  if (path_env == NULL || path_env[0] == '\0') {
    path_env = "/usr/local/bin:/usr/bin:/bin";
  }
  const char *p = path_env;
  for (;;) {
    const char *colon = strchr(p, ':');
    size_t seg_len = colon != NULL ? (size_t)(colon - p) : strlen(p);
    char cand[LANG_LLVM_TOOL_PATH_MAX];
    int n;
    if (seg_len == 0) {
      n = snprintf(cand, sizeof(cand), "./%s", name);
    } else {
      if (seg_len > 4000u) {
        seg_len = 4000u;
      }
      n = snprintf(cand, sizeof(cand), "%.*s/%s", (int)seg_len, p, name);
    }
    if (n > 0 && (size_t)n < sizeof(cand) && is_executable_file(cand) &&
        (size_t)n < out_size) {
      strcpy(out, cand);
      return 1;
    }
    if (colon == NULL) {
      break;
    }
    p = colon + 1;
  }
  return 0;
}

static int parse_version_number(const char *text, int *out_version) {
  if (text == NULL || text[0] == '\0') {
    return 0;
  }
  int value = 0;
  for (const char *p = text; *p != '\0'; p++) {
    if (*p < '0' || *p > '9') {
      return 0;
    }
    int digit = (int)(*p - '0');
    if (value > (INT_MAX - digit) / 10) {
      return 0;
    }
    value = value * 10 + digit;
  }
  *out_version = value;
  return 1;
}

static int parse_prefixed_version(const char *name, const char *prefix,
                                  int *out_version) {
  size_t plen = strlen(prefix);
  if (strncmp(name, prefix, plen) != 0) {
    return 0;
  }
  return parse_version_number(name + plen, out_version);
}

static void consider_tool_candidate(const char *path, int version,
                                    char *best_path, size_t best_size,
                                    int *best_version, int *have_best) {
  if (!is_executable_file(path) || strlen(path) >= best_size) {
    return;
  }
  if (!*have_best || version > *best_version ||
      (version == *best_version && strcmp(path, best_path) < 0)) {
    strcpy(best_path, path);
    *best_version = version;
    *have_best = 1;
  }
}

static void scan_dir_for_versioned_tool(const char *dir, const char *prefix,
                                        char *best_path, size_t best_size,
                                        int *best_version, int *have_best) {
  DIR *d = opendir(dir);
  if (d == NULL) {
    return;
  }
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    int version = 0;
    if (!parse_prefixed_version(ent->d_name, prefix, &version)) {
      continue;
    }
    char *candidate = join_path(dir, ent->d_name);
    if (candidate == NULL) {
      continue;
    }
    consider_tool_candidate(candidate, version, best_path, best_size,
                            best_version, have_best);
    free(candidate);
  }
  (void)closedir(d);
}

static int search_path_versioned(const char *base, char *out,
                                 size_t out_size) {
  char prefix[128];
  int pn = snprintf(prefix, sizeof(prefix), "%s-", base);
  if (pn <= 0 || (size_t)pn >= sizeof(prefix)) {
    return 0;
  }
  char best[LANG_LLVM_TOOL_PATH_MAX];
  best[0] = '\0';
  int have_best = 0;
  int best_version = 0;
  const char *path_env = getenv("PATH");
  if (path_env == NULL || path_env[0] == '\0') {
    path_env = "/usr/local/bin:/usr/bin:/bin";
  }
  const char *p = path_env;
  char seg[LANG_LLVM_TOOL_PATH_MAX];
  for (;;) {
    const char *colon = strchr(p, ':');
    size_t seg_len = colon != NULL ? (size_t)(colon - p) : strlen(p);
    if (seg_len == 0) {
      seg[0] = '.';
      seg[1] = '\0';
    } else {
      if (seg_len >= sizeof(seg)) {
        seg_len = sizeof(seg) - 1u;
      }
      memcpy(seg, p, seg_len);
      seg[seg_len] = '\0';
    }
    scan_dir_for_versioned_tool(seg, prefix, best, sizeof(best),
                                &best_version, &have_best);
    if (colon == NULL) {
      break;
    }
    p = colon + 1;
  }
  if (have_best && strlen(best) < out_size) {
    strcpy(out, best);
    return 1;
  }
  return 0;
}

static int search_standard_llvm_dirs(const char *tool_name, char *out,
                                     size_t out_size) {
  static const char *const direct_dirs[] = {
      "/usr/local/opt/llvm/bin", "/opt/homebrew/opt/llvm/bin",
      "/usr/local/llvm/bin",     "/opt/llvm/bin",
      "/usr/lib/llvm/bin",       "/usr/lib64/llvm/bin",
      NULL};
  for (size_t i = 0; direct_dirs[i] != NULL; i++) {
    char *candidate = join_path(direct_dirs[i], tool_name);
    if (candidate == NULL) {
      continue;
    }
    int ok = is_executable_file(candidate) &&
             strlen(candidate) < out_size;
    if (ok) {
      strcpy(out, candidate);
    }
    free(candidate);
    if (ok) {
      return 1;
    }
  }
  static const char *const parents[] = {"/usr/lib", "/usr/lib64",
                                        "/usr/local", "/opt", NULL};
  char tool_prefix[128];
  int tpn = snprintf(tool_prefix, sizeof(tool_prefix), "%s-", tool_name);
  char best[LANG_LLVM_TOOL_PATH_MAX];
  best[0] = '\0';
  int have_best = 0;
  int best_version = 0;
  for (size_t i = 0; parents[i] != NULL; i++) {
    DIR *d = opendir(parents[i]);
    if (d == NULL) {
      continue;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
      int llvm_version = 0;
      if (!parse_prefixed_version(ent->d_name, "llvm-", &llvm_version)) {
        continue;
      }
      char *llvm_dir = join_path(parents[i], ent->d_name);
      if (llvm_dir == NULL) {
        continue;
      }
      char *bin_dir = join_path(llvm_dir, "bin");
      if (bin_dir == NULL) {
        free(llvm_dir);
        continue;
      }
      char *candidate = join_path(bin_dir, tool_name);
      if (candidate != NULL) {
        consider_tool_candidate(candidate, llvm_version, best, sizeof(best),
                                &best_version, &have_best);
        free(candidate);
      }
      if (tpn > 0 && (size_t)tpn < sizeof(tool_prefix)) {
        scan_dir_for_versioned_tool(bin_dir, tool_prefix, best, sizeof(best),
                                    &best_version, &have_best);
      }
      free(bin_dir);
      free(llvm_dir);
    }
    (void)closedir(d);
  }
  if (have_best && strlen(best) < out_size) {
    strcpy(out, best);
    return 1;
  }
  return 0;
}

static int resolve_tool_ex(const char *override_path, const char *env_name,
                           const char *fallback, int allow_bolt_discovery,
                           char *out, size_t out_size) {
  const char *choice = NULL;
  int explicit_choice = 0;
  if (override_path != NULL && override_path[0] != '\0') {
    choice = override_path;
    explicit_choice = 1;
  } else if (env_name != NULL) {
    const char *env = getenv(env_name);
    if (env != NULL && env[0] != '\0') {
      choice = env;
      explicit_choice = 1;
    }
  }
  if (choice == NULL) {
    choice = fallback;
  }
  if (strchr(choice, '/') != NULL) {
    if (!is_executable_file(choice) || strlen(choice) >= out_size) {
      return 0;
    }
    strcpy(out, choice);
    return 1;
  }
  if (search_path_for_exact(choice, out, out_size)) {
    return 1;
  }
  if (!explicit_choice && allow_bolt_discovery) {
    if (search_path_versioned(fallback, out, out_size)) {
      return 1;
    }
    if (search_standard_llvm_dirs(fallback, out, out_size)) {
      return 1;
    }
  }
  return 0;
}

static int resolve_tool(const char *override_path, const char *env_name,
                        const char *fallback, char *out, size_t out_size) {
  return resolve_tool_ex(override_path, env_name, fallback, 0, out, out_size);
}

/* Discover BOLT from an explicit override, LLVM_BOLT/LLVM_BOLT_PATH, an
 * unversioned llvm-bolt on PATH, a versioned llvm-bolt-<N> on PATH (highest
 * version wins), or standard LLVM installation directories. Explicit
 * overrides never fall back to automatic discovery. */
static int resolve_bolt_tool(const char *override_path, char *out,
                             size_t out_size) {
  if (override_path != NULL && override_path[0] != '\0') {
    return resolve_tool_ex(override_path, NULL, "llvm-bolt", 1, out,
                           out_size);
  }
  const char *env = getenv("LLVM_BOLT");
  if (env == NULL || env[0] == '\0') {
    env = getenv("LLVM_BOLT_PATH");
  }
  if (env != NULL && env[0] != '\0') {
    return resolve_tool_ex(env, NULL, "llvm-bolt", 1, out, out_size);
  }
  return resolve_tool_ex(NULL, NULL, "llvm-bolt", 1, out, out_size);
}

/* Resolve an AArch64 user-mode emulator for training cross-built binaries
 * (QEMU env override, then qemu-aarch64-static / qemu-aarch64 on PATH). */
static int resolve_qemu(char *out, size_t out_size) {
  const char *env = getenv("QEMU");
  if (env != NULL && env[0] != '\0') {
    if (strchr(env, '/') != NULL) {
      if (is_executable_file(env) && strlen(env) < out_size) {
        strcpy(out, env);
        return 1;
      }
    } else if (search_path_for_exact(env, out, out_size)) {
      return 1;
    }
  }
  if (search_path_for_exact("qemu-aarch64-static", out, out_size)) {
    return 1;
  }
  return search_path_for_exact("qemu-aarch64", out, out_size);
}

/* Resolve an AArch64 linker for clang's `--ld-path=`. Returns 1 when found,
 * 0 when no linker is available (clang then uses its default cross linker),
 * and -1 when an explicit override names a non-executable path. */
static int resolve_lld(const LangLlvmPipelineOptions *options, char *out,
                       size_t out_size) {
  const char *explicit_path = NULL;
  const char *env_name = NULL;
  if (options->lld_path != NULL && options->lld_path[0] != '\0') {
    explicit_path = options->lld_path;
  } else {
    const char *env = getenv(LANG_LLVM_LLD_ENV);
    if (env != NULL && env[0] != '\0') {
      explicit_path = env;
      env_name = LANG_LLVM_LLD_ENV;
    }
  }
  if (explicit_path != NULL) {
    if (!is_executable_file(explicit_path) ||
        strlen(explicit_path) >= out_size) {
      if (env_name != NULL) {
        fprintf(stderr,
                "lang: error: %s='%s' does not name an executable linker\n",
                env_name, explicit_path);
      } else {
        fprintf(stderr,
                "lang: error: AArch64 linker '%s' is not executable\n",
                explicit_path);
      }
      return -1;
    }
    strcpy(out, explicit_path);
    return 1;
  }
  if (search_path_for_exact("ld.lld", out, out_size) ||
      search_path_for_exact("lld", out, out_size) ||
      search_standard_llvm_dirs("ld.lld", out, out_size)) {
    return 1;
  }
  return 0;
}

typedef struct LangArgv {
  char *items[LANG_LLVM_ARG_MAX];
  size_t count;
  int oom;
} LangArgv;

static void argv_init(LangArgv *a) {
  memset(a, 0, sizeof(*a));
  a->items[0] = NULL;
}

static void argv_add(LangArgv *a, const char *text) {
  if (a->oom) {
    return;
  }
  if (a->count + 1u >= LANG_LLVM_ARG_MAX) {
    a->oom = 1;
    return;
  }
  char *copy = (char *)malloc(strlen(text) + 1u);
  if (copy == NULL) {
    a->oom = 1;
    return;
  }
  strcpy(copy, text);
  a->items[a->count++] = copy;
  a->items[a->count] = NULL;
}

static void argv_addf(LangArgv *a, const char *fmt, ...) {
  if (a->oom) {
    return;
  }
  va_list ap;
  va_list ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (n < 0) {
    va_end(ap2);
    a->oom = 1;
    return;
  }
  size_t need = (size_t)n + 1u;
  char *buf = (char *)malloc(need);
  if (buf == NULL) {
    va_end(ap2);
    a->oom = 1;
    return;
  }
  (void)vsnprintf(buf, need, fmt, ap2);
  va_end(ap2);
  if (a->count + 1u >= LANG_LLVM_ARG_MAX) {
    free(buf);
    a->oom = 1;
    return;
  }
  a->items[a->count++] = buf;
  a->items[a->count] = NULL;
}

static void argv_free(LangArgv *a) {
  for (size_t i = 0; i < a->count; i++) {
    free(a->items[i]);
  }
  memset(a, 0, sizeof(*a));
}

static void print_command(const LangArgv *a) {
  fprintf(stderr, "lang-llvm: exec");
  for (size_t i = 0; i < a->count; i++) {
    fprintf(stderr, " %s", a->items[i]);
  }
  fputc('\n', stderr);
}

/* Returns 0 on child exit 0, 1 on nonzero child exit/signal, 2 on
 * fork/wait error. */
static int run_process(const LangArgv *a, const char *env_key,
                       const char *env_val, int verbose, int quiet_stdout) {
  if (a->count == 0 || a->oom) {
    fprintf(stderr, "lang: error: invalid command construction\n");
    return 2;
  }
  if (verbose) {
    print_command(a);
  }
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "lang: error: fork failed: %s\n", strerror(errno));
    return 2;
  }
  if (pid == 0) {
    if (quiet_stdout) {
      int devnull = open("/dev/null", O_WRONLY);
      if (devnull >= 0) {
        (void)dup2(devnull, STDOUT_FILENO);
        if (devnull != STDOUT_FILENO) {
          close(devnull);
        }
      }
    }
    (void)setenv("LC_ALL", "C", 1);
    (void)setenv("LANG", "C", 1);
    (void)setenv("TZ", "UTC", 1);
    (void)setenv("SOURCE_DATE_EPOCH", "0", 1);
    (void)setenv("ZERO_AR_DATE", "1", 1);
    if (env_key != NULL && env_val != NULL) {
      (void)setenv(env_key, env_val, 1);
    }
    execv(a->items[0], a->items);
    _exit(127);
  }
  int status = 0;
  for (;;) {
    pid_t w = waitpid(pid, &status, 0);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      fprintf(stderr, "lang: error: waitpid failed: %s\n", strerror(errno));
      return 2;
    }
    break;
  }
  if (WIFEXITED(status)) {
    int code = WEXITSTATUS(status);
    if (code == 0) {
      return 0;
    }
    if (code == 127) {
      fprintf(stderr, "lang: error: command '%s' could not be executed\n",
              a->items[0]);
      return 2;
    }
    return 1;
  }
  if (WIFSIGNALED(status)) {
    fprintf(stderr, "lang: error: command '%s' terminated by signal %d\n",
            a->items[0], WTERMSIG(status));
    return 1;
  }
  return 1;
}

/* ---------------------------------------------------------------------- */
/* Clang invocation                                                       */
/* ---------------------------------------------------------------------- */

static void add_sysroot_flag(LangArgv *a, const char *sysroot) {
  if (sysroot != NULL && sysroot[0] != '\0') {
    argv_addf(a, "--sysroot=%s", sysroot);
  }
}

/* Assemble an assembly source into a deterministic object path. Passing the
 * .S source straight to a clang link would let clang name its temporary object
 * nondeterministically (e.g. librt_x64-<rand>.o), leaking into the STT_FILE
 * symbol of the linked executable. x86-64 keeps the exact host flags; AArch64
 * cross-assembles with `--target=aarch64-linux-gnu -nostdlib -ffreestanding`. */
static int assemble_asm(const char *clang_path, const char *asm_src,
                        const char *obj_path, LangLlvmTarget target,
                        const char *sysroot, int verbose,
                        LangLlvmPipelineReport *report,
                        const char *wrapper_path) {
  LangArgv a;
  argv_init(&a);
  argv_add(&a, clang_path);
  add_sysroot_flag(&a, sysroot);
  if (target == LANG_LLVM_TARGET_AARCH64 ||
      target == LANG_LLVM_TARGET_RISCV64) {
    argv_addf(&a, "--target=%s",
              target == LANG_LLVM_TARGET_AARCH64
                  ? LANG_LLVM_TARGET_TRIPLE_AARCH64
                  : LANG_LLVM_TARGET_TRIPLE_RISCV64);
    if (target == LANG_LLVM_TARGET_RISCV64) {
      argv_add(&a, "-march=rv64i");
      argv_add(&a, "-mabi=lp64");
    }
    argv_add(&a, "-nostdlib");
    argv_add(&a, "-ffreestanding");
  }
  argv_add(&a, "-c");
  argv_add(&a, "-x");
  argv_add(&a, "assembler-with-cpp");
  argv_add(&a, "-fno-ident");
  if (wrapper_path != NULL) {
    argv_add(&a, "-include");
    argv_add(&a, wrapper_path);
  }
  argv_add(&a, "-o");
  argv_add(&a, obj_path);
  argv_add(&a, asm_src);
  if (report != NULL) {
    report->clang_invocations++;
  }
  int rc = run_process(&a, NULL, NULL, verbose, 0);
  argv_free(&a);
  if (rc != 0) {
    return rc;
  }
  if (!is_nonempty_file(obj_path)) {
    fprintf(stderr, "lang: error: clang produced no object '%s'\n", obj_path);
    return 1;
  }
  return 0;
}

static int write_runtime_wrapper_file(const char *workdir,
                                      char *out_path, size_t out_cap) {
  char *wrap_path = join_path(workdir, "runtime_wrap.S");
  if (wrap_path == NULL) {
    return 1;
  }
  int rc = 0;
  if (lang_runtime_write_wrapper_source != NULL) {
    rc = lang_runtime_write_wrapper_source(0, wrap_path);
  } else {
    /* Harness builds that omit build.c have no wrapper writer; create an
     * empty include so the runtime assembly still has deterministic args. */
    FILE *f = fopen(wrap_path, "wb");
    if (f == NULL) {
      rc = 2;
    } else if (fclose(f) != 0) {
      rc = 2;
    }
  }
  if (rc == 0) {
    snprintf(out_path, out_cap, "%s", wrap_path);
  }
  free(wrap_path);
  return rc;
}

static int invoke_clang(const char *clang_path, const char *ll_path,
                        const char *runtime_obj, const char *arm64_start_obj,
                        const char *out_path, LangLlvmTarget target,
                        const char *lld_path, const char *sysroot,
                        int opt_level, const char *seed,
                        int use_lto, int pgo_generate,
                        const char *pgo_use_profile,
                        const char *autofdo_profile, int verbose, int shared,
                        LangLlvmPipelineReport *report) {
  LangArgv a;
  argv_init(&a);
  argv_add(&a, clang_path);
  add_sysroot_flag(&a, sysroot);
  if (target == LANG_LLVM_TARGET_AARCH64 ||
      target == LANG_LLVM_TARGET_RISCV64) {
    argv_addf(&a, "--target=%s",
              target == LANG_LLVM_TARGET_AARCH64
                  ? LANG_LLVM_TARGET_TRIPLE_AARCH64
                  : LANG_LLVM_TARGET_TRIPLE_RISCV64);
    if (target == LANG_LLVM_TARGET_RISCV64) {
      argv_add(&a, "-march=rv64i");
      argv_add(&a, "-mabi=lp64");
    }
    argv_add(&a, "-nostdlib");
    argv_add(&a, "-ffreestanding");
    if (!shared) {
      argv_add(&a, "-static");
    }
    if (lld_path != NULL && lld_path[0] != '\0') {
      argv_addf(&a, "--ld-path=%s", lld_path);
    }
    argv_add(&a, "-Wl,--build-id=none");
    if (!shared) {
      argv_add(&a, "-Wl,-e,_start");
    }
  }
  if (shared) {
    argv_add(&a, "-shared");
    argv_add(&a, "-fPIC");
  }
  argv_add(&a, "-x");
  argv_add(&a, "ir");
  argv_addf(&a, "-O%d", opt_level);
  argv_add(&a, "-Wno-override-module");
  argv_addf(&a, "-frandom-seed=%s", seed);
  argv_add(&a, "-fno-ident");
  argv_add(&a, "-fno-omit-frame-pointer");
  if (use_lto) {
    argv_add(&a, "-flto");
  }
  if (pgo_generate) {
    argv_add(&a, "-fprofile-instr-generate");
  } else if (pgo_use_profile != NULL && pgo_use_profile[0] != '\0') {
    argv_addf(&a, "-fprofile-instr-use=%s", pgo_use_profile);
  }
  if (autofdo_profile != NULL && autofdo_profile[0] != '\0') {
    argv_addf(&a, "-fprofile-sample-use=%s", autofdo_profile);
  }
  argv_add(&a, "-o");
  argv_add(&a, out_path);
  argv_add(&a, ll_path);
  argv_add(&a, "-x");
  argv_add(&a, "none");
  argv_add(&a, runtime_obj);
  if (target == LANG_LLVM_TARGET_AARCH64 && arm64_start_obj != NULL) {
    argv_add(&a, arm64_start_obj);
  }
  if (report != NULL) {
    report->clang_invocations++;
  }
  int rc = run_process(&a, NULL, NULL, verbose, 0);
  argv_free(&a);
  return rc;
}


/* Link precompiled objects/archives and/or LLVM IR with the shared runtime.
 * Inputs stay in caller order; the runtime/startup objects are appended so
 * static archives can resolve lang_rt_* symbols later in the link line. */
static int invoke_clang_inputs(const char *clang_path,
                               const char *const *inputs, size_t input_count,
                               const char *runtime_obj,
                               const char *arm64_start_obj,
                               const char *out_path, LangLlvmTarget target,
                               const char *lld_path, const char *sysroot,
                               int opt_level,
                               const char *seed, int use_lto,
                               int pgo_generate, const char *pgo_use_profile,
                               const char *autofdo_profile, int verbose,
                               int shared, LangLlvmPipelineReport *report) {
  LangArgv a;
  argv_init(&a);
  argv_add(&a, clang_path);
  add_sysroot_flag(&a, sysroot);
  if (target == LANG_LLVM_TARGET_AARCH64 ||
      target == LANG_LLVM_TARGET_RISCV64) {
    argv_addf(&a, "--target=%s",
              target == LANG_LLVM_TARGET_AARCH64
                  ? LANG_LLVM_TARGET_TRIPLE_AARCH64
                  : LANG_LLVM_TARGET_TRIPLE_RISCV64);
    if (target == LANG_LLVM_TARGET_RISCV64) {
      argv_add(&a, "-march=rv64i");
      argv_add(&a, "-mabi=lp64");
    }
    argv_add(&a, "-nostdlib");
    argv_add(&a, "-ffreestanding");
    if (!shared) {
      argv_add(&a, "-static");
    }
    if (lld_path != NULL && lld_path[0] != '\0') {
      argv_addf(&a, "--ld-path=%s", lld_path);
    }
    argv_add(&a, "-Wl,--build-id=none");
    if (!shared) {
      argv_add(&a, "-Wl,-e,_start");
    }
  }
  if (shared) {
    argv_add(&a, "-shared");
    argv_add(&a, "-fPIC");
  }
  argv_addf(&a, "-O%d", opt_level);
  argv_addf(&a, "-frandom-seed=%s", seed);
  argv_add(&a, "-fno-ident");
  argv_add(&a, "-fno-omit-frame-pointer");
  if (use_lto) {
    argv_add(&a, "-flto");
  }
  if (pgo_generate) {
    argv_add(&a, "-fprofile-instr-generate");
  } else if (pgo_use_profile != NULL && pgo_use_profile[0] != '\0') {
    argv_addf(&a, "-fprofile-instr-use=%s", pgo_use_profile);
  }
  if (autofdo_profile != NULL && autofdo_profile[0] != '\0') {
    argv_addf(&a, "-fprofile-sample-use=%s", autofdo_profile);
  }
  argv_add(&a, "-o");
  argv_add(&a, out_path);
  for (size_t i = 0; i < input_count; i++) {
    argv_add(&a, inputs[i]);
  }
  argv_add(&a, runtime_obj);
  if (target == LANG_LLVM_TARGET_AARCH64 && arm64_start_obj != NULL) {
    argv_add(&a, arm64_start_obj);
  }
  if (report != NULL) {
    report->clang_invocations++;
  }
  int rc = run_process(&a, NULL, NULL, verbose, 0);
  argv_free(&a);
  return rc;
}

/* Compile one textual LLVM IR input to a deterministic relocatable object. */
static int compile_ir_input_object(const char *clang_path, const char *ll_path,
                                   const char *obj_path, LangLlvmTarget target,
                                   const char *sysroot, int opt_level,
                                   const char *seed, int use_lto,
                                   int pgo_generate, const char *pgo_use_profile,
                                   const char *autofdo_profile, int verbose,
                                   int pic, LangLlvmPipelineReport *report) {
  LangArgv a;
  argv_init(&a);
  argv_add(&a, clang_path);
  add_sysroot_flag(&a, sysroot);
  if (target == LANG_LLVM_TARGET_AARCH64 ||
      target == LANG_LLVM_TARGET_RISCV64) {
    argv_addf(&a, "--target=%s",
              target == LANG_LLVM_TARGET_AARCH64
                  ? LANG_LLVM_TARGET_TRIPLE_AARCH64
                  : LANG_LLVM_TARGET_TRIPLE_RISCV64);
    if (target == LANG_LLVM_TARGET_RISCV64) {
      argv_add(&a, "-march=rv64i");
      argv_add(&a, "-mabi=lp64");
    }
    argv_add(&a, "-ffreestanding");
  }
  argv_add(&a, "-x");
  argv_add(&a, "ir");
  argv_addf(&a, "-O%d", opt_level);
  argv_add(&a, "-Wno-override-module");
  argv_addf(&a, "-frandom-seed=%s", seed);
  argv_add(&a, "-fno-ident");
  argv_add(&a, "-fno-omit-frame-pointer");
  if (pic) {
    argv_add(&a, "-fPIC");
  }
  if (use_lto) {
    argv_add(&a, "-flto");
  }
  if (pgo_generate) {
    argv_add(&a, "-fprofile-instr-generate");
  } else if (pgo_use_profile != NULL && pgo_use_profile[0] != '\0') {
    argv_addf(&a, "-fprofile-instr-use=%s", pgo_use_profile);
  }
  if (autofdo_profile != NULL && autofdo_profile[0] != '\0') {
    argv_addf(&a, "-fprofile-sample-use=%s", autofdo_profile);
  }
  argv_add(&a, "-c");
  argv_add(&a, "-o");
  argv_add(&a, obj_path);
  argv_add(&a, ll_path);
  if (report != NULL) {
    report->clang_invocations++;
  }
  int rc = run_process(&a, NULL, NULL, verbose, 0);
  argv_free(&a);
  if (rc == 0 && !is_nonempty_file(obj_path)) {
    fprintf(stderr, "lang: error: clang produced no object '%s'\n", obj_path);
    return 1;
  }
  return rc;
}

static int has_llvm_ir_extension(const char *path);
static int is_archive_or_shared_path(const char *path) {
  size_t n = strlen(path);
  return (n >= 2u && strcmp(path + n - 2u, ".a") == 0) ||
         (n >= 3u && strcmp(path + n - 3u, ".so") == 0) ||
         (n >= 4u && strcmp(path + n - 4u, ".obj") == 0) ||
         (n >= 2u && strcmp(path + n - 2u, ".o") == 0) ||
         (n >= 6u && strcmp(path + n - 6u, ".dylib") == 0);
}

/* True when `path` should be compiled as Lang source in a multi-input link:
 * neither an object/archive/shared-library (by extension or container magic)
 * nor textual LLVM IR. */
static int is_link_source_path(const char *path) {
  if (is_archive_or_shared_path(path) || has_llvm_ir_extension(path) ||
      looks_like_llvm_ir(path)) {
    return 0;
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return 0;
  }
  unsigned char magic[8];
  size_t got = fread(magic, 1u, sizeof(magic), f);
  (void)fclose(f);
  if (got >= 4u && magic[0] == 0x7fu && magic[1] == 'E' && magic[2] == 'L' &&
      magic[3] == 'F') {
    return 0;
  }
  if (got >= 8u && memcmp(magic, "!<arch>\n", 8u) == 0) {
    return 0;
  }
  if (got >= 8u && memcmp(magic, "!<thin>\n", 8u) == 0) {
    return 0;
  }
  return 1;
}

/* ---------------------------------------------------------------------- */
/* Pipeline context                                                       */
/* ---------------------------------------------------------------------- */

typedef struct PipelineCtx {
  char *out_dir;
  char *workdir;
  char *ll_path;
  char *librt_obj;
  char *arm64_start_src;
  char *arm64_start_obj;
  char *link_out;
  char *bolt_out;
  char **pgo_raw_paths;
  int *pgo_raw_auto;
  int pgo_raw_count;
  char **owned_objs;
  size_t owned_obj_count;
  const char **link_inputs;
  size_t link_input_count;
  /* Multi-input link: pre-staged LLVM IR for Lang source inputs. */
  char **link_ll_paths;
  unsigned char *link_is_source;
} PipelineCtx;

static void ctx_free_raw_paths(PipelineCtx *ctx) {
  if (ctx->pgo_raw_paths != NULL) {
    for (int i = 0; i < ctx->pgo_raw_count; i++) {
      free(ctx->pgo_raw_paths[i]);
    }
    free(ctx->pgo_raw_paths);
  }
  free(ctx->pgo_raw_auto);
  ctx->pgo_raw_paths = NULL;
  ctx->pgo_raw_auto = NULL;
  ctx->pgo_raw_count = 0;
}

/* Unlink PGO raw profiles created by this build. `auto_only` removes only
 * pipeline-generated raw paths (explicit pgo_raw_profile_path bases are kept
 * after a successful merge). */
static void ctx_unlink_raw_paths(PipelineCtx *ctx, int auto_only) {
  for (int i = 0; i < ctx->pgo_raw_count; i++) {
    if (ctx->pgo_raw_paths == NULL || ctx->pgo_raw_paths[i] == NULL) {
      continue;
    }
    if (auto_only && (ctx->pgo_raw_auto == NULL || !ctx->pgo_raw_auto[i])) {
      continue;
    }
    (void)unlink(ctx->pgo_raw_paths[i]);
  }
}

static void ctx_dispose(PipelineCtx *ctx, int keep_temps,
                        LangLlvmPipelineReport *report) {
  if (ctx == NULL) {
    return;
  }
  if (ctx->workdir != NULL) {
    if (keep_temps) {
      fprintf(stderr,
              "lang: llvm pipeline: retained temporary files in '%s'\n",
              ctx->workdir);
      if (report != NULL) {
        snprintf(report->retained_work_dir,
                 sizeof(report->retained_work_dir), "%s", ctx->workdir);
      }
    } else {
      if (ctx->ll_path != NULL) {
        (void)unlink(ctx->ll_path);
      }
      if (ctx->librt_obj != NULL) {
        (void)unlink(ctx->librt_obj);
      }
      if (ctx->arm64_start_src != NULL) {
        (void)unlink(ctx->arm64_start_src);
      }
      if (ctx->arm64_start_obj != NULL) {
        (void)unlink(ctx->arm64_start_obj);
      }
      if (ctx->link_out != NULL) {
        (void)unlink(ctx->link_out);
      }
      if (ctx->bolt_out != NULL) {
        (void)unlink(ctx->bolt_out);
      }
      for (size_t oi = 0; oi < ctx->owned_obj_count; oi++) {
        if (ctx->owned_objs != NULL && ctx->owned_objs[oi] != NULL) {
          (void)unlink(ctx->owned_objs[oi]);
        }
        if (ctx->link_ll_paths != NULL && ctx->link_ll_paths[oi] != NULL) {
          (void)unlink(ctx->link_ll_paths[oi]);
        }
      }
      {
        char tmp_path[1024];
        int n = snprintf(tmp_path, sizeof(tmp_path), "%s/runtime_wrap.S",
                         ctx->workdir);
        if (n > 0 && (size_t)n < sizeof(tmp_path)) {
          (void)unlink(tmp_path);
        }
        n = snprintf(tmp_path, sizeof(tmp_path), "%s/runtime_wrap.S",
                     ctx->workdir);
        if (n > 0 && (size_t)n < sizeof(tmp_path)) {
          (void)unlink(tmp_path);
        }
      }
      (void)rmdir(ctx->workdir);
    }
  }
  free(ctx->out_dir);
  free(ctx->workdir);
  free(ctx->ll_path);
  free(ctx->librt_obj);
  free(ctx->arm64_start_src);
  free(ctx->arm64_start_obj);
  free(ctx->link_out);
  free(ctx->bolt_out);
  if (ctx->owned_objs != NULL) {
    for (size_t oi = 0; oi < ctx->owned_obj_count; oi++) {
      free(ctx->owned_objs[oi]);
    }
    free(ctx->owned_objs);
  }
  free(ctx->link_inputs);
  if (ctx->link_ll_paths != NULL) {
    for (size_t oi = 0; oi < ctx->owned_obj_count; oi++) {
      free(ctx->link_ll_paths[oi]);
    }
    free(ctx->link_ll_paths);
  }
  free(ctx->link_is_source);
  ctx_free_raw_paths(ctx);
  memset(ctx, 0, sizeof(*ctx));
}

/* ---------------------------------------------------------------------- */
/* Core pipeline                                                          */
/* ---------------------------------------------------------------------- */

static int validate_options(const LangLlvmPipelineOptions *opts) {
  if (opts->output_kind != LANG_LLVM_OUTPUT_EXECUTABLE &&
      opts->output_kind != LANG_LLVM_OUTPUT_SHARED) {
    const char *kind = lang_llvm_pipeline_output_name(opts->output_kind);
    if (opts->output_kind != LANG_LLVM_OUTPUT_OBJECT &&
        opts->output_kind != LANG_LLVM_OUTPUT_ASSEMBLY &&
        opts->output_kind != LANG_LLVM_OUTPUT_IR &&
        opts->output_kind != LANG_LLVM_OUTPUT_SHARED) {
      fprintf(stderr, "lang: error: invalid LLVM pipeline output kind\n");
      return 2;
    }
    if (opts->bolt) {
      fprintf(stderr,
              "lang: error: BOLT requires executable output (not "
              "--emit=obj/asm/ir)\n");
      return 2;
    }
    if (opts->pgo_train) {
      fprintf(stderr,
              "lang: error: PGO training requires executable output (not "
              "--emit=obj/asm/ir)\n");
      return 2;
    }
    if (opts->output_kind == LANG_LLVM_OUTPUT_IR &&
        opts->pgo_mode == LANG_LLVM_PGO_GENERATE) {
      fprintf(stderr,
              "lang: error: PGO generation requires executable output "
              "(not --emit=%s)\n",
              kind);
      return 2;
    }
  }
  if (opts->output_kind == LANG_LLVM_OUTPUT_SHARED) {
    if (opts->bolt) {
      fprintf(stderr,
              "lang: error: BOLT requires executable output (not "
              "--emit=shared)\n");
      return 2;
    }
    if (opts->pgo_train || opts->pgo_mode == LANG_LLVM_PGO_GENERATE) {
      fprintf(stderr,
              "lang: error: PGO generation/training requires executable "
              "output (not --emit=shared)\n");
      return 2;
    }
  }
  if (opts->opt_level < 0 || opts->opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  if (opts->target != LANG_LLVM_TARGET_X86_64 &&
      opts->target != LANG_LLVM_TARGET_AARCH64 &&
      opts->target != LANG_LLVM_TARGET_RISCV64) {
    fprintf(stderr, "lang: error: invalid LLVM pipeline target\n");
    return 2;
  }
  if (opts->input_kind != LANG_LLVM_INPUT_AUTO &&
      opts->input_kind != LANG_LLVM_INPUT_SOURCE &&
      opts->input_kind != LANG_LLVM_INPUT_IR) {
    fprintf(stderr, "lang: error: invalid LLVM pipeline input kind\n");
    return 2;
  }
  if (opts->pgo_mode != LANG_LLVM_PGO_NONE &&
      opts->pgo_mode != LANG_LLVM_PGO_GENERATE &&
      opts->pgo_mode != LANG_LLVM_PGO_USE) {
    fprintf(stderr, "lang: error: invalid LLVM pipeline PGO mode\n");
    return 2;
  }
  if (opts->train_argc < 0 || (opts->train_argc > 0 && opts->train_argv == NULL)) {
    fprintf(stderr, "lang: error: invalid PGO training arguments\n");
    return 2;
  }
  if (opts->pgo_runs < 1) {
    fprintf(stderr, "lang: error: PGO training runs must be >= 1\n");
    return 2;
  }
  if (opts->pgo_runs > LANG_LLVM_MAX_PGO_RUNS) {
    fprintf(stderr, "lang: error: PGO training runs must be <= %d\n",
            LANG_LLVM_MAX_PGO_RUNS);
    return 2;
  }
  if (opts->pgo_train && opts->pgo_mode != LANG_LLVM_PGO_GENERATE) {
    fprintf(stderr,
            "lang: error: PGO training requires --pgo=generate mode\n");
    return 2;
  }
  if (opts->pgo_mode == LANG_LLVM_PGO_GENERATE &&
      (opts->pgo_profile_path == NULL || opts->pgo_profile_path[0] == '\0')) {
    fprintf(stderr,
            "lang: error: PGO generate mode requires a profile output path\n");
    return 2;
  }
  if (opts->pgo_mode == LANG_LLVM_PGO_USE &&
      (opts->pgo_profile_path == NULL || opts->pgo_profile_path[0] == '\0')) {
    fprintf(stderr, "lang: error: PGO use mode requires a profile path\n");
    return 2;
  }
  if (opts->pgo_extra_profile_count < 0 ||
      opts->pgo_extra_profile_count > 64) {
    fprintf(stderr,
            "lang: error: PGO extra profile count must be 0..64\n");
    return 2;
  }
  if (opts->pgo_extra_profile_count > 0 &&
      (opts->pgo_extra_profiles == NULL ||
       opts->pgo_mode != LANG_LLVM_PGO_USE)) {
    fprintf(stderr,
            "lang: error: aggregated PGO profiles require --pgo=use and "
            "one or more extra profiles\n");
    return 2;
  }
  return 0;
}

/* Compile emitted LLVM IR to an object or assembly file without linking. */
static int invoke_clang_codegen(const char *clang_path, const char *ll_path,
                                const char *out_path, LangLlvmTarget target,
                                const char *sysroot, int opt_level,
                                const char *seed, int use_lto,
                                int pgo_generate, const char *pgo_use_profile,
                                const char *autofdo_profile, int asm_out,
                                int verbose, LangLlvmPipelineReport *report) {
  LangArgv a;
  argv_init(&a);
  argv_add(&a, clang_path);
  add_sysroot_flag(&a, sysroot);
  if (target == LANG_LLVM_TARGET_AARCH64 ||
      target == LANG_LLVM_TARGET_RISCV64) {
    argv_addf(&a, "--target=%s",
              target == LANG_LLVM_TARGET_AARCH64
                  ? LANG_LLVM_TARGET_TRIPLE_AARCH64
                  : LANG_LLVM_TARGET_TRIPLE_RISCV64);
    if (target == LANG_LLVM_TARGET_RISCV64) {
      argv_add(&a, "-march=rv64i");
      argv_add(&a, "-mabi=lp64");
    }
    argv_add(&a, "-ffreestanding");
  }
  argv_add(&a, "-x");
  argv_add(&a, "ir");
  argv_addf(&a, "-O%d", opt_level);
  argv_add(&a, "-Wno-override-module");
  argv_addf(&a, "-frandom-seed=%s", seed);
  argv_add(&a, "-fno-ident");
  argv_add(&a, "-fno-omit-frame-pointer");
  if (use_lto) {
    argv_add(&a, "-flto");
  }
  if (pgo_generate) {
    argv_add(&a, "-fprofile-instr-generate");
  } else if (pgo_use_profile != NULL && pgo_use_profile[0] != '\0') {
    argv_addf(&a, "-fprofile-instr-use=%s", pgo_use_profile);
  }
  if (autofdo_profile != NULL && autofdo_profile[0] != '\0') {
    argv_addf(&a, "-fprofile-sample-use=%s", autofdo_profile);
  }
  argv_add(&a, asm_out ? "-S" : "-c");
  argv_add(&a, "-o");
  argv_add(&a, out_path);
  argv_add(&a, ll_path);
  if (report != NULL) {
    report->clang_invocations++;
  }
  int rc = run_process(&a, NULL, NULL, verbose, 0);
  argv_free(&a);
  return rc;
}

static int merge_pgo_profiles(const char *workdir, const char *profdata_path,
                              const char *primary,
                              const char *const *extras, int extra_count,
                              char *out_path, size_t out_cap, int verbose) {
  if (snprintf(out_path, out_cap, "%s/merged.profdata", workdir) <= 0 ||
      strlen(out_path) >= out_cap) {
    return -1;
  }
  (void)unlink(out_path);
  LangArgv merge;
  argv_init(&merge);
  argv_add(&merge, profdata_path);
  argv_add(&merge, "merge");
  argv_add(&merge, "-sparse");
  argv_add(&merge, primary);
  for (int i = 0; i < extra_count; i++) {
    argv_add(&merge, extras[i]);
  }
  argv_add(&merge, "-o");
  argv_add(&merge, out_path);
  int rc = run_process(&merge, NULL, NULL, verbose, 0);
  argv_free(&merge);
  if (rc != 0 || !is_nonempty_file(out_path)) {
    (void)unlink(out_path);
    return -1;
  }
  return 0;
}

typedef struct LlvmCacheState {
  int active;
  unsigned char key[32];
  LangBuildCacheStatus status;
  LangBuildCacheOptions opts;
  char tag[160];
  LangProgram *prog;
  int input_was_ir;
} LlvmCacheState;

static void llvm_cache_state_free(LlvmCacheState *state) {
  if (state == NULL) {
    return;
  }
  if (state->prog != NULL) {
    lang_program_free(state->prog);
    state->prog = NULL;
  }
}

static int llvm_hash_program(LangBuildCacheKey *key,
                             const LangProgram *prog) {
  size_t nmods = lang_program_module_count(prog);
  lang_build_cache_key_u32(key, (uint32_t)nmods);
  for (size_t i = 0; i < nmods; i++) {
    const char *p = lang_program_module_path(prog, i);
    unsigned char csha[32];
    unsigned char iface[32];
    if (!lang_program_module_content_sha256(prog, i, csha) ||
        !lang_program_module_interface_hash(prog, i, iface)) {
      return -1;
    }
    lang_build_cache_key_str(key, p != NULL ? p : "");
    lang_build_cache_key_bytes(key, csha, 32u);
    lang_build_cache_key_bytes(key, iface, 32u);
  }
  size_t nedges = lang_program_import_edge_count(prog);
  lang_build_cache_key_u32(key, (uint32_t)nedges);
  for (size_t i = 0; i < nedges; i++) {
    size_t from = 0;
    size_t to = 0;
    if (lang_program_import_edge(prog, i, &from, &to) == 0) {
      lang_build_cache_key_u32(key, (uint32_t)from);
      lang_build_cache_key_u32(key, (uint32_t)to);
    }
  }
  return 0;
}

static int llvm_cache_load_program(const char *path, unsigned jobs,
                                   LangProgram **out) {
  *out = NULL;
  char *src = NULL;
  size_t src_len = 0;
  if (read_whole_file(path, &src, &src_len) != 0) {
    free(src);
    return 0;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  int lrc = lang_program_load_source_jobs(path, src, src_len, jobs, &prog,
                                          &diag);
  free(src);
  if (lrc != 0) {
    return 0;
  }
  *out = prog;
  return 1;
}

static void llvm_key_file_opt(LangBuildCacheKey *key, const char *label,
                              const char *path) {
  lang_build_cache_key_str(key, label);
  if (path != NULL && path[0] != '\0') {
    lang_build_cache_key_file(key, path);
  } else {
    lang_build_cache_key_str(key, "none");
  }
}

static int llvm_link_input_is_ir(const char *path) {
  return !is_archive_or_shared_path(path) &&
         (has_llvm_ir_extension(path) || looks_like_llvm_ir(path));
}

static int llvm_link_input_is_source(const char *path) {
  return !llvm_link_input_is_ir(path) && is_link_source_path(path);
}

static int llvm_cache_compute_key(const LangLlvmPipelineOptions *o,
                                  const char *input_path,
                                  const char *const *link_inputs,
                                  size_t link_input_count,
                                  LangProgram **out_prog,
                                  int *out_input_was_ir,
                                  unsigned char out_key[32]) {
  *out_prog = NULL;
  *out_input_was_ir = 0;
  LangBuildCacheKey key;
  lang_build_cache_key_init(&key);
  lang_build_cache_key_str(&key, "llvm-pipeline");
  lang_build_cache_key_u32(&key, (uint32_t)o->output_kind);
  lang_build_cache_key_u32(&key, (uint32_t)o->target);
  lang_build_cache_key_u32(&key, (uint32_t)o->opt_level);
  lang_build_cache_key_u32(&key, (uint32_t)(o->min_size != 0));
  lang_build_cache_key_u32(&key, (uint32_t)o->input_kind);
  lang_build_cache_key_u32(&key, (uint32_t)(o->lto != 0));
  lang_build_cache_key_u32(&key, (uint32_t)o->pgo_mode);
  lang_build_cache_key_u32(&key, (uint32_t)(o->bolt != 0));
  lang_build_cache_key_u32(&key,
                           (uint32_t)(o->pgo_extra_profile_count < 0
                                          ? 0
                                          : o->pgo_extra_profile_count));
  const char *seed = o->random_seed;
  if (seed == NULL || seed[0] == '\0') {
    seed = LANG_LLVM_PIPELINE_DEFAULT_SEED;
  }
  lang_build_cache_key_str(&key, seed);
  lang_build_cache_key_str(&key, lang_ir_get_layout_mode() ==
                                           LANG_IR_LAYOUT_COMPACT
                                       ? "layout-compact"
                                       : "layout-decl");
  lang_build_cache_key_str(&key, o->sysroot != NULL ? o->sysroot : "");
  if (o->sysroot != NULL && o->sysroot[0] != '\0') {
    lang_build_cache_key_path_state(&key, o->sysroot);
  }
  llvm_key_file_opt(&key, "ir-profile", o->ir_profile_path);
  lang_build_cache_key_str(&key, o->profile_out_path != NULL
                                      ? o->profile_out_path
                                      : "");
  llvm_key_file_opt(&key, "pgo-primary", o->pgo_profile_path);
  if (o->pgo_mode == LANG_LLVM_PGO_USE) {
    for (int i = 0; i < o->pgo_extra_profile_count; i++) {
      const char *path = o->pgo_extra_profiles != NULL
                             ? o->pgo_extra_profiles[i]
                             : NULL;
      llvm_key_file_opt(&key, "pgo-extra", path);
    }
  }
  llvm_key_file_opt(&key, "autofdo", o->autofdo_profile_path);
  llvm_key_file_opt(&key, "bolt-profile", o->bolt_profile_path);

  int need_clang = o->output_kind != LANG_LLVM_OUTPUT_IR;
  char clang_path[LANG_LLVM_TOOL_PATH_MAX];
  clang_path[0] = '\0';
  if (need_clang) {
    if (!resolve_tool(o->clang_path, "CLANG", "clang", clang_path,
                      sizeof(clang_path))) {
      return 0;
    }
    llvm_key_file_opt(&key, "clang", clang_path);
  } else {
    lang_build_cache_key_str(&key, "clang-not-needed");
  }
  int need_runtime = o->output_kind == LANG_LLVM_OUTPUT_EXECUTABLE ||
                     o->output_kind == LANG_LLVM_OUTPUT_SHARED;
  if (need_runtime) {
    char runtime_src[LANG_LLVM_TOOL_PATH_MAX];
    if (!resolve_runtime_source(o, runtime_src, sizeof(runtime_src))) {
      return 0;
    }
    llvm_key_file_opt(&key, "runtime-src", runtime_src);
  } else {
    lang_build_cache_key_str(&key, "runtime-not-needed");
  }
  if (o->lld_path != NULL && o->lld_path[0] != '\0') {
    llvm_key_file_opt(&key, "lld-option", o->lld_path);
  }
  const char *lld_env = getenv(LANG_LLVM_LLD_ENV);
  if (lld_env != NULL && lld_env[0] != '\0') {
    lang_build_cache_key_str(&key, "lld-env");
    lang_build_cache_key_str(&key, lld_env);
  }
  if (o->target == LANG_LLVM_TARGET_AARCH64 && need_runtime) {
    char lld_path[LANG_LLVM_TOOL_PATH_MAX];
    int lrc = resolve_lld(o, lld_path, sizeof(lld_path));
    if (lrc < 0) {
      return 0;
    }
    if (lrc > 0) {
      llvm_key_file_opt(&key, "lld", lld_path);
    } else {
      lang_build_cache_key_str(&key, "lld-default");
    }
  }
  if (o->bolt) {
    char bolt_path[LANG_LLVM_TOOL_PATH_MAX];
    if (resolve_bolt_tool(o->llvm_bolt_path, bolt_path, sizeof(bolt_path))) {
      llvm_key_file_opt(&key, "bolt-tool", bolt_path);
    } else {
      lang_build_cache_key_str(&key, "bolt-missing");
    }
  }
  if (o->pgo_mode == LANG_LLVM_PGO_USE &&
      o->pgo_extra_profile_count > 0) {
    char profdata_path[LANG_LLVM_TOOL_PATH_MAX];
    if (resolve_tool(o->llvm_profdata_path, "LLVM_PROFDATA", "llvm-profdata",
                     profdata_path, sizeof(profdata_path))) {
      llvm_key_file_opt(&key, "profdata", profdata_path);
    } else {
      lang_build_cache_key_str(&key, "profdata-missing");
    }
  }

  if (link_input_count > 0) {
    lang_build_cache_key_str(&key, "llvm-link");
    lang_build_cache_key_u32(&key, (uint32_t)link_input_count);
    for (size_t i = 0; i < link_input_count; i++) {
      const char *in = link_inputs[i];
      if (llvm_link_input_is_source(in)) {
        LangProgram *prog = NULL;
        if (!llvm_cache_load_program(in, o->jobs, &prog)) {
          return 0;
        }
        lang_build_cache_key_str(&key, "source");
        int hrc = llvm_hash_program(&key, prog);
        lang_program_free(prog);
        if (hrc != 0) {
          return 0;
        }
      } else {
        lang_build_cache_key_str(&key, "file");
        lang_build_cache_key_file(&key, in);
      }
    }
  } else if (input_path != NULL) {
    int as_ir = 0;
    if (o->input_kind == LANG_LLVM_INPUT_IR) {
      as_ir = 1;
    } else if (o->input_kind == LANG_LLVM_INPUT_SOURCE) {
      as_ir = 0;
    } else {
      as_ir = looks_like_llvm_ir(input_path);
    }
    *out_input_was_ir = as_ir;
    if (as_ir) {
      lang_build_cache_key_str(&key, "input-ir");
      lang_build_cache_key_file(&key, input_path);
    } else {
      LangProgram *prog = NULL;
      if (!llvm_cache_load_program(input_path, o->jobs, &prog)) {
        return 0;
      }
      lang_build_cache_key_str(&key, "input-source");
      int hrc = llvm_hash_program(&key, prog);
      if (hrc != 0) {
        lang_program_free(prog);
        return 0;
      }
      *out_prog = prog;
    }
  } else {
    return 0;
  }
  lang_build_cache_key_final(&key, out_key);
  return 1;
}

static void llvm_fill_cache_hit_report(LangLlvmPipelineReport *rep,
                                       const LangLlvmPipelineOptions *o,
                                       const LlvmCacheState *state) {
  rep->target = o->target;
  rep->output_kind = o->output_kind;
  rep->input_was_ir = state->input_was_ir;
  rep->clang_available = o->output_kind != LANG_LLVM_OUTPUT_IR;
  rep->lto = o->lto ? LANG_LLVM_STAGE_USED : LANG_LLVM_STAGE_SKIPPED;
  if (o->pgo_mode == LANG_LLVM_PGO_USE) {
    int usable = is_regular_readable(o->pgo_profile_path) &&
                 is_nonempty_file(o->pgo_profile_path);
    rep->pgo = usable ? LANG_LLVM_STAGE_USED : LANG_LLVM_STAGE_FALLBACK;
    snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
             usable ? "profile_used" : "profile_unavailable");
  } else if (o->pgo_mode == LANG_LLVM_PGO_NONE) {
    rep->pgo = LANG_LLVM_STAGE_SKIPPED;
    snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s", "disabled");
  }
  if (o->autofdo_profile_path != NULL &&
      o->autofdo_profile_path[0] != '\0') {
    int usable = is_regular_readable(o->autofdo_profile_path) &&
                 is_nonempty_file(o->autofdo_profile_path);
    rep->autofdo = usable ? LANG_LLVM_STAGE_USED : LANG_LLVM_STAGE_SKIPPED;
    snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
             usable ? "profile_used" : "profile_unavailable");
  } else {
    rep->autofdo = LANG_LLVM_STAGE_SKIPPED;
    snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
             "disabled");
  }
  if (o->bolt) {
    char bolt_path[LANG_LLVM_TOOL_PATH_MAX];
    if (resolve_bolt_tool(o->llvm_bolt_path, bolt_path,
                          sizeof(bolt_path))) {
      rep->llvm_bolt_available = 1;
      snprintf(rep->bolt_tool, sizeof(rep->bolt_tool), "%s", bolt_path);
      rep->bolt = LANG_LLVM_STAGE_USED;
      snprintf(rep->bolt_detail, sizeof(rep->bolt_detail), "%s", "used");
    } else {
      rep->llvm_bolt_available = 0;
      rep->bolt_tool[0] = '\0';
      rep->bolt = LANG_LLVM_STAGE_SKIPPED;
      snprintf(rep->bolt_detail, sizeof(rep->bolt_detail), "%s",
               "not_found");
    }
  } else {
    rep->bolt = LANG_LLVM_STAGE_SKIPPED;
    snprintf(rep->bolt_detail, sizeof(rep->bolt_detail), "%s", "disabled");
  }
  rep->clang_invocations = 0;
  rep->retained_work_dir[0] = '\0';
}

static int llvm_cache_prepare(const LangLlvmPipelineOptions *options,
                              const char *input_path,
                              const char *const *link_inputs,
                              size_t link_input_count,
                              const char *out_path,
                              LlvmCacheState *state,
                              LangLlvmPipelineReport *rep) {
  memset(state, 0, sizeof(*state));
  state->status = LANG_BUILD_CACHE_DISABLED;
  if (options->pgo_mode == LANG_LLVM_PGO_GENERATE || options->pgo_train ||
      options->keep_temps || options->verbose) {
    return 0;
  }
  state->opts.backend = 5;
  state->opts.opt_level = options->opt_level;
  state->opts.min_size = options->min_size != 0;
  state->opts.layout_mode = (int)lang_ir_get_layout_mode();
  state->opts.target = (int)options->target;
  state->opts.runtime_mode = 1;
  state->opts.debug_mode = 0;
  state->opts.ir_profile_path = options->ir_profile_path;
  state->opts.profile_out_path = options->profile_out_path;
  state->opts.sysroot = options->sysroot;
  state->opts.pgo_profile_path = options->pgo_profile_path;
  (void)snprintf(state->tag, sizeof(state->tag),
                 "llvm:%s:lto=%d:pgo=%d:bolt=%d",
                 lang_llvm_pipeline_output_name(options->output_kind),
                 options->lto != 0, (int)options->pgo_mode,
                 options->bolt != 0);
  state->opts.extra_tag = state->tag;
  if (!llvm_cache_compute_key(options, input_path, link_inputs,
                              link_input_count, &state->prog,
                              &state->input_was_ir, state->key)) {
    llvm_cache_state_free(state);
    return 0;
  }
  state->active = 1;
  if (!lang_build_cache_is_enabled()) {
    state->status = LANG_BUILD_CACHE_DISABLED;
    return 0;
  }
  const char *artifact = "llvm-ir";
  unsigned mode = 0644u;
  switch (options->output_kind) {
  case LANG_LLVM_OUTPUT_EXECUTABLE:
    artifact = "llvm-executable";
    mode = 0755u;
    break;
  case LANG_LLVM_OUTPUT_OBJECT:
    artifact = "llvm-object";
    break;
  case LANG_LLVM_OUTPUT_ASSEMBLY:
    artifact = "llvm-assembly";
    break;
  case LANG_LLVM_OUTPUT_IR:
    artifact = "llvm-ir";
    break;
  case LANG_LLVM_OUTPUT_SHARED:
    artifact = "llvm-shared";
    mode = 0755u;
    break;
  }
  const char *unit = input_path;
  if (link_input_count > 0) {
    unit = link_inputs[0] != NULL ? link_inputs[0] : out_path;
  } else if (unit == NULL) {
    unit = out_path;
  } else if (state->prog != NULL) {
    const char *mp = lang_program_module_path(state->prog, 0);
    if (mp != NULL) {
      unit = mp;
    }
  }
  uint8_t *data = NULL;
  size_t len = 0;
  LangBuildCacheStatus st = LANG_BUILD_CACHE_MISS;
  if (lang_build_cache_fetch(state->key, artifact, unit, &data, &len,
                             &st) != 0) {
    return 0;
  }
  state->status = st;
  if (st != LANG_BUILD_CACHE_HIT) {
    free(data);
    return 0;
  }
  int irc = llvm_install_atomic(out_path, data, len, mode);
  if (irc == 0) {
    lang_build_cache_record(artifact, unit, state->prog, &state->opts,
                            state->key, st, len, 0);
    llvm_fill_cache_hit_report(rep, options, state);
  }
  free(data);
  return irc == 0 ? 1 : -1;
}

static int run_pipeline(const LangIrModule *mod, const char *input_path,
                        const char *const *link_inputs, size_t link_input_count,
                        const char *out_path,
                        const LangLlvmPipelineOptions *options,
                        LangLlvmPipelineReport *report) {
  LangLlvmPipelineOptions defaults;
  if (options == NULL) {
    lang_llvm_pipeline_options_init(&defaults);
    options = &defaults;
  }
  LangLlvmPipelineReport local_report;
  LangLlvmPipelineReport *rep = report != NULL ? report : &local_report;
  lang_llvm_pipeline_report_init(rep);

  if (out_path == NULL || out_path[0] == '\0') {
    fprintf(stderr, "lang: error: missing output path\n");
    return 2;
  }
  if (link_input_count > 0) {
    if (link_inputs == NULL) {
      fprintf(stderr, "lang: error: missing LLVM link inputs\n");
      return 2;
    }
    for (size_t i = 0; i < link_input_count; i++) {
      if (link_inputs[i] == NULL || link_inputs[i][0] == '\0') {
        fprintf(stderr, "lang: error: empty LLVM link input path\n");
        return 2;
      }
      if (!is_regular_readable(link_inputs[i])) {
        fprintf(stderr, "lang: error: cannot read LLVM link input '%s'\n",
                link_inputs[i]);
        return 2;
      }
    }
  } else if (mod == NULL && (input_path == NULL || input_path[0] == '\0')) {
    fprintf(stderr, "lang: error: missing input path or module\n");
    return 2;
  }
  int vrc = validate_options(options);
  if (vrc != 0) {
    return vrc;
  }
  if (options->target == LANG_LLVM_TARGET_RISCV64 &&
      (options->output_kind == LANG_LLVM_OUTPUT_EXECUTABLE ||
       options->output_kind == LANG_LLVM_OUTPUT_SHARED)) {
    fprintf(stderr,
            "lang: error: --backend=llvm --target=riscv64 executable/shared "
            "output is not supported (no verified RISC-V shared runtime); "
            "use --emit=obj/asm/ir or --backend=riscv64\n");
    return 2;
  }
  rep->target = options->target;
  rep->output_kind = options->output_kind;
  snprintf(rep->bolt_detail, sizeof(rep->bolt_detail), "%s",
           options->bolt ? "not_run" : "disabled");
  snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
           options->pgo_mode == LANG_LLVM_PGO_NONE ? "disabled" : "not_run");
  snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
           options->autofdo_profile_path != NULL &&
                   options->autofdo_profile_path[0] != '\0'
               ? "not_run"
               : "disabled");

  const char *seed = options->random_seed;
  if (seed == NULL || seed[0] == '\0') {
    seed = LANG_LLVM_PIPELINE_DEFAULT_SEED;
  }

  PipelineCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  char *out_base = NULL;
  int result = 1;

  if (split_out_path(out_path, &ctx.out_dir, &out_base) != 0) {
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  char *work_template = join_path(ctx.out_dir, ".lang-llvm-XXXXXX");
  if (work_template == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    free(out_base);
    free(ctx.out_dir);
    return 2;
  }
  char *workdir = mkdtemp(work_template);
  if (workdir == NULL) {
    fprintf(stderr, "lang: error: cannot create temp directory in '%s': %s\n",
            ctx.out_dir, strerror(errno));
    free(work_template);
    free(out_base);
    free(ctx.out_dir);
    return 2;
  }
  ctx.workdir = work_template;
  ctx.ll_path = join_path(ctx.workdir, "input.ll");
  ctx.librt_obj = join_path(ctx.workdir, "librt.o");
  if (options->target == LANG_LLVM_TARGET_AARCH64) {
    ctx.arm64_start_src = join_path(ctx.workdir, "start.S");
    ctx.arm64_start_obj = join_path(ctx.workdir, "start.o");
  }
  ctx.link_out = join_path(ctx.workdir, "linked.bin");
  ctx.bolt_out = join_path(ctx.workdir, "bolted.bin");
  if (ctx.ll_path == NULL || ctx.librt_obj == NULL ||
      ctx.link_out == NULL || ctx.bolt_out == NULL ||
      (options->target == LANG_LLVM_TARGET_AARCH64 &&
       (ctx.arm64_start_src == NULL || ctx.arm64_start_obj == NULL))) {
    fprintf(stderr, "lang: error: out of memory\n");
    free(out_base);
    ctx_dispose(&ctx, 0, rep);
    return 2;
  }
  free(out_base);
  out_base = NULL;

  if (link_input_count > 0) {
    if (options->output_kind != LANG_LLVM_OUTPUT_EXECUTABLE &&
        options->output_kind != LANG_LLVM_OUTPUT_SHARED) {
      fprintf(stderr,
              "lang: error: multi-input LLVM link requires executable "
              "or shared output\n");
      ctx_dispose(&ctx, 0, rep);
      return 2;
    }
    ctx.link_inputs =
        (const char **)calloc(link_input_count, sizeof(const char *));
    ctx.owned_objs = (char **)calloc(link_input_count, sizeof(char *));
    if (ctx.link_inputs == NULL || ctx.owned_objs == NULL) {
      fprintf(stderr, "lang: error: out of memory\n");
      ctx_dispose(&ctx, 0, rep);
      return 2;
    }
    ctx.link_input_count = link_input_count;
    ctx.owned_obj_count = link_input_count;
    ctx.link_ll_paths =
        (char **)calloc(link_input_count, sizeof(char *));
    ctx.link_is_source =
        (unsigned char *)calloc(link_input_count, sizeof(unsigned char));
    if (ctx.link_ll_paths == NULL || ctx.link_is_source == NULL) {
      fprintf(stderr, "lang: error: out of memory\n");
      ctx_dispose(&ctx, 0, rep);
      return 2;
    }
    for (size_t i = 0; i < link_input_count; i++) {
      const char *in = link_inputs[i];
      int is_ir = !is_archive_or_shared_path(in) &&
                  (has_llvm_ir_extension(in) || looks_like_llvm_ir(in));
      int is_source = !is_ir && is_link_source_path(in);
      if (is_ir || is_source) {
        char name[64];
        (void)snprintf(name, sizeof(name), "input_%zu.o", i);
        ctx.owned_objs[i] = join_path(ctx.workdir, name);
        if (ctx.owned_objs[i] == NULL) {
          fprintf(stderr, "lang: error: out of memory\n");
          ctx_dispose(&ctx, 0, rep);
          return 2;
        }
        ctx.link_inputs[i] = ctx.owned_objs[i];
        if (is_source) {
          (void)snprintf(name, sizeof(name), "input_%zu.ll", i);
          ctx.link_ll_paths[i] = join_path(ctx.workdir, name);
          if (ctx.link_ll_paths[i] == NULL) {
            fprintf(stderr, "lang: error: out of memory\n");
            ctx_dispose(&ctx, 0, rep);
            return 2;
          }
          ctx.link_is_source[i] = 1u;
        }
      } else {
        ctx.link_inputs[i] = in;
      }
    }
  }

  LlvmCacheState lcache;
  memset(&lcache, 0, sizeof(lcache));
  if (mod == NULL) {
    int cache_rc = llvm_cache_prepare(options, input_path, link_inputs,
                                      link_input_count, out_path, &lcache,
                                      rep);
    if (cache_rc < 0) {
      llvm_cache_state_free(&lcache);
      ctx_dispose(&ctx, 0, rep);
      return 2;
    }
    if (cache_rc > 0) {
      llvm_cache_state_free(&lcache);
      ctx_dispose(&ctx, 0, rep);
      return 0;
    }
  }

  /* Produce textual LLVM IR inside the work directory. */
  if (link_input_count == 0 && mod != NULL) {
    rep->input_was_ir = 0;
    int erc = emit_module_ir_file(mod, ctx.ll_path, options->opt_level,
                                  options->target, 0,
                                  options->output_kind ==
                                      LANG_LLVM_OUTPUT_SHARED);
    if (erc != 0) {
      result = erc;
      goto cleanup;
    }
  } else if (link_input_count == 0) {
    int as_ir = 0;
    if (options->input_kind == LANG_LLVM_INPUT_IR) {
      as_ir = 1;
    } else if (options->input_kind == LANG_LLVM_INPUT_SOURCE) {
      as_ir = 0;
    } else {
      as_ir = looks_like_llvm_ir(input_path);
    }
    if (as_ir) {
      rep->input_was_ir = 1;
      int crc = copy_file_bytes(input_path, ctx.ll_path);
      if (crc != 0) {
        result = crc;
        goto cleanup;
      }
    } else {
      rep->input_was_ir = 0;
      LangIrModule *irm = NULL;
      int crc = compile_source_to_module(
          input_path, options->opt_level, options->min_size, options->jobs,
          options->output_kind == LANG_LLVM_OUTPUT_SHARED,
          options->ir_profile_path, options->profile_out_path, &irm);
      if (crc != 0) {
        result = crc;
        goto cleanup;
      }
      int erc = emit_module_ir_file(irm, ctx.ll_path, options->opt_level,
                                    options->target, 0,
                                    options->output_kind ==
                                        LANG_LLVM_OUTPUT_SHARED);
      lang_ir_module_free(irm);
      if (erc != 0) {
        result = erc;
        goto cleanup;
      }
    }
  }

  /* Textual LLVM IR output: install the emitted module verbatim. No external
   * tool is invoked, so LTO/PGO/AutoFDO/BOLT stay "skipped" (PGO generation
   * and BOLT are rejected by validate_options for this output kind). */
  if (link_input_count == 0 &&
      options->output_kind == LANG_LLVM_OUTPUT_IR) {
    if (chmod(ctx.ll_path, 0644) != 0) {
      fprintf(stderr, "lang: error: cannot chmod '%s': %s\n", ctx.ll_path,
              strerror(errno));
      result = 2;
      goto cleanup;
    }
    if (rename(ctx.ll_path, out_path) != 0) {
      int crc = copy_file_bytes(ctx.ll_path, out_path);
      if (crc != 0) {
        fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
                strerror(errno));
        result = 2;
        goto cleanup;
      }
    }
    result = 0;
    goto cleanup;
  }

  /* Resolve external tools once; optional tools may be missing. */
  char clang_path[LANG_LLVM_TOOL_PATH_MAX];
  char profdata_path[LANG_LLVM_TOOL_PATH_MAX];
  char bolt_path[LANG_LLVM_TOOL_PATH_MAX];
  if (!resolve_tool(options->clang_path, "CLANG", "clang", clang_path,
                    sizeof(clang_path))) {
    fprintf(stderr,
            "lang: error: LLVM pipeline cannot find 'clang' "
            "(set CLANG or options->clang_path)\n");
    result = 1;
    goto cleanup;
  }
  rep->clang_available = 1;
  if (ctx.link_input_count > 0 && ctx.link_is_source != NULL) {
    int n_main = 0;
    for (size_t i = 0; i < ctx.link_input_count; i++) {
      if (!ctx.link_is_source[i]) {
        continue;
      }
      LangIrModule *irm = NULL;
      int crc = compile_source_to_module(link_inputs[i], options->opt_level,
                                         options->min_size, options->jobs, 1,
                                         options->ir_profile_path,
                                         options->profile_out_path, &irm);
      if (crc != 0) {
        result = crc;
        goto cleanup;
      }
      int has_main = 0;
      for (size_t fi = 0; fi < irm->n_funcs; fi++) {
        if (!irm->funcs[fi].is_extern && irm->funcs[fi].name != NULL &&
            strcmp(irm->funcs[fi].name, "main") == 0) {
          has_main = 1;
          break;
        }
      }
      if (has_main) {
        n_main++;
      }
      int shared_out = options->output_kind == LANG_LLVM_OUTPUT_SHARED;
      int erc = emit_module_ir_file(irm, ctx.link_ll_paths[i],
                                    options->opt_level, options->target,
                                    shared_out ? 1 : !has_main,
                                    shared_out);
      lang_ir_module_free(irm);
      if (erc != 0) {
        result = erc;
        goto cleanup;
      }
    }
    if (n_main > 1 && options->output_kind != LANG_LLVM_OUTPUT_SHARED) {
      fprintf(stderr,
              "lang: error: multiple Lang source inputs define main\n");
      result = 1;
      goto cleanup;
    }
  }
  if (options->output_kind == LANG_LLVM_OUTPUT_OBJECT ||
      options->output_kind == LANG_LLVM_OUTPUT_ASSEMBLY) {
    int asm_out = options->output_kind == LANG_LLVM_OUTPUT_ASSEMBLY;
    int want_autofdo = 0;
    if (options->autofdo_profile_path != NULL &&
        options->autofdo_profile_path[0] != '\0') {
      if (is_regular_readable(options->autofdo_profile_path) &&
          is_nonempty_file(options->autofdo_profile_path)) {
        want_autofdo = 1;
      } else {
        fprintf(stderr,
                "lang: warning: AutoFDO sample profile '%s' is missing, "
                "unreadable, or empty; skipping AutoFDO\n",
                options->autofdo_profile_path);
        snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
                 "profile_unavailable");
      }
    }
    int want_pgo_use = 0;
    if (options->pgo_mode == LANG_LLVM_PGO_USE) {
      if (is_regular_readable(options->pgo_profile_path) &&
          is_nonempty_file(options->pgo_profile_path)) {
        want_pgo_use = 1;
      } else {
        fprintf(stderr,
                "lang: warning: PGO profile '%s' is missing, unreadable, or "
                "empty; falling back to a non-PGO build\n",
                options->pgo_profile_path);
        snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
                 "profile_unavailable");
      }
    }
    int use_lto = options->lto ? 1 : 0;
    int use_autofdo = want_autofdo;
    int use_pgo_use = want_pgo_use;
    int crc = 1;
    for (;;) {
      (void)unlink(ctx.link_out);
      crc = invoke_clang_codegen(
          clang_path, ctx.ll_path, ctx.link_out, options->target,
          options->sysroot, options->opt_level, seed, use_lto,
          options->pgo_mode == LANG_LLVM_PGO_GENERATE,
          use_pgo_use ? options->pgo_profile_path : NULL,
          use_autofdo ? options->autofdo_profile_path : NULL, asm_out,
          options->verbose, rep);
      if (crc == 0 || crc != 1) {
        break;
      }
      if (use_autofdo) {
        fprintf(stderr,
                "lang: warning: clang failed with AutoFDO enabled; "
                "retrying without AutoFDO\n");
        use_autofdo = 0;
        continue;
      }
      if (use_pgo_use) {
        fprintf(stderr,
                "lang: warning: clang failed with PGO profile; "
                "retrying without PGO\n");
        use_pgo_use = 0;
        continue;
      }
      if (use_lto) {
        fprintf(stderr,
                "lang: warning: clang LTO compile failed; "
                "retrying without LTO\n");
        use_lto = 0;
        continue;
      }
      break;
    }
    if (crc != 0) {
      if (options->lto) {
        rep->lto = LANG_LLVM_STAGE_FAILED;
      }
      if (want_autofdo) {
        rep->autofdo = LANG_LLVM_STAGE_FAILED;
        snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
                 "failed");
      }
      if (want_pgo_use || options->pgo_mode == LANG_LLVM_PGO_GENERATE) {
        rep->pgo = LANG_LLVM_STAGE_FAILED;
        snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s", "failed");
      }
      fprintf(stderr, "lang: error: clang failed to compile '%s'\n",
              out_path);
      result = 1;
      goto cleanup;
    }
    rep->lto = options->lto != 0
                   ? (use_lto ? LANG_LLVM_STAGE_USED
                              : LANG_LLVM_STAGE_FALLBACK)
                   : LANG_LLVM_STAGE_SKIPPED;
    if (options->autofdo_profile_path != NULL &&
        options->autofdo_profile_path[0] != '\0') {
      rep->autofdo = want_autofdo
                         ? (use_autofdo ? LANG_LLVM_STAGE_USED
                                        : LANG_LLVM_STAGE_FALLBACK)
                         : LANG_LLVM_STAGE_SKIPPED;
    }
    if (options->pgo_mode != LANG_LLVM_PGO_NONE) {
      if (options->pgo_mode == LANG_LLVM_PGO_GENERATE) {
        rep->pgo = LANG_LLVM_STAGE_USED;
        snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
                 "instrumented");
      } else {
        rep->pgo = want_pgo_use
                       ? (use_pgo_use ? LANG_LLVM_STAGE_USED
                                      : LANG_LLVM_STAGE_FALLBACK)
                       : LANG_LLVM_STAGE_FALLBACK;
        snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
                 want_pgo_use
                     ? (use_pgo_use ? "profile_used" : "profile_rejected")
                     : "profile_unavailable");
      }
    }
    if (options->autofdo_profile_path != NULL &&
        options->autofdo_profile_path[0] != '\0' && want_autofdo) {
      snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
               use_autofdo ? "profile_used" : "profile_rejected");
    }
    if (chmod(ctx.link_out, 0644) != 0) {
      fprintf(stderr, "lang: error: cannot chmod '%s': %s\n", ctx.link_out,
              strerror(errno));
      result = 2;
      goto cleanup;
    }
    if (rename(ctx.link_out, out_path) != 0) {
      fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
              strerror(errno));
      result = 2;
      goto cleanup;
    }
    result = 0;
    goto cleanup;
  }
  rep->llvm_profdata_available =
      resolve_tool(options->llvm_profdata_path, "LLVM_PROFDATA",
                   "llvm-profdata", profdata_path, sizeof(profdata_path));
  rep->llvm_bolt_available =
      resolve_bolt_tool(options->llvm_bolt_path, bolt_path, sizeof(bolt_path));
  if (rep->llvm_bolt_available) {
    snprintf(rep->bolt_tool, sizeof(rep->bolt_tool), "%s", bolt_path);
  } else {
    rep->bolt_tool[0] = '\0';
    if (options->bolt) {
      snprintf(rep->bolt_detail, sizeof(rep->bolt_detail), "%s", "not_found");
    }
  }

  /* AArch64 cross-links use lld when available (clang's `--ld-path=`). The
   * x86-64 path never resolves or passes a linker, preserving its exact argv
   * and deterministic output. */
  char lld_path[LANG_LLVM_TOOL_PATH_MAX];
  const char *aarch64_lld = NULL;
  if (options->target == LANG_LLVM_TARGET_AARCH64) {
    int lrc = resolve_lld(options, lld_path, sizeof(lld_path));
    if (lrc < 0) {
      result = 1;
      goto cleanup;
    }
    if (lrc > 0) {
      aarch64_lld = lld_path;
    } else {
      fprintf(stderr,
              "lang: warning: no AArch64 linker (ld.lld/lld) found and "
              "%s/--lld was not set; relying on clang's default cross "
              "linker\n",
              LANG_LLVM_LLD_ENV);
    }
  }

  /* The LLVM backend declares the shared runtime ABI v5 helpers; assemble
   * src/runtime/librt_x64.S (or librt_arm64.S for AArch64) once and link it
   * into every executable build. */
  char runtime_src[LANG_LLVM_TOOL_PATH_MAX];
  if (!resolve_runtime_source(options, runtime_src, sizeof(runtime_src))) {
    result = 1;
    goto cleanup;
  }
  char wrapper_src[LANG_LLVM_TOOL_PATH_MAX];
  wrapper_src[0] = '\0';
  if (options->target == LANG_LLVM_TARGET_X86_64) {
    int crc = write_runtime_wrapper_file(ctx.workdir, wrapper_src,
                                         sizeof(wrapper_src));
    if (crc != 0) {
      fprintf(stderr,
              "lang: error: failed to prepare Lang runtime wrapper source\n");
      result = crc;
      goto cleanup;
    }
  }
  int arc = assemble_asm(clang_path, runtime_src, ctx.librt_obj,
                         options->target, options->sysroot, options->verbose,
                         rep,
                         wrapper_src[0] != '\0' ? wrapper_src : NULL);
  if (arc != 0) {
    fprintf(stderr, "lang: error: failed to assemble Lang runtime '%s'\n",
            runtime_src);
    result = arc;
    goto cleanup;
  }
  if (options->target == LANG_LLVM_TARGET_AARCH64 &&
      options->output_kind != LANG_LLVM_OUTPUT_SHARED) {
    int src = write_arm64_startup_file(ctx.arm64_start_src);
    if (src != 0) {
      result = src;
      goto cleanup;
    }
    int sarc = assemble_asm(clang_path, ctx.arm64_start_src,
                            ctx.arm64_start_obj, options->target,
                            options->sysroot, options->verbose, rep, NULL);
    if (sarc != 0) {
      fprintf(stderr,
              "lang: error: failed to assemble AArch64 startup '%s'\n",
              ctx.arm64_start_src);
      result = sarc;
      goto cleanup;
    }
  }

  /* Profile availability checks and explicit fallback statuses. */
  int want_autofdo = 0;
  const char *autofdo_path = options->autofdo_profile_path;
  if (autofdo_path != NULL && autofdo_path[0] != '\0') {
    if (is_regular_readable(autofdo_path) && is_nonempty_file(autofdo_path)) {
      want_autofdo = 1;
    } else {
      fprintf(stderr,
              "lang: warning: AutoFDO sample profile '%s' is missing, "
              "unreadable, or empty; skipping AutoFDO\n",
              autofdo_path);
      snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
               "profile_unavailable");
    }
  }
  int want_pgo_use = 0;
  if (options->pgo_mode == LANG_LLVM_PGO_USE) {
    if (is_regular_readable(options->pgo_profile_path) &&
        is_nonempty_file(options->pgo_profile_path)) {
      want_pgo_use = 1;
    } else {
      fprintf(stderr,
              "lang: warning: PGO profile '%s' is missing, unreadable, or "
              "empty; falling back to a non-PGO build\n",
              options->pgo_profile_path);
      rep->pgo = LANG_LLVM_STAGE_FALLBACK;
      snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
               "profile_unavailable");
    }
  }
  char merged_pgo_path[LANG_LLVM_PIPELINE_WORK_DIR_MAX + 32];
  const char *pgo_use_path = options->pgo_profile_path;
  if (options->pgo_mode == LANG_LLVM_PGO_USE &&
      options->pgo_extra_profile_count > 0 && want_pgo_use) {
    int extras_ok = 1;
    for (int i = 0; i < options->pgo_extra_profile_count; i++) {
      const char *ep = options->pgo_extra_profiles[i];
      if (ep == NULL || ep[0] == '\0' || !is_regular_readable(ep) ||
          !is_nonempty_file(ep)) {
        extras_ok = 0;
        break;
      }
    }
    if (!extras_ok) {
      fprintf(stderr,
              "lang: warning: one or more extra PGO profiles are missing, "
              "unreadable, or empty; falling back without PGO\n");
      want_pgo_use = 0;
      rep->pgo = LANG_LLVM_STAGE_FALLBACK;
      snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
               "profile_unavailable");
    } else if (!rep->llvm_profdata_available) {
      fprintf(stderr,
              "lang: warning: llvm-profdata not found; cannot merge %d "
              "extra PGO profiles, using primary profile only\n",
              options->pgo_extra_profile_count);
    } else if (merge_pgo_profiles(
                   ctx.workdir, profdata_path, options->pgo_profile_path,
                   options->pgo_extra_profiles,
                   options->pgo_extra_profile_count, merged_pgo_path,
                   sizeof(merged_pgo_path), options->verbose) != 0) {
      fprintf(stderr,
              "lang: warning: failed to merge PGO profiles; falling back "
              "without PGO\n");
      want_pgo_use = 0;
      rep->pgo = LANG_LLVM_STAGE_FALLBACK;
      snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
               "profile_rejected");
    } else {
      pgo_use_path = merged_pgo_path;
    }
  }
  int pgo_generate = options->pgo_mode == LANG_LLVM_PGO_GENERATE;

  /* Compile and link with clang, retrying without optional optimization
   * stages if a stage fails (LTO plugin missing, incompatible profile, ...). */
  int use_lto = options->lto ? 1 : 0;
  int use_pgo_use = want_pgo_use;
  int use_autofdo = want_autofdo;
  int build_rc = 1;
  for (;;) {
    (void)unlink(ctx.link_out);
    if (ctx.link_input_count > 0) {
      int compile_rc = 0;
      for (size_t i = 0; i < ctx.link_input_count; i++) {
        if (ctx.owned_objs == NULL || ctx.owned_objs[i] == NULL) {
          continue;
        }
        const char *compile_ll =
            ctx.link_is_source != NULL && ctx.link_is_source[i]
                ? ctx.link_ll_paths[i]
                : link_inputs[i];
        compile_rc = compile_ir_input_object(
            clang_path, compile_ll, ctx.owned_objs[i], options->target,
            options->sysroot, options->opt_level, seed, use_lto, pgo_generate,
            use_pgo_use ? pgo_use_path : NULL,
            use_autofdo ? autofdo_path : NULL, options->verbose,
            options->output_kind == LANG_LLVM_OUTPUT_SHARED, rep);
        if (compile_rc != 0) {
          break;
        }
      }
      if (compile_rc != 0) {
        build_rc = compile_rc;
      } else {
        build_rc = invoke_clang_inputs(
            clang_path, ctx.link_inputs, ctx.link_input_count, ctx.librt_obj,
            ctx.arm64_start_obj, ctx.link_out, options->target, aarch64_lld,
            options->sysroot, options->opt_level, seed, use_lto, pgo_generate,
            use_pgo_use ? pgo_use_path : NULL,
            use_autofdo ? autofdo_path : NULL, options->verbose,
            options->output_kind == LANG_LLVM_OUTPUT_SHARED, rep);
      }
    } else {
      build_rc = invoke_clang(clang_path, ctx.ll_path, ctx.librt_obj,
                              ctx.arm64_start_obj, ctx.link_out,
                              options->target, aarch64_lld, options->sysroot,
                              options->opt_level, seed, use_lto, pgo_generate,
                              use_pgo_use ? pgo_use_path : NULL,
                              use_autofdo ? autofdo_path : NULL,
                              options->verbose,
                              options->output_kind == LANG_LLVM_OUTPUT_SHARED,
                              rep);
    }
    if (build_rc == 0 || build_rc != 1) {
      break;
    }
    if (use_autofdo) {
      fprintf(stderr,
              "lang: warning: clang failed with AutoFDO enabled; "
              "retrying without AutoFDO\n");
      use_autofdo = 0;
      continue;
    }
    if (use_pgo_use) {
      fprintf(stderr,
              "lang: warning: clang failed with PGO profile; "
              "retrying without PGO\n");
      use_pgo_use = 0;
      continue;
    }
    if (use_lto) {
      fprintf(stderr,
              "lang: warning: clang LTO link failed; "
              "retrying without LTO\n");
      use_lto = 0;
      continue;
    }
    break;
  }
  if (build_rc != 0) {
    if (options->lto) {
      rep->lto = LANG_LLVM_STAGE_FAILED;
    }
    if (want_autofdo) {
      rep->autofdo = LANG_LLVM_STAGE_FAILED;
      snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
               "failed");
    }
    if (want_pgo_use || pgo_generate) {
      rep->pgo = LANG_LLVM_STAGE_FAILED;
      snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s", "failed");
    }
    fprintf(stderr, "lang: error: clang failed to build '%s'\n", out_path);
    result = 1;
    goto cleanup;
  }
  rep->lto = options->lto != 0
                 ? (use_lto ? LANG_LLVM_STAGE_USED : LANG_LLVM_STAGE_FALLBACK)
                 : LANG_LLVM_STAGE_SKIPPED;
  if (want_autofdo) {
    rep->autofdo = use_autofdo ? LANG_LLVM_STAGE_USED
                               : LANG_LLVM_STAGE_FALLBACK;
    snprintf(rep->autofdo_detail, sizeof(rep->autofdo_detail), "%s",
             use_autofdo ? "profile_used" : "profile_rejected");
  }
  if (want_pgo_use) {
    rep->pgo = use_pgo_use ? LANG_LLVM_STAGE_USED : LANG_LLVM_STAGE_FALLBACK;
    snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
             use_pgo_use ? "profile_used" : "profile_rejected");
  }

  /* PGO generation: train the instrumented binary N times (distinct raw
   * paths) and merge all raw profiles with llvm-profdata when available. */
  if (pgo_generate) {
    rep->pgo_instrumented = 1;
    if (!options->pgo_train) {
      rep->pgo = LANG_LLVM_STAGE_USED;
      snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
               "instrumented");
    } else {
      int runs = options->pgo_runs;
      int auto_raw = (options->pgo_raw_profile_path == NULL ||
                      options->pgo_raw_profile_path[0] == '\0');
      const char *raw_base = auto_raw ? NULL : options->pgo_raw_profile_path;
      char *auto_base = NULL;
      if (auto_raw) {
        auto_base = concat_strings(options->pgo_profile_path, ".raw");
        if (auto_base == NULL) {
          fprintf(stderr, "lang: error: out of memory\n");
          result = 2;
          goto cleanup;
        }
        raw_base = auto_base;
      }
      ctx.pgo_raw_paths =
          (char **)calloc((size_t)runs, sizeof(char *));
      ctx.pgo_raw_auto = (int *)calloc((size_t)runs, sizeof(int));
      if (ctx.pgo_raw_paths == NULL || ctx.pgo_raw_auto == NULL) {
        free(auto_base);
        fprintf(stderr, "lang: error: out of memory\n");
        result = 2;
        goto cleanup;
      }
      ctx.pgo_raw_count = runs;
      int path_oom = 0;
      for (int i = 0; i < runs; i++) {
        char *path = NULL;
        if (runs == 1) {
          size_t len = strlen(raw_base);
          path = (char *)malloc(len + 1u);
          if (path != NULL) {
            memcpy(path, raw_base, len + 1u);
          }
        } else {
          char suffix[32];
          int sn = snprintf(suffix, sizeof(suffix), ".%d", i);
          if (sn <= 0 || (size_t)sn >= sizeof(suffix)) {
            path_oom = 1;
            break;
          }
          path = concat_strings(raw_base, suffix);
        }
        if (path == NULL) {
          path_oom = 1;
          break;
        }
        ctx.pgo_raw_paths[i] = path;
        ctx.pgo_raw_auto[i] = auto_raw ? 1 : 0;
      }
      free(auto_base);
      auto_base = NULL;
      if (path_oom) {
        fprintf(stderr, "lang: error: out of memory\n");
        result = 2;
        goto cleanup;
      }
      for (int i = 0; i < options->train_argc; i++) {
        if (options->train_argv == NULL || options->train_argv[i] == NULL) {
          fprintf(stderr, "lang: error: invalid PGO training arguments\n");
          result = 2;
          goto cleanup;
        }
      }
      char qemu_path[LANG_LLVM_TOOL_PATH_MAX];
      qemu_path[0] = '\0';
      if (options->target == LANG_LLVM_TARGET_AARCH64 &&
          !resolve_qemu(qemu_path, sizeof(qemu_path))) {
        fprintf(stderr,
                "lang: error: AArch64 PGO training requires "
                "qemu-aarch64-static or qemu-aarch64 (set QEMU to override)\n");
        ctx_unlink_raw_paths(&ctx, 0);
        rep->pgo = LANG_LLVM_STAGE_FAILED;
        result = 1;
        goto cleanup;
      }
      for (int run_index = 0; run_index < runs; run_index++) {
        const char *raw_path = ctx.pgo_raw_paths[run_index];
        (void)unlink(raw_path);
        LangArgv train;
        argv_init(&train);
        if (options->target == LANG_LLVM_TARGET_AARCH64) {
          argv_add(&train, qemu_path);
        }
        argv_add(&train, ctx.link_out);
        for (int i = 0; i < options->train_argc; i++) {
          argv_add(&train, options->train_argv[i]);
        }
        int trc = run_process(&train, "LLVM_PROFILE_FILE", raw_path,
                              options->verbose, 1);
        argv_free(&train);
        if (trc != 0) {
          fprintf(stderr, "lang: error: PGO training run %d/%d failed\n",
                  run_index + 1, runs);
          ctx_unlink_raw_paths(&ctx, 0);
          rep->pgo = LANG_LLVM_STAGE_FAILED;
          snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s", "failed");
          result = 1;
          goto cleanup;
        }
        rep->pgo_runs++;
        if (!is_nonempty_file(raw_path)) {
          fprintf(stderr,
                  "lang: error: PGO training run %d/%d produced no raw "
                  "profile '%s'\n",
                  run_index + 1, runs, raw_path);
          ctx_unlink_raw_paths(&ctx, 0);
          rep->pgo = LANG_LLVM_STAGE_FAILED;
          snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s", "failed");
          result = 1;
          goto cleanup;
        }
        rep->pgo_trained_raws++;
      }
      rep->pgo_trained = 1;
      if (!rep->llvm_profdata_available) {
        fprintf(stderr,
                "lang: warning: llvm-profdata not found; skipping profile "
                "merge (retained %d raw profile%s, starting at '%s')\n",
                rep->pgo_trained_raws,
                rep->pgo_trained_raws == 1 ? "" : "s",
                ctx.pgo_raw_paths[0]);
        rep->pgo = LANG_LLVM_STAGE_FALLBACK;
        rep->pgo_profile_written = 0;
        snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
                 "trained_no_profdata");
      } else {
        (void)unlink(options->pgo_profile_path);
        LangArgv merge;
        argv_init(&merge);
        argv_add(&merge, profdata_path);
        argv_add(&merge, "merge");
        argv_add(&merge, "-sparse");
        for (int i = 0; i < runs; i++) {
          argv_add(&merge, ctx.pgo_raw_paths[i]);
        }
        argv_add(&merge, "-o");
        argv_add(&merge, options->pgo_profile_path);
        int mrc = run_process(&merge, NULL, NULL, options->verbose, 0);
        argv_free(&merge);
        if (mrc != 0) {
          fprintf(stderr, "lang: error: llvm-profdata merge failed\n");
          (void)unlink(options->pgo_profile_path);
          ctx_unlink_raw_paths(&ctx, 0);
          rep->pgo = LANG_LLVM_STAGE_FAILED;
          snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s", "failed");
          result = 1;
          goto cleanup;
        }
        rep->pgo_profile_written = 1;
        rep->pgo = LANG_LLVM_STAGE_USED;
        snprintf(rep->pgo_detail, sizeof(rep->pgo_detail), "%s",
                 "profile_written");
        ctx_unlink_raw_paths(&ctx, 1);
      }
    }
  }

  /* BOLT post-link optimization, skipped or fallen back when unavailable. */
  const char *final_path = ctx.link_out;
  if (options->bolt) {
    if (!rep->llvm_bolt_available) {
      fprintf(stderr,
              "lang: warning: llvm-bolt not found; skipping BOLT\n");
      rep->bolt = LANG_LLVM_STAGE_SKIPPED;
      snprintf(rep->bolt_detail, sizeof(rep->bolt_detail), "%s",
               "not_found");
    } else {
      int profile_requested = options->bolt_profile_path != NULL &&
                              options->bolt_profile_path[0] != '\0';
      int profile_readable = 0;
      (void)unlink(ctx.bolt_out);
      LangArgv bolt;
      argv_init(&bolt);
      argv_add(&bolt, bolt_path);
      argv_add(&bolt, ctx.link_out);
      argv_add(&bolt, "-o");
      argv_add(&bolt, ctx.bolt_out);
      argv_add(&bolt, "-reorder-blocks=ext-tsp");
      argv_add(&bolt, "-reorder-functions=hfsort");
      argv_add(&bolt, "-split-functions");
      if (profile_requested) {
        if (is_regular_readable(options->bolt_profile_path) &&
            is_nonempty_file(options->bolt_profile_path)) {
          argv_addf(&bolt, "-data=%s", options->bolt_profile_path);
          profile_readable = 1;
        } else {
          fprintf(stderr,
                  "lang: warning: BOLT profile '%s' is not readable; "
                  "running llvm-bolt without profile\n",
                  options->bolt_profile_path);
        }
      }
      int brc = run_process(&bolt, NULL, NULL, options->verbose, 0);
      argv_free(&bolt);
      if (brc == 0 && is_nonempty_file(ctx.bolt_out)) {
        final_path = ctx.bolt_out;
        rep->bolt = LANG_LLVM_STAGE_USED;
        rep->bolt_profile_used = profile_readable;
        snprintf(rep->bolt_detail, sizeof(rep->bolt_detail), "%s",
                 profile_readable || !profile_requested
                     ? "used"
                     : "used_without_profile");
      } else {
        fprintf(stderr,
                "lang: warning: llvm-bolt failed; falling back to the "
                "pre-BOLT executable\n");
        (void)unlink(ctx.bolt_out);
        rep->bolt = LANG_LLVM_STAGE_FALLBACK;
        rep->bolt_profile_used = 0;
        snprintf(rep->bolt_detail, sizeof(rep->bolt_detail), "%s",
                 "failed");
      }
    }
  }

  if (chmod(final_path, 0755) != 0) {
    fprintf(stderr, "lang: error: cannot chmod '%s': %s\n", final_path,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  if (rename(final_path, out_path) != 0) {
    fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  result = 0;

cleanup:
  if (lcache.active) {
    const char *artifact = "llvm-ir";
    switch (options->output_kind) {
    case LANG_LLVM_OUTPUT_EXECUTABLE:
      artifact = "llvm-executable";
      break;
    case LANG_LLVM_OUTPUT_OBJECT:
      artifact = "llvm-object";
      break;
    case LANG_LLVM_OUTPUT_ASSEMBLY:
      artifact = "llvm-assembly";
      break;
    case LANG_LLVM_OUTPUT_IR:
      artifact = "llvm-ir";
      break;
    case LANG_LLVM_OUTPUT_SHARED:
      artifact = "llvm-shared";
      break;
    }
    const char *unit = input_path;
    if (link_input_count > 0) {
      unit = link_inputs[0] != NULL ? link_inputs[0] : out_path;
    } else if (unit == NULL) {
      unit = out_path;
    } else if (lcache.prog != NULL) {
      const char *mp = lang_program_module_path(lcache.prog, 0);
      if (mp != NULL) {
        unit = mp;
      }
    }
    if (result == 0) {
      char *outbuf = NULL;
      size_t outlen = 0;
      if (read_whole_file(out_path, &outbuf, &outlen) == 0) {
        if (lcache.status != LANG_BUILD_CACHE_DISABLED &&
            lang_build_cache_is_enabled()) {
          (void)lang_build_cache_store(lcache.key, artifact, unit,
                                       (const uint8_t *)outbuf, outlen);
        }
        lang_build_cache_record(artifact, unit, lcache.prog, &lcache.opts,
                                lcache.key, lcache.status, outlen, 0);
      }
      free(outbuf);
    }
    llvm_cache_state_free(&lcache);
  }
  ctx_dispose(&ctx, options->keep_temps, rep);
  return result;
}

/* ---------------------------------------------------------------------- */
/* Public entry points                                                    */
/* ---------------------------------------------------------------------- */

int lang_llvm_pipeline_build_module(const LangIrModule *mod,
                                    const char *out_path,
                                    const LangLlvmPipelineOptions *options,
                                    LangLlvmPipelineReport *report) {
  if (mod == NULL) {
    fprintf(stderr, "lang: error: missing LLVM pipeline module\n");
    if (report != NULL) {
      lang_llvm_pipeline_report_init(report);
    }
    return 2;
  }
  return run_pipeline(mod, NULL, NULL, 0, out_path, options, report);
}

int lang_llvm_pipeline_build_path(const char *input_path, const char *out_path,
                                  const LangLlvmPipelineOptions *options,
                                  LangLlvmPipelineReport *report) {
  return run_pipeline(NULL, input_path, NULL, 0, out_path, options, report);
}

int lang_llvm_pipeline_link(const char *const *input_paths,
                            size_t input_count, const char *out_path,
                            const LangLlvmPipelineOptions *options,
                            LangLlvmPipelineReport *report) {
  if (input_paths == NULL || input_count == 0) {
    fprintf(stderr, "lang: error: missing LLVM link inputs\n");
    if (report != NULL) {
      lang_llvm_pipeline_report_init(report);
    }
    return 2;
  }
  return run_pipeline(NULL, NULL, input_paths, input_count, out_path, options,
                      report);
}

int lang_llvm_pipeline_build_multi(const char *const *input_paths,
                                   size_t input_count, const char *out_path,
                                   const LangLlvmPipelineOptions *options,
                                   LangLlvmPipelineReport *report) {
  return lang_llvm_pipeline_link(input_paths, input_count, out_path, options,
                                 report);
}

/* ---------------------------------------------------------------------- */
/* Report printing                                                        */
/* ---------------------------------------------------------------------- */

static void print_json_string(FILE *out, const char *text) {
  fputc('"', out);
  for (const char *p = text; *p != '\0'; p++) {
    unsigned char c = (unsigned char)*p;
    switch (c) {
    case '"':
      fputs("\\\"", out);
      break;
    case '\\':
      fputs("\\\\", out);
      break;
    case '\n':
      fputs("\\n", out);
      break;
    case '\r':
      fputs("\\r", out);
      break;
    case '\t':
      fputs("\\t", out);
      break;
    default:
      if (c < 0x20u) {
        fprintf(out, "\\u%04x", (unsigned int)c);
      } else {
        fputc((int)c, out);
      }
      break;
    }
  }
  fputc('"', out);
}

void lang_llvm_pipeline_report_print(FILE *out,
                                     const LangLlvmPipelineReport *report,
                                     int json) {
  if (out == NULL || report == NULL) {
    return;
  }
  if (json) {
    fputs("{\"schema_version\":1,\"target\":", out);
    print_json_string(out, lang_llvm_pipeline_target_name(report->target));
    fputs(",\"output\":", out);
    print_json_string(out, lang_llvm_pipeline_output_name(report->output_kind));
    fputs(",\"input\":", out);
    print_json_string(out, report->input_was_ir ? "ir" : "source");
    fputs(",\"lto\":", out);
    print_json_string(out,
                      lang_llvm_pipeline_stage_status_name(report->lto));
    fputs(",\"pgo\":", out);
    print_json_string(out,
                      lang_llvm_pipeline_stage_status_name(report->pgo));
    fputs(",\"autofdo\":", out);
    print_json_string(out,
                      lang_llvm_pipeline_stage_status_name(report->autofdo));
    fputs(",\"bolt\":", out);
    print_json_string(out,
                      lang_llvm_pipeline_stage_status_name(report->bolt));
    fprintf(out,
            ",\"pgo_instrumented\":%s,\"pgo_trained\":%s,"
            "\"pgo_profile_written\":%s,\"pgo_runs\":%d,"
            "\"pgo_trained_raws\":%d,\"clang_available\":%s,"
            "\"llvm_profdata_available\":%s,\"llvm_bolt_available\":%s,"
            "\"bolt_tool\":",
            report->pgo_instrumented ? "true" : "false",
            report->pgo_trained ? "true" : "false",
            report->pgo_profile_written ? "true" : "false",
            report->pgo_runs, report->pgo_trained_raws,
            report->clang_available ? "true" : "false",
            report->llvm_profdata_available ? "true" : "false",
            report->llvm_bolt_available ? "true" : "false");
    print_json_string(out, report->bolt_tool);
    fprintf(out, ",\"bolt_profile_used\":%s,\"bolt_detail\":",
            report->bolt_profile_used ? "true" : "false");
    print_json_string(out, report->bolt_detail);
    fputs(",\"pgo_detail\":", out);
    print_json_string(out, report->pgo_detail);
    fputs(",\"autofdo_detail\":", out);
    print_json_string(out, report->autofdo_detail);
    fprintf(out, ",\"clang_invocations\":%d,\"retained_work_dir\":",
            report->clang_invocations);
    print_json_string(out, report->retained_work_dir);
    fputs("}\n", out);
    return;
  }
  fprintf(out,
          "llvm-pipeline: target=%s output=%s input=%s lto=%s pgo=%s "
          "autofdo=%s bolt=%s "
          "pgo_instrumented=%d pgo_trained=%d pgo_profile_written=%d "
          "pgo_runs=%d pgo_trained_raws=%d "
          "clang=%s llvm-profdata=%s llvm-bolt=%s bolt_tool=%s "
          "bolt_profile_used=%d bolt_detail=%s pgo_detail=%s "
          "autofdo_detail=%s clang_invocations=%d",
          lang_llvm_pipeline_target_name(report->target),
          lang_llvm_pipeline_output_name(report->output_kind),
          report->input_was_ir ? "ir" : "source",
          lang_llvm_pipeline_stage_status_name(report->lto),
          lang_llvm_pipeline_stage_status_name(report->pgo),
          lang_llvm_pipeline_stage_status_name(report->autofdo),
          lang_llvm_pipeline_stage_status_name(report->bolt),
          report->pgo_instrumented, report->pgo_trained,
          report->pgo_profile_written, report->pgo_runs,
          report->pgo_trained_raws,
          report->clang_available ? "yes" : "no",
          report->llvm_profdata_available ? "yes" : "no",
          report->llvm_bolt_available ? "yes" : "no",
          report->bolt_tool[0] != '\0' ? report->bolt_tool : "-",
          report->bolt_profile_used,
          report->bolt_detail[0] != '\0' ? report->bolt_detail : "-",
          report->pgo_detail[0] != '\0' ? report->pgo_detail : "-",
          report->autofdo_detail[0] != '\0' ? report->autofdo_detail : "-",
          report->clang_invocations);
  if (report->retained_work_dir[0] != '\0') {
    fprintf(out, " retained_work_dir=%s", report->retained_work_dir);
  }
  fputc('\n', out);
}
