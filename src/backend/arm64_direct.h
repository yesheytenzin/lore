/*
 * arm64_direct.h — direct Linux AArch64 backend for the Lang stack-machine IR.
 *
 * Consumes a verified LangIrModule and emits AArch64 output in-process on
 * top of the existing encoder / ELF writer in src/backend/arm64.{h,c}: no C
 * generation, no external assembler, no linker and no libc.  Three output
 * forms are produced from the same lowering pass:
 *
 *   - textual GAS-style AArch64 assembly,
 *   - an ELF64 relocatable object image (ET_REL, EM_AARCH64),
 *   - a runnable freestanding ELF64 executable (ET_EXEC, raw Linux syscalls).
 *
 * Value model: every IR stack slot, local and global is one 64-bit word.
 * Integers and bools are stored canonically (i32 sign-extended, u32
 * zero-extended, bool 0/1), f64 values are raw IEEE-754 bit patterns, str is
 * a pointer to a {data,len} descriptor, and arrays/structs/enums are pointers
 * to immutable heap blocks (updates copy, matching value semantics).  User
 * functions use AAPCS64-style argument passing for the integer/pointer subset
 * (x0..x7, remaining arguments on the stack); f64 values are passed and
 * returned in the same x registers as raw bit patterns, while f64 arithmetic,
 * negation, comparisons and conversions run on the hardware scalar FP/SIMD
 * registers d0..d2 (caller-saved scratch; d8..d15 are never touched).
 *
 * All emitters return 0 on success and nonzero on failure (diagnostics are
 * appended to `issues` when non-NULL).  Buffer outputs are malloc'd and must
 * be released with direct_arm64_free().
 */
#ifndef LANG_BACKEND_ARM64_DIRECT_H
#define LANG_BACKEND_ARM64_DIRECT_H

#include "../ir/ir.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Emit GAS-style textual AArch64 assembly for `mod` to `out`. */
int direct_arm64_emit_asm(const LangIrModule *mod, FILE *out,
                          LangIrIssueList *issues);

/* Emit a relocatable ELF64 AArch64 object (ET_REL) for `mod`.  Like the
 * x86-64 object writer this does not require `main` and does not define a
 * strong `_start` symbol by default, so the object can be linked under an
 * external entry/stub. */
int direct_arm64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                             size_t *out_len, LangIrIssueList *issues);

/* Object emission with an explicit startup choice (include_startup != 0
 * emits a strong `_start` and requires `main`). */
int direct_arm64_emit_object_ex(const LangIrModule *mod, int include_startup,
                                uint8_t **out_buf, size_t *out_len,
                                LangIrIssueList *issues);

/* Object emission with an explicit runtime linkage choice.  With
 * `shared_runtime != 0` inline alloc/memcpy/print helpers are omitted and
 * print/alloc/assert/bounds/trap/checked-arithmetic/str_len call sites
 * reference the shared lang_rt_* ABI directly; `__lang_rt_init` and the
 * memory-only string equality/ordering helpers stay inline, while string
 * concatenation uses the adapter object linked by the build pipeline;
 * `shared_runtime == 0` is the inline default. */
int direct_arm64_emit_object_runtime(const LangIrModule *mod,
                                     int include_startup,
                                     int shared_runtime, uint8_t **out_buf,
                                     size_t *out_len,
                                     LangIrIssueList *issues);

/* Emit a runnable freestanding ELF64 AArch64 executable (ET_EXEC). */
int direct_arm64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                                 size_t *out_len, LangIrIssueList *issues);

/* Deterministic safe vectorization receipts for the direct AArch64 NEON
 * packed-loop fast path (same field meanings as DirectX64SizeStats). */
typedef struct DirectArm64Stats {
  size_t tail_calls_native;
  size_t loops_vectorized;
  size_t vector_packed_elements;
  size_t vector_tail_elements;
  size_t vector_loop_bytes;
  size_t vector_reduction_loops;
  size_t vector_reduction_elements;
} DirectArm64Stats;

/* Emit the ordinary freestanding executable and fill deterministic vector
 * receipts in `stats` (`stats` may be NULL). */
int direct_arm64_emit_executable_stats(const LangIrModule *mod,
                                       uint8_t **out_buf, size_t *out_len,
                                       LangIrIssueList *issues,
                                       DirectArm64Stats *stats);

/* Run the direct stack-depth/type analyzer over every non-extern function in
 * `mod` without emitting code.  Returns 0 when all functions are well formed;
 * malformed IR returns nonzero and appends E0000 diagnostics to `issues`.
 * This matches direct_x64_analyze_module(): stack underflow, operand type
 * mismatches, invalid indices/targets, duplicate/undefined labels, bad
 * builtin calls and invalid call targets are rejected fail-closed. */
int direct_arm64_analyze_module(const LangIrModule *mod,
                                LangIrIssueList *issues);

/* Release a buffer returned by direct_arm64_emit_object/executable. */
void direct_arm64_free(uint8_t *buf);

/* Fixed base virtual address of emitted AArch64 executables. */
#define DIRECT_ARM64_BASE_VADDR UINT64_C(0x400000)

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_ARM64_DIRECT_H */
