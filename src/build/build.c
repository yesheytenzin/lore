#define _POSIX_C_SOURCE 200809L

#include "build.h"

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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---------------------------------------------------------------------- */
/* Helpers                                                                */
/* ---------------------------------------------------------------------- */

static void print_diag(const LangDiag *diag, const char *src, size_t len,
                       int json) {
  if (json) {
    lang_diag_render_json(stdout, diag);
  } else {
    lang_diag_render_human(stderr, diag, src, len);
  }
}

static void print_issues(const LangIrIssueList *issues, const char *path,
                         int json) {
  FILE *out = json ? stdout : stderr;
  lang_ir_issues_print(out, issues, path, json);
}

static int read_whole_file(const char *path, char **out_buf,
                           size_t *out_len) {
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
    print_diag(&diag, NULL, 0, json);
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
  if (lang_program_load_source(path, src, src_len, &prog, &diag) != 0) {
    print_diag(&diag, src, src_len, json);
    free(src);
    return 1;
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
    print_diag(&oom, src, src_len, json);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    print_diag(&diag, src, src_len, json);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_module(mod, src, src_len, &irm, &issues) != 0) {
    print_issues(&issues, path, json);
    lang_ir_issues_free(&issues);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  lang_program_free(prog);
  free(src);
  lang_ir_module_set_source_path(irm, path);
  lang_ir_issues_init(&issues);
  if (lang_ir_verify_module(irm, &issues) != 0) {
    print_issues(&issues, path, json);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return 1;
  }
  if (opt_level >= 1) {
    if (lang_ir_optimize_module(irm, opt_level, &issues) != 0) {
      print_issues(&issues, path, json);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  if (min_size) {
    if (lang_ir_min_size_module(irm, NULL, &issues) != 0) {
      print_issues(&issues, path, json);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  lang_ir_issues_free(&issues);
  *out_ir = irm;
  return 0;
}

static int compile_to_ir(const char *path, int opt_level, int json,
                         LangIrModule **out_ir) {
  return compile_to_ir_opts(path, opt_level, json, 0, out_ir);
}

static int make_temp_path(const char *dir, const char *prefix, char **out) {
  size_t dlen = strlen(dir);
  size_t plen = strlen(prefix);
  size_t need = dlen + 1u + plen + 6u + 1u;
  char *tmpl = (char *)malloc(need);
  if (tmpl == NULL) {
    return -1;
  }
  snprintf(tmpl, need, "%s%s%sXXXXXX", dir,
           (dlen > 0 && dir[dlen - 1u] == '/') ? "" : "/", prefix);
  int fd = mkstemp(tmpl);
  if (fd < 0) {
    free(tmpl);
    return -1;
  }
  if (close(fd) != 0) {
    unlink(tmpl);
    free(tmpl);
    return -1;
  }
  *out = tmpl;
  return 0;
}

static int write_ir_llvm_to_file(const LangIrModule *irm,
                                 char *path, int opt_level, int json) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    fprintf(stderr, "lang: error: cannot create temp LLVM file: %s\n",
            strerror(errno));
    return 2;
  }
  FILE *f = fdopen(fd, "wb");
  if (f == NULL) {
    close(fd);
    unlink(path);
    fprintf(stderr, "lang: error: fdopen failed: %s\n", strerror(errno));
    return 2;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = lang_emit_llvm(irm, f, opt_level, &issues);
  if (erc != 0) {
    print_issues(&issues, path, json);
  }
  lang_ir_issues_free(&issues);
  if (fclose(f) != 0 && erc == 0) {
    fprintf(stderr, "lang: error: failed writing temp LLVM file: %s\n",
            strerror(errno));
    erc = 1;
  }
  if (erc != 0) {
    unlink(path);
    return 1;
  }
  return 0;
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
    return -1;
  }
  strcpy(*out_base, slash + 1);
  return 0;
}

static const char *temp_dir(void) {
  const char *t = getenv("TMPDIR");
  if (t != NULL && t[0] != '\0' && access(t, W_OK) == 0) {
    return t;
  }
  if (access("/tmp/opencode", W_OK) == 0) {
    return "/tmp/opencode";
  }
  return "/tmp";
}

/* Run cc on `c_path`, writing the executable to `out_tmp`. Returns 0 on
 * success, 1 on compiler failure or exec error. */
/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

int lang_emit_ir_file_opts(const char *path, int opt_level, int json,
                           int min_size) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  int erc = lang_ir_emit_text(irm, stdout);
  lang_ir_module_free(irm);
  if (erc != 0) {
    fprintf(stderr, "lang: error: failed to write IR\n");
    return 1;
  }
  return 0;
}

int lang_emit_ir_file_opt(const char *path, int opt_level, int json) {
  return lang_emit_ir_file_opts(path, opt_level, json, 0);
}

int lang_emit_ir_file(const char *path, int json) {
  return lang_emit_ir_file_opt(path, 1, json);
}

int lang_emit_llvm_file_opt(const char *path, int opt_level, int json) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir(path, opt_level, json, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = lang_emit_llvm(irm, stdout, opt_level, &issues);
  if (erc != 0) {
    print_issues(&issues, path, json);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}

static int run_clang_llvm(char *ll_path, char *out_tmp, int opt_level) {
  char *clang = getenv("CLANG");
  if (clang == NULL || clang[0] == '\0') {
    clang = "clang";
  }
  char opt[16];
  snprintf(opt, sizeof(opt), "-O%d", opt_level);
  char *argv[12];
  int n = 0;
  argv[n++] = clang;
  argv[n++] = "-x";
  argv[n++] = "ir";
  argv[n++] = opt;
  argv[n++] = "-Wno-override-module";
  argv[n++] = "-o";
  argv[n++] = out_tmp;
  argv[n++] = ll_path;
  argv[n] = NULL;
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "lang: error: fork failed: %s\n", strerror(errno));
    return 1;
  }
  if (pid == 0) {
    (void)setenv("LC_ALL", "C", 1);
    execvp(clang, argv);
    _exit(127);
  }
  int status = 0;
  for (;;) {
    pid_t w = waitpid(pid, &status, 0);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      fprintf(stderr, "lang: error: waitpid failed: %s\n",
              strerror(errno));
      return 1;
    }
    break;
  }
  if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
    return 0;
  }
  if (WIFEXITED(status) && WEXITSTATUS(status) == 127) {
    fprintf(stderr, "lang: error: LLVM toolchain '%s' could not be executed\n",
            clang);
  } else {
    fprintf(stderr,
            "lang: error: LLVM toolchain '%s' failed to compile generated IR\n",
            clang);
  }
  return 1;
}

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
  LangIrModule *irm = NULL;
  int rc = compile_to_ir(path, opt_level, json, &irm);
  if (rc != 0) {
    return rc;
  }
  char *ll_path = NULL;
  char *out_tmp = NULL;
  char *out_dir = NULL;
  char *out_base = NULL;
  int result = 1;
  if (make_temp_path(temp_dir(), "lang-ir-", &ll_path) != 0) {
    fprintf(stderr, "lang: error: cannot create temp LLVM file: %s\n",
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  result = write_ir_llvm_to_file(irm, ll_path, opt_level, json);
  if (result != 0) {
    goto cleanup;
  }
  if (split_out_path(out_path, &out_dir, &out_base) != 0) {
    fprintf(stderr, "lang: error: out of memory\n");
    result = 2;
    goto cleanup;
  }
  if (make_temp_path(out_dir, ".lang-out-", &out_tmp) != 0) {
    fprintf(stderr, "lang: error: cannot create temp output in '%s': %s\n",
            out_dir, strerror(errno));
    result = 2;
    goto cleanup;
  }
  (void)unlink(out_tmp);
  if (run_clang_llvm(ll_path, out_tmp, opt_level) != 0) {
    result = 1;
    goto cleanup;
  }
  if (rename(out_tmp, out_path) != 0) {
    fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  result = 0;

cleanup:
  if (ll_path != NULL) {
    (void)unlink(ll_path);
  }
  if (out_tmp != NULL) {
    (void)unlink(out_tmp);
  }
  free(ll_path);
  free(out_tmp);
  free(out_dir);
  free(out_base);
  lang_ir_module_free(irm);
  return result;
}

int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json) {
  return lang_build_direct_file(path, out_path, opt_level, json);
}

static int write_binary_buffer(const char *path, const uint8_t *buf,
                               size_t len) {
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    fprintf(stderr, "lang: error: cannot create '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  if (len > 0 && fwrite(buf, 1, len, f) != len) {
    fclose(f);
    unlink(path);
    fprintf(stderr, "lang: error: failed writing '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  if (fclose(f) != 0) {
    unlink(path);
    fprintf(stderr, "lang: error: failed closing '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  return 0;
}

int lang_emit_asm_file_opts(const char *path, int opt_level, int json,
                            int min_size) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = direct_x64_emit_asm(irm, stdout, &issues);
  if (erc != 0) {
    print_issues(&issues, path, json);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}

int lang_emit_asm_file_opt(const char *path, int opt_level, int json) {
  return lang_emit_asm_file_opts(path, opt_level, json, 0);
}

static int emit_direct_binary(const char *path, int opt_level, int json,
                              int want_obj, int min_size) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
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
  } else {
    erc = direct_x64_emit_executable(irm, &buf, &len, &issues);
  }
  if (erc != 0) {
    print_issues(&issues, path, json);
  } else if (len > 0 && fwrite(buf, 1, len, stdout) != len) {
    fprintf(stderr, "lang: error: failed to write output\n");
    erc = 1;
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}

int lang_emit_obj_file_opts(const char *path, int opt_level, int json,
                            int min_size) {
  return emit_direct_binary(path, opt_level, json, 1, min_size);
}

int lang_emit_elf_file_opts(const char *path, int opt_level, int json,
                            int min_size) {
  return emit_direct_binary(path, opt_level, json, 0, min_size);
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
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int erc = direct_x64_emit_executable(irm, &buf, &len, &issues);
  if (erc != 0) {
    print_issues(&issues, path, json);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  if (erc != 0) {
    direct_x64_free(buf);
    return 1;
  }
  char *out_dir = NULL;
  char *out_base = NULL;
  char *out_tmp = NULL;
  int result = 1;
  if (split_out_path(out_path, &out_dir, &out_base) != 0) {
    fprintf(stderr, "lang: error: out of memory\n");
    direct_x64_free(buf);
    return 2;
  }
  if (make_temp_path(out_dir, ".lang-out-", &out_tmp) != 0) {
    fprintf(stderr, "lang: error: cannot create temp output in '%s': %s\n",
            out_dir, strerror(errno));
    result = 2;
    goto cleanup;
  }
  (void)unlink(out_tmp);
  result = write_binary_buffer(out_tmp, buf, len);
  if (result != 0) {
    goto cleanup;
  }
  if (chmod(out_tmp, 0755) != 0) {
    fprintf(stderr, "lang: error: cannot chmod '%s': %s\n", out_tmp,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  if (rename(out_tmp, out_path) != 0) {
    fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  result = 0;
cleanup:
  if (out_tmp != NULL) {
    (void)unlink(out_tmp);
  }
  free(out_tmp);
  free(out_dir);
  free(out_base);
  direct_x64_free(buf);
  return result;
}

int lang_build_direct_file(const char *path, const char *out_path, int opt_level,
                           int json) {
  return lang_build_direct_file_ex(path, out_path, opt_level, json, 0);
}
int lang_emit_arm64_asm_file_opts(const char *path, int opt_level, int json,
                                  int min_size) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
  }
  LangIrModule *irm = NULL;
  int rc = compile_to_ir_opts(path, opt_level, json, min_size, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = direct_arm64_emit_asm(irm, stdout, &issues);
  if (erc != 0) {
    print_issues(&issues, path, json);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}

static int emit_arm64_binary(const char *path, int opt_level, int json,
                             int want_obj, int min_size) {
  if (opt_level < 0 || opt_level > 3) {
    fprintf(stderr, "lang: error: optimization level must be 0..3\n");
    return 2;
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
  if (erc != 0) {
    print_issues(&issues, path, json);
  } else if (len > 0 && fwrite(buf, 1, len, stdout) != len) {
    fprintf(stderr, "lang: error: failed to write output\n");
    erc = 1;
  }
  direct_arm64_free(buf);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}

int lang_emit_arm64_obj_file_opts(const char *path, int opt_level, int json,
                                  int min_size) {
  return emit_arm64_binary(path, opt_level, json, 1, min_size);
}

int lang_emit_arm64_elf_file_opts(const char *path, int opt_level, int json,
                                  int min_size) {
  return emit_arm64_binary(path, opt_level, json, 0, min_size);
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
  if (erc != 0) {
    print_issues(&issues, path, json);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  if (erc != 0) {
    direct_arm64_free(buf);
    return 1;
  }
  char *out_dir = NULL;
  char *out_base = NULL;
  char *out_tmp = NULL;
  int result = 1;
  if (split_out_path(out_path, &out_dir, &out_base) != 0) {
    direct_arm64_free(buf);
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  if (make_temp_path(out_dir, ".lang-out-", &out_tmp) != 0) {
    fprintf(stderr, "lang: error: cannot create temp output in '%s': %s\n",
            out_dir, strerror(errno));
    result = 2;
    goto cleanup;
  }
  (void)unlink(out_tmp);
  result = write_binary_buffer(out_tmp, buf, len);
  if (result != 0) {
    goto cleanup;
  }
  if (chmod(out_tmp, 0755) != 0) {
    fprintf(stderr, "lang: error: cannot chmod '%s': %s\n", out_tmp,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  if (rename(out_tmp, out_path) != 0) {
    fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  result = 0;
cleanup:
  if (out_tmp != NULL) {
    (void)unlink(out_tmp);
  }
  free(out_tmp);
  free(out_dir);
  free(out_base);
  direct_arm64_free(buf);
  return result;
}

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
  if (erc != 0) {
    print_issues(&issues, path, json);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  if (erc != 0) {
    fast_dev_free(buf);
    return 1;
  }
  char *out_dir = NULL;
  char *out_base = NULL;
  char *out_tmp = NULL;
  int result = 1;
  if (split_out_path(out_path, &out_dir, &out_base) != 0) {
    fast_dev_free(buf);
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  if (make_temp_path(out_dir, ".lang-out-", &out_tmp) != 0) {
    fprintf(stderr, "lang: error: cannot create temp output in '%s': %s\n",
            out_dir, strerror(errno));
    result = 2;
    goto cleanup;
  }
  (void)unlink(out_tmp);
  result = write_binary_buffer(out_tmp, buf, len);
  if (result != 0) {
    goto cleanup;
  }
  if (chmod(out_tmp, 0755) != 0) {
    fprintf(stderr, "lang: error: cannot chmod '%s': %s\n", out_tmp,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  if (rename(out_tmp, out_path) != 0) {
    fprintf(stderr, "lang: error: cannot install '%s': %s\n", out_path,
            strerror(errno));
    result = 2;
    goto cleanup;
  }
  result = 0;
cleanup:
  if (out_tmp != NULL) {
    (void)unlink(out_tmp);
  }
  free(out_tmp);
  free(out_dir);
  free(out_base);
  fast_dev_free(buf);
  return result;
}



int lang_run_native_file(const char *path, int json) {
  char *tmp_out = NULL;
  if (make_temp_path(temp_dir(), "lang-run-", &tmp_out) != 0) {
    fprintf(stderr, "lang: error: cannot create temp path: %s\n",
            strerror(errno));
    return 2;
  }
  (void)unlink(tmp_out);
  int brc = lang_build_file(path, tmp_out, 0, json);
  if (brc != 0) {
    (void)unlink(tmp_out);
    free(tmp_out);
    return brc;
  }
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "lang: error: fork failed: %s\n", strerror(errno));
    (void)unlink(tmp_out);
    free(tmp_out);
    return 2;
  }
  if (pid == 0) {
    char *argv[2];
    argv[0] = tmp_out;
    argv[1] = NULL;
    execv(tmp_out, argv);
    _exit(127);
  }
  int status = 0;
  int rc = 1;
  for (;;) {
    pid_t w = waitpid(pid, &status, 0);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      rc = 2;
      break;
    }
    break;
  }
  if (rc != 1) {
    /* waitpid failure */
  } else if (WIFEXITED(status)) {
    rc = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    rc = 128 + WTERMSIG(status);
  } else {
    rc = 1;
  }
  (void)unlink(tmp_out);
  free(tmp_out);
  return rc;
}
