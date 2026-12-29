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
 * entry point (or with `lang link`'s automatic `main` startup). */
int direct_x64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                           size_t *out_len, LangIrIssueList *issues);

/* Object emission with an explicit startup choice: when
 * `include_startup != 0` a strong `_start` entry sequence is emitted and a
 * `main` function is required; when 0 this is identical to
 * direct_x64_emit_object(). */
int direct_x64_emit_object_ex(const LangIrModule *mod, int include_startup,
                              uint8_t **out_buf, size_t *out_len,
                              LangIrIssueList *issues);

/* Emit a runnable freestanding ELF64 executable (ET_EXEC) for `mod`. */
int direct_x64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                               size_t *out_len, LangIrIssueList *issues);

/* Release a buffer returned by direct_x64_emit_object/executable. */
void direct_x64_free(uint8_t *buf);

/* Fixed base virtual address of emitted executables. */
#define DIRECT_X64_BASE_VADDR 0x400000u

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_DIRECT_X64_H */
