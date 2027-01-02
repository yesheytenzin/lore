/*
 * fast_dev.h — TPDE-style copy-and-patch fast development backend.
 *
 * Consumes a verified LangIrModule and emits a deterministic, freestanding
 * x86-64 Linux ELF64 executable.  Machine code is produced by copying
 * pre-encoded template stubs and patching their immediate/offset holes
 * (stack-slot displacements, 64-bit constants, RIP-relative data addresses,
 * call/ branch displacements, shift counts) — there is no external
 * assembler, linker, libc or CRT dependency and no C code generation.
 *
 * Value model and ABI match the direct x86-64 backend:
 *   - every IR stack slot, local and global is one 64-bit word;
 *   - i32/u32/bool values are canonicalised (sign-/zero-extended);
 *   - f64 values hold their IEEE-754 bit pattern in the word;
 *   - str is a pointer to a {data,len} descriptor;
 *   - arrays/structs/enums are immutable heap blocks (updates copy);
 *   - user functions follow SysV x86-64 (integer/pointer args in
 *     rdi,rsi,rdx,rcx,r8,r9; f64 args in xmm0..xmm7; overflow args on the
 *     stack; f64 returns in xmm0, everything else in rax).
 *
 * Output is a pure function of the input module: no timestamps, build IDs,
 * pointer values or host paths are emitted, so identical modules yield
 * byte-identical executables.
 *
 * API functions return 0 on success and nonzero on failure; diagnostics are
 * appended to `issues` when it is non-NULL.  Buffers returned in FastDevResult
 * are calloc/malloc-backed and must be released with fast_dev_free().
 */
#ifndef LANG_BACKEND_FAST_DEV_H
#define LANG_BACKEND_FAST_DEV_H

#include "../ir/ir.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed base virtual address of emitted ET_EXEC images. */
#define FAST_DEV_BASE_VADDR 0x400000u

/* Deterministic counters describing one compilation. */
typedef struct FastDevStats {
  size_t template_copies; /* pre-encoded stubs copied into the code buffer */
  size_t patched_sites;   /* immediate/displacement holes patched */
  size_t code_bytes;      /* emitted machine code bytes */
  size_t rodata_bytes;    /* read-only .rodata bytes (strings/literals/descriptors) */
  size_t data_bytes;      /* writable .data bytes (runtime state) */
  size_t bss_bytes;       /* zero-initialised .bss bytes (globals) */
  size_t image_bytes;     /* final ELF64 image bytes */
  size_t functions;       /* user functions lowered */
  size_t labels;          /* internal code labels allocated */
  size_t call_sites;      /* direct call rel32 sites */
  size_t trap_sites;      /* emitted runtime trap blocks */
  size_t debug_line_bytes; /* emitted .debug_line section bytes */
  size_t debug_info_bytes; /* emitted .debug_info section bytes */
  size_t debug_abbrev_bytes; /* emitted .debug_abbrev section bytes */
  size_t debug_str_bytes;  /* emitted .debug_str section bytes */
  size_t debug_loc_bytes;  /* emitted .debug_loc section bytes */
  size_t eh_frame_bytes;   /* emitted .eh_frame section bytes */
  size_t debug_rows;       /* source rows recorded in .debug_line */
  size_t accumulator_writes; /* values produced directly in RAX (slot store deferred) */
  size_t accumulator_reads;  /* consumers using cached RAX value without slot load */
  size_t peephole_immediates; /* binary operands patched as immediate templates */
  size_t fused_compare_branches; /* comparison+branch fused into one template copy */
  size_t fused_load_op_stores; /* load-local/op-imm/store-local fused templates */
  size_t fused_local_copies; /* load-local/store-local copy fused templates */
  size_t fused_mem_compare_branches; /* compare-branch with local mem operands */
  size_t fused_local_ops;    /* load-local + immediate op fused templates */
  size_t fused_local_loads;  /* load-local + tag/field deref fused templates */
  size_t fused_compare_sets; /* fused compare + setcc producing bool in RAX */
  size_t extra_register_writes; /* values cached directly in R8/R9 */
  size_t extra_register_reads;  /* consumers reusing R8/R9 cache without load */
  size_t extra_register_spills; /* R8/R9 cache values stored to frame slots */
  size_t callee_register_writes; /* values placed in RBX/R12/R13 cache regs */
  size_t callee_register_reads;  /* consumers reusing RBX/R12/R13 without load */
  size_t callee_register_preserves; /* live values moved into callee-saved regs
                                       across a call instead of a frame spill */
  size_t callee_register_spills; /* RBX/R12/R13 cache values stored to slots */
  size_t rematerialized_constants; /* constant operand values kept as a
                                      rematerialisation record instead of a
                                      callee-saved move or frame spill */
  size_t rematerialized_reads; /* operand reads materialised from a
                                  rematerialisation record instead of a slot load */
  size_t rematerialized_local_pins; /* caller-saved pinned constants reloaded
                                       from an immediate after a clobber
                                       instead of a spill/reload pair */
  size_t branch_register_retains; /* live register copies kept valid on the
                                     fallthrough path of a branch */
  size_t global_loads_forwarded; /* global loads served from a register or
                                    constant instead of memory */
  size_t slot_stores;        /* canonical frame-slot stores emitted */
  size_t slot_loads;         /* canonical operand-slot loads emitted */
  size_t slot_stores_elided; /* deferred stores dropped by liveness DSE */
  size_t proof_checks_elided; /* trapping checks removed by range proofs */
  size_t tail_calls_native; /* CALL;RET sites lowered to frame-teardown jmp */
  /* Cross-block local-variable register allocation (pinned locals). */
  size_t local_register_pins;    /* locals assigned a register for the function */
  size_t local_register_loads;   /* pinned-local reads served from a register */
  size_t local_register_stores;  /* pinned-local writes kept in a register */
  size_t local_register_spills;  /* caller-saved pinned locals saved to slots */
  size_t local_register_reloads; /* caller-saved pinned locals reloaded */
  size_t local_register_graph_nodes; /* locals in interference-graph coloring */
  size_t local_register_graph_edges; /* interference edges built */
  size_t local_register_coalesces; /* copy-related locals coalesced */
  size_t local_register_spill_candidates; /* groups left unpinned by coloring */
  size_t local_register_moves_elided; /* same-register local copies removed */
  size_t compact_image; /* 1 when the compact size-optimised layout was used */
} FastDevStats;

/* A fully linked executable plus layout metadata. */
typedef struct FastDevResult {
  uint8_t *image;       /* caller-owned ELF64 ET_EXEC image */
  size_t len;           /* image size in bytes */
  size_t entry_vaddr;   /* virtual address of _start */
  size_t code_offset;   /* file offset of first machine-code byte */
  size_t rodata_offset; /* file offset of read-only data segment */
  size_t data_offset;   /* file offset of writable data segment */
  FastDevStats stats;
} FastDevResult;

/* Emit a runnable freestanding ELF64 executable for `mod`.  On success
 * *out_buf receives a malloc'd buffer released with fast_dev_free(). */
int fast_dev_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                             size_t *out_len, LangIrIssueList *issues);

/* Emit a size-optimised freestanding ELF64 executable for `mod`.  Identical
 * runtime semantics to fast_dev_emit_executable(), but the image omits the
 * section header table, symbol/string tables and all DWARF/unwind metadata,
 * folds the R-only `.rodata` blob into the R+X text PT_LOAD, and turns the
 * whole writable region into NOBITS when its file-backed bytes are zero.
 * The result is still pure W^X (one R+X and at most one R+W PT_LOAD), has no
 * interpreter, and is byte-deterministic; `stats.compact_image` is 1. */
int fast_dev_emit_compact_executable(const LangIrModule *mod, uint8_t **out_buf,
                                     size_t *out_len,
                                     LangIrIssueList *issues);

/* Compact variant of fast_dev_emit_result(): same layout and metadata
 * omissions as fast_dev_emit_compact_executable() with full statistics. */
int fast_dev_emit_compact_result(const LangIrModule *mod, FastDevResult *out,
                                 LangIrIssueList *issues);

/* Emit a relocatable ELF64 ET_REL object (EM_X86_64) for `mod`.  The object
 * contains `.text`, `.rodata`, `.data`, `.bss`, symbol/string tables, RELA
 * relocations for RIP-relative data references, data pointers and unresolved
 * external functions, plus section-relative `.debug_line`, `.debug_info`,
 * `.debug_abbrev`, `.debug_str` and `.eh_frame` metadata.  It omits `_start`
 * so `lang link` synthesises the startup wrapper around `main`, matching
 * direct_x64_emit_object().  The emitted bytes are deterministic and safe to
 * link with the built-in linker or a system ELF64 linker.  Released with
 * fast_dev_free(); on failure *out_buf is NULL and *out_len is 0. */
int fast_dev_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                         size_t *out_len, LangIrIssueList *issues);

/* Same object emission with optional startup (`_start` included when
 * include_startup is nonzero), mirroring direct_x64_emit_object_ex(). */
int fast_dev_emit_object_ex(const LangIrModule *mod, int include_startup,
                            uint8_t **out_buf, size_t *out_len,
                            LangIrIssueList *issues);

/* Object emission with an explicit runtime linkage choice.  With
 * `shared_runtime != 0` inline alloc/print helpers are omitted and
 * print/alloc/assert/checked-arithmetic/str_len/trap sites reference the
 * shared lang_rt_* ABI directly; only string concatenation uses the adapter
 * object linked by the build pipeline and memory-only string equality/
 * ordering helpers stay inline; `shared_runtime == 0` is the inline default.
 */
int fast_dev_emit_object_runtime(const LangIrModule *mod,
                                 int include_startup, int shared_runtime,
                                 uint8_t **out_buf, size_t *out_len,
                                 LangIrIssueList *issues);

/* Emit deterministic GAS (AT&T) assembly text for `mod` into `out`.  The
 * output includes `.text` with all symbols, `.rodata`/`.data`/`.bss` with
 * symbolic relocations (`call sym`, `.long sym - . - 4`, `.quad sym`) and a
 * `.note.GNU-stack` section; assembling it produces a linkable ELF64 object.
 * Addresses/debug sections are not emitted in asm mode (same as the direct
 * x86-64 backend).  Returns 0 on success and nonzero on failure/ferror. */
int fast_dev_emit_asm(const LangIrModule *mod, FILE *out,
                      LangIrIssueList *issues);

/* Same emission, returning the full image plus deterministic statistics.
 * `out` must be zero-initialised or its previous contents will be
 * overwritten; on failure `out->image` is NULL. */
int fast_dev_emit_result(const LangIrModule *mod, FastDevResult *out,
                         LangIrIssueList *issues);

/* Release a buffer returned by fast_dev_emit_executable(); NULL is allowed. */
void fast_dev_free(uint8_t *buf);

/* Introspection of the static pre-encoded template table.  Template order
 * and contents are deterministic.  fast_dev_template_info() returns 0 on
 * success and stores the template name, raw stub bytes and stub length. */
size_t fast_dev_template_count(void);
const char *fast_dev_template_name(size_t index);
int fast_dev_template_info(size_t index, const char **name,
                           const uint8_t **bytes, size_t *len);

#ifdef FAST_DEV_ENABLE_TEST_HOOKS
/* Test-only fault injection: fail every fast_dev allocation starting at the
 * (successful_allocs+1)-th allocation attempt in the next emission.  Pass
 * SIZE_MAX (or call with a new value) to reset; sequence resets on each call.
 * Only present when fast_dev.c is compiled with FAST_DEV_ENABLE_TEST_HOOKS. */
void fast_dev_test_fail_alloc_after(size_t successful_allocs);
#endif

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_FAST_DEV_H */
