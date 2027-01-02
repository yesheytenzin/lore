/*
 * riscv64_direct.h — direct Linux RISC-V 64 backend for the Lang stack IR.
 *
 * Consumes a verified LangIrModule and lowers a documented bounded subset
 * directly to RV64I machine code using the in-tree encoder in riscv64.{h,c}:
 * scalars (bool/i32/u32/i64/u64), checked integer arithmetic, comparisons,
 * control flow, calls (up to eight arguments), globals, string literals,
 * string equality/ordering/length/byte access, print/assert/contract/exit
 * builtins and raw Linux write/exit syscalls.  Arrays, structs, enums, boxes,
 * views, pointers, f64, string concatenation and external calls are rejected
 * fail-closed with a registered E0000 diagnostic.
 *
 * Three deterministic output forms share the same lowering pass:
 *   - GAS-style RV64I assembly,
 *   - a relocatable ELF64 EM_RISCV object (ET_REL),
 *   - a freestanding ELF64 EM_RISCV executable (ET_EXEC, raw syscalls).
 *
 * Emitters return 0 on success and nonzero on failure, appending diagnostics
 * to `issues` when non-NULL.  Buffers are malloc-owned and released with
 * direct_riscv64_free().
 */
#ifndef LANG_BACKEND_RISCV64_DIRECT_H
#define LANG_BACKEND_RISCV64_DIRECT_H

#include "../ir/ir.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

int direct_riscv64_emit_asm(const LangIrModule *mod, FILE *out,
                            LangIrIssueList *issues);
int direct_riscv64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                               size_t *out_len, LangIrIssueList *issues);
int direct_riscv64_emit_object_runtime(const LangIrModule *mod,
                                       int include_startup,
                                       int shared_runtime,
                                       uint8_t **out_buf, size_t *out_len,
                                       LangIrIssueList *issues);
int direct_riscv64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                                   size_t *out_len, LangIrIssueList *issues);
int direct_riscv64_analyze_module(const LangIrModule *mod,
                                  LangIrIssueList *issues);
void direct_riscv64_free(uint8_t *buf);

#define DIRECT_RISCV64_BASE_VADDR UINT64_C(0x400000)

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_RISCV64_DIRECT_H */
