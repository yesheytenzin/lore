#ifndef LANG_BUILD_BUILD_H
#define LANG_BUILD_BUILD_H

/* Public build/emit/run API. All functions return 0 on success, 1 on a
 * compile/verify/build failure, and 2 on usage or I/O errors. */
int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json);
/* Explicit optimization-level emit helpers. opt_level <= 0 disables the IR
 * optimizer (-O0); opt_level >= 1 runs verified per-function passes. */
int lang_emit_ir_file_opt(const char *path, int opt_level, int json);
int lang_emit_ir_file_opts(const char *path, int opt_level, int json,
                           int min_size);
int lang_emit_llvm_file_opt(const char *path, int opt_level, int json);
int lang_build_llvm_file(const char *path, const char *out_path, int opt_level,
                         int json);
int lang_build_fast_file(const char *path, const char *out_path, int opt_level,
                         int json, int min_size);
int lang_emit_arm64_asm_file_opts(const char *path, int opt_level, int json,
                                  int min_size);
int lang_emit_arm64_obj_file_opts(const char *path, int opt_level, int json,
                                  int min_size);
int lang_emit_arm64_elf_file_opts(const char *path, int opt_level, int json,
                                  int min_size);
int lang_build_arm64_file(const char *path, const char *out_path, int opt_level,
                          int json, int min_size);
int lang_emit_asm_file_opt(const char *path, int opt_level, int json);
int lang_emit_obj_file_opt(const char *path, int opt_level, int json);
int lang_emit_elf_file_opt(const char *path, int opt_level, int json);
int lang_build_direct_file(const char *path, const char *out_path, int opt_level,
                           int json);
/* Same direct-backend entry points with the `--min-size` IR pass enabled. */
int lang_emit_asm_file_opts(const char *path, int opt_level, int json,
                            int min_size);
int lang_emit_obj_file_opts(const char *path, int opt_level, int json,
                            int min_size);
int lang_emit_elf_file_opts(const char *path, int opt_level, int json,
                            int min_size);
int lang_build_direct_file_ex(const char *path, const char *out_path,
                              int opt_level, int json, int min_size);
/* Legacy emit helpers kept for the CLI: they default to optimization level 1
 * so `lang build --emit=ir` shows optimized IR deterministically. */
int lang_emit_ir_file(const char *path, int json);
int lang_run_native_file(const char *path, int json);

#endif /* LANG_BUILD_BUILD_H */
