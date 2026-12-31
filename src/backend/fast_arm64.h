/*
 * fast_arm64.h — fast-development AArch64 lowering backend.
 *
 * Selected by `--backend=fast --target=aarch64`.  Emits a deterministic
 * freestanding ELF64 AArch64 executable, a relocatable EM_AARCH64 object or
 * GAS-style assembly directly through the arm64 encoder/ELF writer.
 *
 * This is an independent lowering path (not a wrapper around arm64_direct):
 * the supported core integer/bool/control-flow/function/call/array/struct/
 * runtime-helper/trap subset is lowered by src/backend/fast_arm64.c, while
 * unsupported operations fail closed with structured E0000 diagnostics.
 * See docs/fast-arm64.md for the supported surface and remaining gaps.
 */
#ifndef LANG_BACKEND_FAST_ARM64_H
#define LANG_BACKEND_FAST_ARM64_H

#include "../ir/ir.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FAST_ARM64_BASE_VADDR UINT64_C(0x400000)

int fast_arm64_emit_asm(const LangIrModule *mod, FILE *out,
                        LangIrIssueList *issues);
int fast_arm64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                           size_t *out_len, LangIrIssueList *issues);
int fast_arm64_emit_object_ex(const LangIrModule *mod, int include_startup,
                              uint8_t **out_buf, size_t *out_len,
                              LangIrIssueList *issues);
int fast_arm64_emit_object_runtime(const LangIrModule *mod,
                                   int include_startup,
                                   int shared_runtime, uint8_t **out_buf,
                                   size_t *out_len, LangIrIssueList *issues);
int fast_arm64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                               size_t *out_len, LangIrIssueList *issues);
int fast_arm64_analyze_module(const LangIrModule *mod,
                              LangIrIssueList *issues);
void fast_arm64_free(uint8_t *buf);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_FAST_ARM64_H */
