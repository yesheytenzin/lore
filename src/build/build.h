#ifndef LANG_BUILD_BUILD_H
#define LANG_BUILD_BUILD_H

#include <stddef.h>

/* Public build/emit/run API. All functions return 0 on success, 1 on a
 * compile/verify/build failure, and 2 on usage or I/O errors. */
/* Write the shared-runtime adapter wrapper assembly (direct/fast ABI shims
 * plus concurrency/Box helpers) to `path`. Returns 0 on success. */
int lang_runtime_write_wrapper_source(int arm64, const char *path);

/* Build cache controls (see docs/build.md). The cache stores deterministic
 * per-module/object/executable artifacts keyed by module content+interface
 * hashes, build options, and compiler version. `--no-cache` maps to
 * lang_build_set_cache_enabled(0); cache failures are loud warnings that
 * rebuild safely rather than reusing stale artifacts. */
void lang_build_set_cache_dir(const char *dir);
void lang_build_set_cache_enabled(int enabled);
int lang_build_cache_is_enabled(void);
void lang_build_cache_reset_receipts(void);
int lang_build_cache_write_report(const char *path, int ok, unsigned jobs);

/* Link a multi-input executable build for the raw native backends
 * (backend ids: 0 direct x86-64, 1 fast x86-64, 2 direct arm64,
 * 3 fast arm64). Lang source inputs (`.lore`/non-ELF/ar files) are compiled
 * to cached relocatable objects concurrently on the `--jobs` pool when
 * jobs > 1; object/archive/shared inputs are passed to the built-in linker
 * in input order. Output bytes are identical for any job count. */
int lang_build_link_multi_files(const char *const *inputs, size_t n_inputs,
                                const char *out_path, int backend,
                                int opt_level, int json, int min_size);

int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json);
/* Configure frontend module parse workers for subsequent build/emit calls
 * (1 = sequential, default; >1 parses imported modules in parallel waves).
 * Parsed output is byte-identical for any job count. */
void lang_build_set_jobs(unsigned jobs);
unsigned lang_build_jobs(void);
/* Configure an optional deterministic IR execution profile for subsequent
 * build/emit calls. Pass NULL to clear. The path is copied. */
void lang_build_set_ir_profile(const char *path);
/* Configure runtime block-counter instrumentation for subsequent executable
 * build calls (embedded profile output path; copied). Pass NULL to clear. */
void lang_build_set_profile_out(const char *path);
const char *lang_build_profile_out(void);
/* Returns 1 when `a` and `b` name the same file (identical path strings,
 * identical stat() device/inode, or identical canonical path, including
 * symlinked parents). Returns 0 otherwise. Used to refuse overwriting the
 * source file with build/emit output. */
int lang_paths_refer_to_same_file(const char *a, const char *b);
/* Explicit optimization-level emit helpers. opt_level <= 0 disables the IR
 * optimizer (-O0); opt_level >= 1 runs verified per-function passes.
 *
 * The plain emit functions write to stdout and verify that stdout was
 * flushed successfully. The `_path` variants take an optional output path:
 * NULL writes to stdout, non-NULL installs the emitted content atomically
 * (mkstemp in the destination directory, write through the fd, fchmod,
 * fsync, rename, fsync parent directory). Text modes are created 0644,
 * relocatable objects 0644, and ELF executables 0755. `out_path` must not
 * refer to the input file. */
int lang_emit_ir_file_opt(const char *path, int opt_level, int json);
int lang_emit_ir_file_opts(const char *path, int opt_level, int json,
                           int min_size);
int lang_emit_ir_file_opts_path(const char *path, int opt_level, int json,
                                int min_size, const char *out_path);
int lang_emit_ir_json_file_opts_path(const char *path, int opt_level,
                                     int json, int min_size,
                                     const char *out_path);
int lang_emit_c_header_file_opts_path(const char *path, int json,
                                      const char *out_path);
int lang_emit_llvm_file_opt(const char *path, int opt_level, int json);
int lang_emit_llvm_file_opts(const char *path, int opt_level, int json,
                             int min_size);
int lang_emit_llvm_file_opts_path(const char *path, int opt_level, int json,
                                  int min_size, const char *out_path);
int lang_build_llvm_file(const char *path, const char *out_path, int opt_level,
                         int json);
int lang_emit_pie_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path,
                                 int backend);
/* Runtime linkage mode for executable builds of the direct x86-64, AArch64
 * and fast backends.  LANG_RUNTIME_INLINE (0) keeps the default self-contained
 * inline syscall helpers and emits the standalone output unchanged.
 * LANG_RUNTIME_SHARED (1) suppresses those helpers and routes equivalent
 * call sites directly to the shared ABI v6 lang_rt_* surface, assembles the
 * target shared librt (src/runtime/librt_x64.S or librt_arm64.S) to a
 * fixed-name object, links it plus a fixed-name adapter (only the
 * descriptor<->LangStr string-concat shim) into the executable through the
 * built-in ELF linker (including the built-in AArch64 static executable
 * linker, so no external ld/lld is needed) and exposes all 145 runtime
 * symbols.  Assembler selection probes GNU, clang and cross/gcc drivers in
 * order (LANG_RUNTIME_AS overrides). */
#define LANG_RUNTIME_INLINE 0
#define LANG_RUNTIME_SHARED 1
int lang_build_direct_file_runtime(const char *path, const char *out_path,
                                   int opt_level, int json, int min_size,
                                   int runtime_mode);
int lang_build_arm64_file_runtime(const char *path, const char *out_path,
                                  int opt_level, int json, int min_size,
                                  int runtime_mode);
/* Fast x86-64 executables.  Nonzero `min_size` runs the IR min-size pass and,
 * for inline-runtime executables (including the elf emit variant below),
 * writes the compact image: no section table, symbols or DWARF/unwind data.
 * Shared-runtime builds are linked and keep the linker's layout. */
int lang_build_fast_file_runtime(const char *path, const char *out_path,
                                 int opt_level, int json, int min_size,
                                 int runtime_mode);
int lang_build_fast_file(const char *path, const char *out_path, int opt_level,
                         int json, int min_size);
int lang_emit_fast_asm_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path);
int lang_emit_fast_obj_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path);
int lang_emit_fast_elf_file_opts_path(const char *path, int opt_level,
                                      int json, int min_size,
                                      const char *out_path);
int lang_emit_arm64_asm_file_opts(const char *path, int opt_level, int json,
                                  int min_size);
int lang_emit_arm64_asm_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path);
int lang_emit_arm64_obj_file_opts(const char *path, int opt_level, int json,
                                  int min_size);
int lang_emit_arm64_obj_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path);
int lang_emit_arm64_elf_file_opts(const char *path, int opt_level, int json,
                                  int min_size);
int lang_emit_arm64_elf_file_opts_path(const char *path, int opt_level,
                                       int json, int min_size,
                                       const char *out_path);
int lang_build_arm64_file(const char *path, const char *out_path, int opt_level,
                          int json, int min_size);
/* Direct RV64I backend (bounded proven subset; see docs/riscv64-direct.md). */
int lang_emit_riscv64_asm_file_opts_path(const char *path, int opt_level,
                                         int json, int min_size,
                                         const char *out_path);
int lang_emit_riscv64_obj_file_opts_path(const char *path, int opt_level,
                                         int json, int min_size,
                                         const char *out_path);
int lang_emit_riscv64_elf_file_opts_path(const char *path, int opt_level,
                                         int json, int min_size,
                                         const char *out_path);
int lang_build_riscv64_file_runtime(const char *path, const char *out_path,
                                    int opt_level, int json, int min_size,
                                    int runtime_mode);
/* Verified Lean x86-64 backend (bounded scalar/string/call/stdio subset):
 * emits real ir-json through the normal frontend/IR pipeline, then invokes
 * scripts/lean-x64-backend.py (pinned Lean 4.10.0) to emit a static ELF64
 * executable without cc/as/ld.  Requires the Lean toolchain only when this
 * backend is explicitly selected; normal builds are unaffected. */
int lang_build_lean_x64_file_runtime(const char *path, const char *out_path,
                                     int opt_level, int json, int min_size,
                                     int runtime_mode);
int lang_build_fast_arm64_file_runtime(const char *path, const char *out_path,
                                       int opt_level, int json, int min_size,
                                       int runtime_mode);
int lang_emit_fast_arm64_asm_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path);
int lang_emit_fast_arm64_obj_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path);
int lang_emit_fast_arm64_elf_file_opts_path(const char *path, int opt_level,
                                            int json, int min_size,
                                            const char *out_path);
int lang_emit_asm_file_opt(const char *path, int opt_level, int json);
int lang_emit_obj_file_opt(const char *path, int opt_level, int json);
int lang_emit_elf_file_opt(const char *path, int opt_level, int json);
int lang_build_direct_file(const char *path, const char *out_path, int opt_level,
                           int json);
/* Same direct-backend entry points with the `--min-size` IR pass enabled. */
int lang_emit_asm_file_opts(const char *path, int opt_level, int json,
                            int min_size);
int lang_emit_asm_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path);
int lang_emit_obj_file_opts(const char *path, int opt_level, int json,
                            int min_size);
int lang_emit_obj_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path);
int lang_emit_elf_file_opts(const char *path, int opt_level, int json,
                            int min_size);
int lang_emit_elf_file_opts_path(const char *path, int opt_level, int json,
                                 int min_size, const char *out_path);
int lang_build_direct_file_ex(const char *path, const char *out_path,
                              int opt_level, int json, int min_size);
/* Legacy emit helpers kept for the CLI: they default to optimization level 1
 * so `lang build --emit=ir` shows optimized IR deterministically. */
int lang_emit_ir_file(const char *path, int json);
int lang_run_native_file(const char *path, int json);
/* Native execution of a source file with explicit program arguments
 * (argv[0] is the program name passed to the program, matching `lang run`).
 * Builds a temporary direct-backend executable and runs it; returns the
 * process exit code (101 for runtime traps) or a compile/usages status. */
int lang_run_native_file_args(const char *path, int json, int argc,
                              const char *const *argv);
/* Native execution of an in-memory source buffer (used by doc tests).
 * *out_exit_code receives the program exit code when non-NULL; when
 * out_stdout is non-NULL, program stdout is captured into a malloc'ed
 * NUL-terminated buffer owned by the caller. Returns the VM-compatible
 * status category (0 success, 1 compile/diagnostic, 2 usage, 101 trap). */
int lang_run_native_source(const char *path, const char *src, size_t len,
                           int *out_exit_code, char **out_stdout);

/* Compile and run one in-language `test` declaration from an already
 * loaded/checked module natively with the direct x86-64 backend.  Diagnostics
 * are printed to stderr.  Returns 0 when the test binary ran (*out_exit_code
 * receives its exit status: 0 pass, 1 fail, 101 trap), 1 on a lowering /
 * verification / codegen failure, and 2 on an I/O or usage error. */
struct LangModule;
int lang_run_native_test_item(const struct LangModule *mod, const char *path,
                              const char *src, size_t src_len,
                              size_t item_index, int json,
                              int *out_exit_code, char *out_trap_code,
                              size_t out_trap_cap, char *out_message,
                              size_t out_message_cap);

#endif /* LANG_BUILD_BUILD_H */
