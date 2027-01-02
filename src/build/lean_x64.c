/* Lean verified x86-64 backend CLI integration.
 *
 * `lang build --backend=lean-x64` emits real compiler ir-json with the normal
 * frontend/IR pipeline and hands it to `scripts/lean-x64-backend.py`, which
 * runs `proofs/lean/RealBackendX64.lean` with the pinned Lean toolchain to
 * emit a static ELF64 executable without cc/as/ld.  Normal builds never load
 * this path and do not require Lean or Python beyond the normal compiler. */
#include "build.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define LEAN_X64_PATH_MAX 4096

static int lean_x64_is_file(const char *path) {
  struct stat st;
  return path != NULL && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int lean_x64_join(char *out, size_t cap, const char *dir,
                         const char *rel) {
  int n = snprintf(out, cap, "%s/%s", dir, rel);
  return n > 0 && (size_t)n < cap;
}

static int lean_x64_find_in_ancestors(const char *start, char *script,
                                      size_t cap) {
  if (start == NULL || start[0] == '\0') {
    return 0;
  }
  size_t len = strlen(start);
  if (len + 1u > LEAN_X64_PATH_MAX) {
    return 0;
  }
  char dir[LEAN_X64_PATH_MAX];
  memcpy(dir, start, len + 1u);
  for (;;) {
    char candidate[LEAN_X64_PATH_MAX];
    char backend[LEAN_X64_PATH_MAX];
    if (lean_x64_join(candidate, sizeof(candidate), dir,
                      "scripts/lean-x64-backend.py") &&
        lean_x64_join(backend, sizeof(backend), dir,
                      "proofs/lean/RealBackendX64.lean") &&
        lean_x64_is_file(candidate) && lean_x64_is_file(backend)) {
      if (strlen(candidate) + 1u > cap) {
        return 0;
      }
      memcpy(script, candidate, strlen(candidate) + 1u);
      return 1;
    }
    char *slash = strrchr(dir, '/');
    if (slash == NULL) {
      return 0;
    }
    if (slash == dir) {
      slash[1] = '\0';
      continue;
    }
    *slash = '\0';
  }
}

static int lean_x64_find_script(char *script, size_t cap) {
  const char *env_root = getenv("LANG_REPO_ROOT");
  if (env_root != NULL && env_root[0] != '\0') {
    char candidate[LEAN_X64_PATH_MAX];
    if (lean_x64_join(candidate, sizeof(candidate), env_root,
                      "scripts/lean-x64-backend.py") &&
        lean_x64_is_file(candidate)) {
      if (strlen(candidate) + 1u > cap) {
        return 0;
      }
      memcpy(script, candidate, strlen(candidate) + 1u);
      return 1;
    }
    return 0;
  }
  char exe[LEAN_X64_PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
  if (n > 0) {
    exe[(size_t)n] = '\0';
    char *slash = strrchr(exe, '/');
    if (slash != NULL) {
      if (slash == exe) {
        slash[1] = '\0';
      } else {
        *slash = '\0';
      }
      if (lean_x64_find_in_ancestors(exe, script, cap)) {
        return 1;
      }
    }
  }
  char cwd[LEAN_X64_PATH_MAX];
  if (getcwd(cwd, sizeof(cwd)) != NULL) {
    if (lean_x64_find_in_ancestors(cwd, script, cap)) {
      return 1;
    }
  }
  return 0;
}

static int lean_x64_wait_status(int status) {
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  return 1;
}

int lang_build_lean_x64_file_runtime(const char *path, const char *out_path,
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
  if (runtime_mode == LANG_RUNTIME_SHARED) {
    fprintf(stderr,
            "lang: error: --runtime=shared is not supported with "
            "--backend=lean-x64 (the Lean backend emits a self-contained "
            "syscall-only ELF64 executable)\n");
    return 2;
  }
  if (runtime_mode != LANG_RUNTIME_INLINE) {
    fprintf(stderr, "lang: error: unknown runtime mode %d\n", runtime_mode);
    return 2;
  }
  if (lang_paths_refer_to_same_file(path, out_path)) {
    fprintf(stderr,
            "lang: error: output path refers to the input file: %s\n",
            out_path);
    return 2;
  }

  char script[LEAN_X64_PATH_MAX];
  if (!lean_x64_find_script(script, sizeof(script))) {
    fprintf(stderr,
            "lang: error: --backend=lean-x64 cannot locate "
            "scripts/lean-x64-backend.py; run from a Lore checkout or set "
            "LANG_REPO_ROOT to the repository root\n");
    return 2;
  }
  const char *python = getenv("LANG_PYTHON");
  if (python == NULL || python[0] == '\0') {
    python = getenv("PYTHON");
  }
  if (python == NULL || python[0] == '\0') {
    python = "python3";
  }

  char ir_path[] = "/tmp/lore-lean-x64-ir-XXXXXX";
  int fd = mkstemp(ir_path);
  if (fd < 0) {
    fprintf(stderr,
            "lang: error: --backend=lean-x64 cannot create temporary ir-json "
            "file: %s\n", strerror(errno));
    return 2;
  }
  (void)close(fd);
  (void)unlink(ir_path);

  int rc = lang_emit_ir_json_file_opts_path(path, opt_level, json, min_size,
                                             ir_path);
  if (rc != 0) {
    (void)unlink(ir_path);
    return rc;
  }

  char *python_arg = strdup(python);
  char *out_arg = strdup(out_path);
  if (python_arg == NULL || out_arg == NULL) {
    free(python_arg);
    free(out_arg);
    fprintf(stderr, "lang: error: out of memory\n");
    (void)unlink(ir_path);
    return 2;
  }
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "lang: error: --backend=lean-x64 fork failed: %s\n",
            strerror(errno));
    free(python_arg);
    free(out_arg);
    (void)unlink(ir_path);
    return 2;
  }
  if (pid == 0) {
    char *const argv[] = {
        python_arg,
        script,
        "--ir-json",
        ir_path,
        "-o",
        out_arg,
        NULL,
    };
    execvp(python_arg, argv);
    fprintf(stderr,
            "lang: error: --backend=lean-x64 cannot execute Python '%s': %s\n",
            python_arg, strerror(errno));
    _exit(127);
  }
  free(python_arg);
  free(out_arg);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno == EINTR) {
      continue;
    }
    fprintf(stderr, "lang: error: --backend=lean-x64 wait failed: %s\n",
            strerror(errno));
    (void)unlink(ir_path);
    return 2;
  }
  (void)unlink(ir_path);
  int child = lean_x64_wait_status(status);
  if (child == 0) {
    return 0;
  }
  if (child == 2 || child == 127) {
    if (child == 127) {
      fprintf(stderr,
              "lang: error: --backend=lean-x64 requires Python 3 and the "
              "pinned Lean 4.10.0 toolchain; see docs/lean-verification.md\n");
    }
    return 2;
  }
  if (child == 3) {
    /* Valid IR outside the bounded verified subset: callers decide between
     * fail-closed rejection (default) or an explicitly requested fallback. */
    return 3;
  }
  /* Script exit 1 (invalid IR/Lean failure) is a compile/backend failure. */
  return 1;
}
