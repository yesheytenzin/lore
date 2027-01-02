#ifndef LANG_VM_VM_H
#define LANG_VM_VM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Lang tree-walking VM over the parsed AST.
 *
 * Status codes returned by *_ex / run_source:
 *   0    normal completion (regardless of the value main returns)
 *   1    compile/parse/type/runtime diagnostic (not a registered trap)
 *   2    I/O or usage error
 *   101  runtime trap (R0001 bounds, R0002 overflow, R0003 divide by zero)
 *
 * Process exit code convention:
 *   - normal completion: low 8 bits of main's return value (0 for void main)
 *   - trap: 101
 *   - diagnostic / I/O error: 1 / 2
 *
 * lang_vm_run_file() returns the process exit code directly, so a caller can
 * simply `return lang_vm_run_file(path, json);` from main. To distinguish a
 * program returning 1 from a compile diagnostic, use lang_vm_run_file_ex().
 *
 * json is currently used only to render parse/lex diagnostics as the
 * schema_version 1 JSON document on stdout (via lang_diag_render_json).
 * Program output is unchanged; runtime traps and VM diagnostics are always
 * written to stderr in human format.
 */

int lang_vm_run_file(const char *path, int json);

/* Execute one in-language `test "..." { ... }` declaration from a loaded
 * module.  Parameterized tests receive deterministic zero/default values for
 * scalar parameter types.  Returns the status category (0 pass, 1 fail,
 * 101 trap, 2 usage/unsupported) and fills `out`.  `out->stdout_text` is
 * malloc'ed when non-NULL and must be freed by the caller. */
struct LangModule;
typedef struct LangVmTestOutcome {
  int status;
  int exit_code;
  char trap_code[8];
  char message[256];
  int returned_bool;
  int bool_value;
  int line;
  int column;
  int end_line;
  int end_column;
  char *stdout_text;
} LangVmTestOutcome;

int lang_vm_run_test_item(const struct LangModule *mod, const char *path,
                          const char *src, size_t src_len, size_t item_index,
                          LangVmTestOutcome *out);

/* Same as lang_vm_run_file but returns the status category (0/1/2/101) and
 * writes the process exit code to *out_exit_code when non-NULL. */
int lang_vm_run_file_ex(const char *path, int json, int *out_exit_code);

/* Like lang_vm_run_file but exposes program argv (argv[0] is the program
 * name) to the os_arg/os_args_count builtins. */
int lang_vm_run_file_args(const char *path, int json, int argc,
                          const char *const *argv);

/* Parse and execute an in-memory source buffer.
 *
 * Returns the status category (0/1/101; 2 for usage error). On return,
 * *out_exit_code (if non-NULL) receives the process exit code: low 8 bits of
 * main's return value on normal completion, 101 on trap, 1 on a parse/VM
 * diagnostic.
 *
 * When out_stdout is non-NULL, program stdout (from print_* builtins) is
 * captured into a NUL-terminated malloc'ed buffer returned in *out_stdout;
 * the caller owns it and frees it with free(). Without out_stdout the
 * captured output is discarded. Nothing is printed to the host stdout in
 * either case; VM diagnostics and traps still go to stderr.
 */
int lang_vm_run_source(const char *path, const char *src, size_t len,
                       int *out_exit_code, char **out_stdout);

/* Runtime limits (documented defaults implemented in vm.c). */
#define LANG_VM_MAX_STEPS 10000000ull
#define LANG_VM_MAX_CALL_DEPTH 256u

#ifdef __cplusplus
}
#endif

#endif /* LANG_VM_VM_H */
