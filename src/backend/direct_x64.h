/*
 * direct_x64.h — direct x86-64 Linux backend for the Lang stack-machine IR.
 *
 * Consumes a verified LangIrModule and emits x86-64 machine code in-process:
 * no C generation, no external assembler, no linker and no libc.  Three
 * output forms are supported from the same lowering pass:
 *
 *   - textual GAS-style assembly (AT&T syntax),
 *   - an ELF64 relocatable object image (ET_REL, .rela.text/.rela.data),
 *   - a directly executable ELF64 image (ET_EXEC, raw Linux syscalls).
 *
 * Value model: every IR stack slot, local and global is one 64-bit word.
 * Integers and bools hold their canonical value, f64 holds its IEEE-754 bit
 * pattern, str is a pointer to a {data,len} descriptor, arrays/structs/enums
 * are pointers to immutable heap blocks (updates copy, matching value
 * semantics).  User functions use SysV register assignment (integer/pointer
 * arguments in rdi,rsi,rdx,rcx,r8,r9; f64 in xmm0..xmm7; remaining arguments
 * on the stack; f64 returns in xmm0, everything else in rax).
 *
 * Lowering uses the SSA/linear-scan register allocator (src/ir/ssa.h) to
 * keep live values in callee-saved registers or allocator spill slots, with
 * the original stack-slot lowering retained as a fallback.  Object and
 * executable emission include a deterministic DWARF v4 `.debug_line`
 * section built from LangIrInstr line/column metadata (the module carries
 * no source path, so the logical file name is the fixed relative path
 * "input.lore"; object addresses are .text-relative, executable addresses
 * are final virtual addresses).
 *
 * All emitters return 0 on success and nonzero on failure (diagnostics are
 * appended to `issues` when non-NULL).  Buffer outputs are malloc'd and must
 * be released with direct_x64_free().
 */
#ifndef LANG_BACKEND_DIRECT_X64_H
#define LANG_BACKEND_DIRECT_X64_H

#include "../ir/ir.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Emit GAS-style textual assembly for `mod` to `out`. */
int direct_x64_emit_asm(const LangIrModule *mod, FILE *out,
                        LangIrIssueList *issues);

/* Emit a relocatable ELF64 object (ET_REL) for `mod`.  Object emission does
 * not require a `main` function and does not define a strong `_start`
 * startup symbol, so library/partial modules can be linked with an external
 * entry point (or with `lang link`'s automatic `main` startup).
 *
 * Object layout uses separate `.text.<sanitized-name>` sections per function
 * (including runtime helpers and trap blocks) and separate `.rodata.<name>` /
 * `.data.<name>` sections per constant, with `.rela.<section>` relocations
 * (PC32/PLT32/64) and a complete local/global symbol table, so link-time
 * `--gc-sections` and `--icf` can drop or fold individual direct functions
 * and constants.  `.bss` stays one NOBITS section (the linker always retains
 * it).  Debug sections keep deterministic flat-code-relative addresses. */
int direct_x64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                           size_t *out_len, LangIrIssueList *issues);

/* Object emission with an explicit startup choice: when
 * `include_startup != 0` a strong `_start` entry sequence is emitted and a
 * `main` function is required; when 0 this is identical to
 * direct_x64_emit_object(). */
int direct_x64_emit_object_ex(const LangIrModule *mod, int include_startup,
                              uint8_t **out_buf, size_t *out_len,
                              LangIrIssueList *issues);

/* Object emission with an explicit runtime linkage choice.  With
 * `shared_runtime != 0` inline alloc/print helpers are not emitted and
 * print/alloc/assert/bounds/trap/checked-arithmetic/str_len call sites
 * reference the shared lang_rt_* ABI directly; only the string-concat shim
 * (`__lang_rt_str_concat`) is supplied by the adapter object linked by the
 * build pipeline, and memory-only string equality/ordering helpers stay
 * inline (the default 0 emits self-contained inline helpers exactly like
 * direct_x64_emit_object_ex). */
int direct_x64_emit_object_runtime(const LangIrModule *mod,
                                   int include_startup, int shared_runtime,
                                   uint8_t **out_buf, size_t *out_len,
                                   LangIrIssueList *issues);

/* Emit a runnable freestanding ELF64 executable (ET_EXEC) for `mod`. */
int direct_x64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                               size_t *out_len, LangIrIssueList *issues);

/* Deterministic section-level size report for the direct `--min-size` path
 * (mirrors the `src/backend/size_pass.h` report for the direct section model:
 * one code item per function/helper/trap/startup, one constant per data
 * symbol). */
typedef struct DirectX64SizeStats {
  size_t input_functions;
  size_t output_functions;
  size_t dead_functions;
  size_t folded_functions;
  size_t input_constants;
  size_t output_constants;
  size_t dead_constants;
  size_t merged_constants;
  size_t input_code_bytes;
  size_t input_data_bytes;
  size_t live_code_bytes;
  size_t live_data_bytes;
  size_t dead_bytes;
  size_t icf_saved_bytes;
  size_t merged_saved_bytes;
  size_t gross_saved_bytes;
  size_t output_code_bytes;
  size_t output_rodata_bytes;
  size_t output_data_bytes;
  size_t output_payload_bytes;
  size_t output_image_bytes;
  /* Outlined cold runtime trap/assert/contract stubs (shared lang_trap_*
   * code items that survive size-pass GC/ICF); deterministic byte receipt. */
  size_t outlined_trap_functions;
  size_t outlined_trap_bytes;
  /* Provably redundant runtime checks removed by IR constant/range proofs
   * (in-range bounds, true assert/contract conditions, non-zero/non-overflow
   * division and bounded arithmetic). */
  size_t proof_checks_elided;
  /* Direct CALL immediately followed by RET lowered to a native tail jump
   * (frame teardown + jmp) on the stack-slot and SSA paths. */
  size_t tail_calls_native;
  /* -Oz instruction-selection peepholes (short imm32 mov, imm8 ALU, count-1
   * shift encodings) and their deterministic saved-byte receipt. */
  size_t isel_peepholes;
  size_t isel_peephole_saved_bytes;
  /* Safe SSE2 packed loop vectorization receipts: number of canonical
   * counted loops lowered to packed code, statically proven packed element
   * count (2 lanes per pair), scalar tail elements, and deterministic byte
   * size of the emitted vectorized loop regions. */
  size_t loops_vectorized;
  size_t vector_packed_elements;
  size_t vector_tail_elements;
  size_t vector_loop_bytes;
  /* AVX2 (4x64-bit lane) subset of the above receipts; zero on SSE2-only
   * hosts or when LANG_X64_VECTOR_ISA=sse2 forced the baseline path. */
  size_t vector_avx2_loops;
  size_t vector_avx2_packed_elements;
  size_t vector_avx2_loop_bytes;
  /* Packed integer min/max reduction loops (subset of loops_vectorized). */
  size_t vector_reduction_loops;
  size_t vector_reduction_elements;
} DirectX64SizeStats;

/* Emit a compact freestanding ELF64 executable via the section-level
 * `size_pass` GC/ICF/compact-layout stage.  `_start` is the GC root; dead
 * functions/traps/helpers and unreferenced constants are removed, identical
 * machine-code functions and read-only constants fold/merge, and output
 * sections are packed in the size pass's deterministic compact layout (code
 * and rodata share the R+X segment; writable data is placed in a page-aligned
 * R+W segment).  DWARF/unwind metadata and the section header table are
 * omitted in this size profile.  When `stats` is non-NULL it receives the
 * deterministic size report.  If `size_pass.c` is not linked into the
 * caller, this falls back to direct_x64_emit_executable() with zero stats. */
int direct_x64_emit_executable_min_size_ex(const LangIrModule *mod,
                                           uint8_t **out_buf,
                                           size_t *out_len,
                                           LangIrIssueList *issues,
                                           DirectX64SizeStats *stats);
int direct_x64_emit_executable_min_size(const LangIrModule *mod,
                                        uint8_t **out_buf, size_t *out_len,
                                        LangIrIssueList *issues);

/* Emit the ordinary freestanding executable and fill the deterministic
 * vectorization/optimizer receipts in `stats` (size-pass-only fields stay
 * zero).  `stats` may be NULL. */
int direct_x64_emit_executable_stats(const LangIrModule *mod,
                                     uint8_t **out_buf, size_t *out_len,
                                     LangIrIssueList *issues,
                                     DirectX64SizeStats *stats);

/* Release a buffer returned by direct_x64_emit_object/executable. */
void direct_x64_free(uint8_t *buf);

/* Run the direct stack-depth/type analyzer over every non-extern function in
 * `mod` without emitting code.  Returns 0 when all functions are well formed;
 * malformed IR returns nonzero and appends E0000 diagnostics to `issues`. */
int direct_x64_analyze_module(const LangIrModule *mod,
                              LangIrIssueList *issues);

/* Encode a small position-independent x86-64 probe function exercising the
 * SSE2 encoder helpers across the full XMM0..XMM15 register set (XMM8..XMM15
 * require REX.R/REX.B extension bits).  The returned bytes are a raw SysV
 * function `uint64_t probe(void)` with no fixups; callers may map them
 * executable to verify the encoding at runtime.  Returns 0 on success and
 * stores a malloc'd buffer released with direct_x64_free(). */
int direct_x64_encode_xmm_high_probe(uint8_t **out_buf, size_t *out_len,
                                     LangIrIssueList *issues);

/* Fixed base virtual address of emitted executables. */
#define DIRECT_X64_BASE_VADDR 0x400000u

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_DIRECT_X64_H */
