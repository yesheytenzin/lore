#ifndef LANG_BUILD_BUILD_H
#define LANG_BUILD_BUILD_H

#include <stddef.h>

/* Public build/emit/run API. All functions return 0 on success, 1 on a
 * compile/verify/build failure, and 2 on usage or I/O errors. */
/* Write the shared-runtime adapter wrapper assembly (direct/fast ABI shims
 * plus concurrency/Box helpers) to `path`. Returns 0 on success. */
int lang_runtime_write_wrapper_source(int arm64, const char *path);

int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json);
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
int lang_emit_llvm_file_opt(const char *path, int opt_level, int json);
int lang_emit_llvm_file_opts(const char *path, int opt_level, int json,
                             int min_size);
int lang_emit_llvm_file_opts_path(const char *path, int opt_level, int json,
                                  int min_size, const char *out_path);
int lang_build_llvm_file(const char *path, const char *out_path, int opt_level,
                         int json);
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
                              size_t out_trap_cap);

#endif /* LANG_BUILD_BUILD_H */
