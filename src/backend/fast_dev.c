/*
 * fast_dev.c — TPDE-style copy-and-patch fast development backend for
 * verified LangIrModule inputs.
 *
 * The backend lowers the stack-machine IR into a stream of copies from a
 * deterministic table of pre-encoded x86-64 template stubs.  Every template
 * carries one patch site (or none) for its immediate, stack-slot
 * displacement, RIP-relative data displacement, or relative branch/call
 * offset; lowering only selects templates and computes patch values.
 *
 * The generated program is linked directly into a freestanding Linux x86-64
 * ELF64 ET_EXEC image with raw syscalls and in-process runtime helpers
 * (allocator, decimal printers, string operations, trap handlers).  No
 * assembler, linker, libc, CRT or C codegen is involved.
 */
#include "fast_dev.h"
#include "ext_abi.h"
#include "../ir/tailcall.h"

#include "../ir/ssa.h"
#include "dwarf_info.h"
#include "dwarf_line.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern DwarfTypePool *dwarf_type_pool_new(void) __attribute__((weak));
extern void dwarf_type_pool_free(DwarfTypePool *pool) __attribute__((weak));
extern uint32_t dwarf_type_pool_alloc(DwarfTypePool *pool, DwarfTypeKind kind,
                                      const char *name)
    __attribute__((weak));
extern int dwarf_type_pool_set_pointer(DwarfTypePool *pool, uint32_t index,
                                       uint32_t target)
    __attribute__((weak));
extern int dwarf_type_pool_set_array(DwarfTypePool *pool, uint32_t index,
                                     uint32_t elem, int64_t len)
    __attribute__((weak));
extern int dwarf_type_pool_set_fields(DwarfTypePool *pool, uint32_t index,
                                      const DwarfFieldInfo *fields,
                                      size_t n_fields)
    __attribute__((weak));
extern int dwarf_type_pool_set_enum(DwarfTypePool *pool, uint32_t index,
                                    uint32_t underlying,
                                    const DwarfEnumValueInfo *values,
                                    size_t n_values)
    __attribute__((weak));
extern int dwarf_type_pool_set_size(DwarfTypePool *pool, uint32_t index,
                                    uint64_t byte_size)
    __attribute__((weak));
extern uint32_t dwarf_type_pool_add_int(DwarfTypePool *pool, uint8_t bytes,
                                        int is_signed)
    __attribute__((weak));

extern int dwarf_eh_frame_hdr_build(const uint8_t *eh_frame,
                                    size_t eh_frame_len,
                                    uint64_t eh_frame_vaddr,
                                    uint64_t hdr_vaddr,
                                    uint8_t **out_buf,
                                    size_t *out_len) __attribute__((weak));

/* Deterministic allocation fault injection for error-path tests.  Compiled
 * only when the test harness defines FAST_DEV_ENABLE_TEST_HOOKS so the
 * normal compiler build has no hook or allocator indirection. */
#ifdef FAST_DEV_ENABLE_TEST_HOOKS
static size_t fd_test_fail_after = SIZE_MAX;
static size_t fd_test_alloc_seq = 0;

void fast_dev_test_fail_alloc_after(size_t successful_allocs) {
  fd_test_fail_after = successful_allocs;
  fd_test_alloc_seq = 0;
}

static int fd_test_should_fail(void) {
  if (fd_test_fail_after == SIZE_MAX) {
    return 0;
  }
  if (fd_test_alloc_seq >= fd_test_fail_after) {
    return 1;
  }
  fd_test_alloc_seq++;
  return 0;
}

#define FD_MALLOC(n) (fd_test_should_fail() ? NULL : malloc(n))
#define FD_CALLOC(n, s) (fd_test_should_fail() ? NULL : calloc((n), (s)))
#define FD_REALLOC(p, n) \
  (fd_test_should_fail() ? NULL : realloc((p), (n)))
#else
#define FD_MALLOC(n) malloc(n)
#define FD_CALLOC(n, s) calloc((n), (s))
#define FD_REALLOC(p, n) realloc((p), (n))
#endif

/* ---------------------------------------------------------------------- */
/* Pre-encoded template stubs (x86-64)                                    */
/* ---------------------------------------------------------------------- */

typedef enum FastPatchKind {
  PATCH_NONE = 0,
  PATCH_DISP32, /* signed disp32 in an rbp-relative memory operand */
  PATCH_IMM32,  /* 32-bit immediate */
  PATCH_IMM64,  /* 64-bit immediate */
  PATCH_IMM8,   /* 8-bit immediate (shift counts) */
  PATCH_REL32   /* rel32 branch/call/RIP-relative displacement */
} FastPatchKind;

#define FAST_DEV_TEMPLATE_LIST(X)                                             \
  /* --- control / simple register moves --- */                               \
  X(PUSH_RBP, PATCH_NONE, 0, 0x55)                                            \
  X(POP_RBP, PATCH_NONE, 0, 0x5D)                                             \
  X(PUSH_RAX, PATCH_NONE, 0, 0x50)                                            \
  X(POP_RAX, PATCH_NONE, 0, 0x58)                                             \
  X(PUSH_RCX, PATCH_NONE, 0, 0x51)                                            \
  X(POP_RCX, PATCH_NONE, 0, 0x59)                                             \
  X(PUSH_RDX, PATCH_NONE, 0, 0x52)                                            \
  X(POP_RDX, PATCH_NONE, 0, 0x5A)                                             \
  X(PUSH_RSI, PATCH_NONE, 0, 0x56)                                            \
  X(POP_RSI, PATCH_NONE, 0, 0x5E)                                             \
  X(PUSH_RDI, PATCH_NONE, 0, 0x57)                                            \
  X(POP_RDI, PATCH_NONE, 0, 0x5F)                                             \
  X(MOV_RBP_RSP, PATCH_NONE, 0, 0x48, 0x89, 0xE5)                             \
  X(MOV_RSP_RBP, PATCH_NONE, 0, 0x48, 0x89, 0xEC)                             \
  X(MOV_RDX_RSP, PATCH_NONE, 0, 0x48, 0x89, 0xE2)                             \
  X(RET, PATCH_NONE, 0, 0xC3)                                                 \
  X(SYSCALL, PATCH_NONE, 0, 0x0F, 0x05)                                       \
  X(REP_MOVSB, PATCH_NONE, 0, 0xF3, 0xA4)                                     \
  X(XOR_EAX_EAX, PATCH_NONE, 0, 0x31, 0xC0)                                   \
  X(XOR_EDI_EDI, PATCH_NONE, 0, 0x31, 0xFF)                                   \
  X(XOR_EBP_EBP, PATCH_NONE, 0, 0x31, 0xED)                                   \
  X(XOR_EDX_EDX, PATCH_NONE, 0, 0x31, 0xD2)                                   \
  X(CQO, PATCH_NONE, 0, 0x48, 0x99)                                           \
  X(CDQ, PATCH_NONE, 0, 0x99)                                                 \
  X(MOV_EAX_EAX, PATCH_NONE, 0, 0x89, 0xC0)                                   \
  X(MOV_ECX_ECX, PATCH_NONE, 0, 0x89, 0xC9)                                   \
  X(MOV_EDI_EDI, PATCH_NONE, 0, 0x89, 0xFF)                                   \
  X(MOV_EAX_EDX, PATCH_NONE, 0, 0x89, 0xD0)                                   \
  X(MOV_EDI_EAX, PATCH_NONE, 0, 0x89, 0xC7)                                   \
  X(MOVSXD_RAX_EAX, PATCH_NONE, 0, 0x48, 0x63, 0xC0)                          \
  X(MOVSXD_RDI_EDI, PATCH_NONE, 0, 0x48, 0x63, 0xFF)                          \
  X(MOV_RAX_RCX, PATCH_NONE, 0, 0x48, 0x89, 0xC8)                             \
  X(MOV_RAX_RDX, PATCH_NONE, 0, 0x48, 0x89, 0xD0)                             \
  X(MOV_RAX_RDI, PATCH_NONE, 0, 0x48, 0x89, 0xF8)                             \
  X(MOV_RAX_RSI, PATCH_NONE, 0, 0x48, 0x89, 0xF0)                             \
  X(MOV_RAX_R8, PATCH_NONE, 0, 0x4C, 0x89, 0xC0)                              \
  X(MOV_RCX_RAX, PATCH_NONE, 0, 0x48, 0x89, 0xC1)                             \
  X(MOV_RDX_RAX, PATCH_NONE, 0, 0x48, 0x89, 0xC2)                             \
  X(MOV_RDI_RAX, PATCH_NONE, 0, 0x48, 0x89, 0xC7)                             \
  X(MOV_RSI_RAX, PATCH_NONE, 0, 0x48, 0x89, 0xC6)                             \
  X(MOV_R8_RAX, PATCH_NONE, 0, 0x49, 0x89, 0xC0)                              \
  X(MOV_R9_RAX, PATCH_NONE, 0, 0x49, 0x89, 0xC1)                              \
  X(MOV_RCX_RDX, PATCH_NONE, 0, 0x48, 0x89, 0xD1)                             \
  X(MOV_RDI_RDX, PATCH_NONE, 0, 0x48, 0x89, 0xD7)                             \
  X(MOV_RSI_RDX, PATCH_NONE, 0, 0x48, 0x89, 0xD6)                             \
  X(MOV_R8_RDX, PATCH_NONE, 0, 0x49, 0x89, 0xD0)                              \
  X(MOV_R9_RDX, PATCH_NONE, 0, 0x49, 0x89, 0xD1)                              \
  X(MOV_RDX_TO_RCX_MEM, PATCH_NONE, 0, 0x48, 0x89, 0x11)                      \
  X(MOV_RCX_R10, PATCH_NONE, 0, 0x4C, 0x89, 0xD1)                             \
  X(MOV_RCX_R11, PATCH_NONE, 0, 0x4C, 0x89, 0xD9)                             \
  X(MOV_RAX_R9, PATCH_NONE, 0, 0x4C, 0x89, 0xC8)                              \
  X(MOV_RDX_R8, PATCH_NONE, 0, 0x4C, 0x89, 0xC2)                              \
  X(MOV_RDX_R9, PATCH_NONE, 0, 0x4C, 0x89, 0xCA)                              \
  X(MOV_RCX_R8, PATCH_NONE, 0, 0x4C, 0x89, 0xC1)                              \
  X(MOV_RCX_R9, PATCH_NONE, 0, 0x4C, 0x89, 0xC9)                              \
  X(MOV_RDI_R8, PATCH_NONE, 0, 0x4C, 0x89, 0xC7)                              \
  X(MOV_RDI_R9, PATCH_NONE, 0, 0x4C, 0x89, 0xCF)                              \
  X(MOV_RSI_R8, PATCH_NONE, 0, 0x4C, 0x89, 0xC6)                              \
  X(MOV_RSI_R9, PATCH_NONE, 0, 0x4C, 0x89, 0xCE)                              \
  X(MOV_R8_R9, PATCH_NONE, 0, 0x4D, 0x89, 0xC8)                               \
  X(MOV_R9_R8, PATCH_NONE, 0, 0x4D, 0x89, 0xC1)                               \
  /* --- callee-saved register moves (RBX, R12, R13) --- */                   \
  X(MOV_RAX_RBX, PATCH_NONE, 0, 0x48, 0x89, 0xD8)                             \
  X(MOV_RAX_R12, PATCH_NONE, 0, 0x4C, 0x89, 0xE0)                             \
  X(MOV_RAX_R13, PATCH_NONE, 0, 0x4C, 0x89, 0xE8)                             \
  X(MOV_RBX_RAX, PATCH_NONE, 0, 0x48, 0x89, 0xC3)                             \
  X(MOV_R12_RAX, PATCH_NONE, 0, 0x49, 0x89, 0xC4)                             \
  X(MOV_R13_RAX, PATCH_NONE, 0, 0x49, 0x89, 0xC5)                             \
  X(MOV_RCX_RBX, PATCH_NONE, 0, 0x48, 0x89, 0xD9)                             \
  X(MOV_RCX_R12, PATCH_NONE, 0, 0x4C, 0x89, 0xE1)                             \
  X(MOV_RCX_R13, PATCH_NONE, 0, 0x4C, 0x89, 0xE9)                             \
  X(MOV_RBX_RCX, PATCH_NONE, 0, 0x48, 0x89, 0xCB)                             \
  X(MOV_R12_RCX, PATCH_NONE, 0, 0x49, 0x89, 0xCC)                             \
  X(MOV_R13_RCX, PATCH_NONE, 0, 0x49, 0x89, 0xCD)                             \
  X(MOV_RDX_RBX, PATCH_NONE, 0, 0x48, 0x89, 0xDA)                             \
  X(MOV_RDX_R12, PATCH_NONE, 0, 0x4C, 0x89, 0xE2)                             \
  X(MOV_RDX_R13, PATCH_NONE, 0, 0x4C, 0x89, 0xEA)                             \
  X(MOV_RBX_RDX, PATCH_NONE, 0, 0x48, 0x89, 0xD3)                             \
  X(MOV_R12_RDX, PATCH_NONE, 0, 0x49, 0x89, 0xD4)                             \
  X(MOV_R13_RDX, PATCH_NONE, 0, 0x49, 0x89, 0xD5)                             \
  X(MOV_RDI_RBX, PATCH_NONE, 0, 0x48, 0x89, 0xDF)                             \
  X(MOV_RDI_R12, PATCH_NONE, 0, 0x4C, 0x89, 0xE7)                             \
  X(MOV_RDI_R13, PATCH_NONE, 0, 0x4C, 0x89, 0xEF)                             \
  X(MOV_RBX_RDI, PATCH_NONE, 0, 0x48, 0x89, 0xFB)                             \
  X(MOV_R12_RDI, PATCH_NONE, 0, 0x49, 0x89, 0xFC)                             \
  X(MOV_R13_RDI, PATCH_NONE, 0, 0x49, 0x89, 0xFD)                             \
  X(MOV_RSI_RBX, PATCH_NONE, 0, 0x48, 0x89, 0xDE)                             \
  X(MOV_RSI_R12, PATCH_NONE, 0, 0x4C, 0x89, 0xE6)                             \
  X(MOV_RSI_R13, PATCH_NONE, 0, 0x4C, 0x89, 0xEE)                             \
  X(MOV_RBX_RSI, PATCH_NONE, 0, 0x48, 0x89, 0xF3)                             \
  X(MOV_R12_RSI, PATCH_NONE, 0, 0x49, 0x89, 0xF4)                             \
  X(MOV_R13_RSI, PATCH_NONE, 0, 0x49, 0x89, 0xF5)                             \
  X(MOV_R8_RBX, PATCH_NONE, 0, 0x49, 0x89, 0xD8)                              \
  X(MOV_R8_R12, PATCH_NONE, 0, 0x4D, 0x89, 0xE0)                              \
  X(MOV_R8_R13, PATCH_NONE, 0, 0x4D, 0x89, 0xE8)                              \
  X(MOV_R9_RBX, PATCH_NONE, 0, 0x49, 0x89, 0xD9)                              \
  X(MOV_R9_R12, PATCH_NONE, 0, 0x4D, 0x89, 0xE1)                              \
  X(MOV_R9_R13, PATCH_NONE, 0, 0x4D, 0x89, 0xE9)                              \
  X(MOV_RBX_R8, PATCH_NONE, 0, 0x4C, 0x89, 0xC3)                              \
  X(MOV_R12_R8, PATCH_NONE, 0, 0x4D, 0x89, 0xC4)                              \
  X(MOV_R13_R8, PATCH_NONE, 0, 0x4D, 0x89, 0xC5)                              \
  X(MOV_RBX_R9, PATCH_NONE, 0, 0x4C, 0x89, 0xCB)                              \
  X(MOV_R12_R9, PATCH_NONE, 0, 0x4D, 0x89, 0xCC)                              \
  X(MOV_R13_R9, PATCH_NONE, 0, 0x4D, 0x89, 0xCD)                              \
  X(MOV_RBX_TO_RBP, PATCH_DISP32, 3, 0x48, 0x89, 0x9D, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R12_TO_RBP, PATCH_DISP32, 3, 0x4C, 0x89, 0xA5, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R13_TO_RBP, PATCH_DISP32, 3, 0x4C, 0x89, 0xAD, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_RBX, PATCH_DISP32, 3, 0x48, 0x8B, 0x9D, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_R12, PATCH_DISP32, 3, 0x4C, 0x8B, 0xA5, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_R13, PATCH_DISP32, 3, 0x4C, 0x8B, 0xAD, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_RBX, PATCH_IMM64, 2, 0x48, 0xBB, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_R12, PATCH_IMM64, 2, 0x49, 0xBC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_R13, PATCH_IMM64, 2, 0x49, 0xBD, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  /* --- caller-saved local-pin moves (R10, R11) --- */                       \
  X(MOV_RAX_R10, PATCH_NONE, 0, 0x4C, 0x89, 0xD0)                             \
  X(MOV_RDX_R10, PATCH_NONE, 0, 0x4C, 0x89, 0xD2)                             \
  X(MOV_R8_R10, PATCH_NONE, 0, 0x4D, 0x89, 0xD0)                              \
  X(MOV_R9_R10, PATCH_NONE, 0, 0x4D, 0x89, 0xD1)                              \
  X(MOV_R10_RAX, PATCH_NONE, 0, 0x49, 0x89, 0xC2)                             \
  X(MOV_R10_RDX, PATCH_NONE, 0, 0x49, 0x89, 0xD2)                             \
  X(MOV_R10_R8, PATCH_NONE, 0, 0x4D, 0x89, 0xC2)                              \
  X(MOV_R10_R9, PATCH_NONE, 0, 0x4D, 0x89, 0xCA)                              \
  X(MOV_R10_RDI, PATCH_NONE, 0, 0x49, 0x89, 0xFA)                             \
  X(MOV_R10_RSI, PATCH_NONE, 0, 0x49, 0x89, 0xF2)                             \
  X(MOV_R10_RCX, PATCH_NONE, 0, 0x49, 0x89, 0xCA)                             \
  X(MOV_RAX_R11, PATCH_NONE, 0, 0x4C, 0x89, 0xD8)                             \
  X(MOV_RDX_R11, PATCH_NONE, 0, 0x4C, 0x89, 0xDA)                             \
  X(MOV_R8_R11, PATCH_NONE, 0, 0x4D, 0x89, 0xD8)                              \
  X(MOV_R9_R11, PATCH_NONE, 0, 0x4D, 0x89, 0xD9)                              \
  X(MOV_R11_RAX, PATCH_NONE, 0, 0x49, 0x89, 0xC3)                             \
  X(MOV_R11_RDX, PATCH_NONE, 0, 0x49, 0x89, 0xD3)                             \
  X(MOV_R11_R8, PATCH_NONE, 0, 0x4D, 0x89, 0xC3)                              \
  X(MOV_R11_R9, PATCH_NONE, 0, 0x4D, 0x89, 0xCB)                              \
  X(MOV_R11_RDI, PATCH_NONE, 0, 0x49, 0x89, 0xFB)                             \
  X(MOV_R11_RSI, PATCH_NONE, 0, 0x49, 0x89, 0xF3)                             \
  X(MOV_R11_RCX, PATCH_NONE, 0, 0x49, 0x89, 0xCB)                             \
  X(MOV_R8_RDI, PATCH_NONE, 0, 0x49, 0x89, 0xF8)                              \
  X(MOV_RSI_RCX, PATCH_NONE, 0, 0x48, 0x89, 0xCE)                             \
  X(MOV_RDX_RDI, PATCH_NONE, 0, 0x48, 0x89, 0xFA)                             \
  X(MOV_RDX_RSI, PATCH_NONE, 0, 0x48, 0x89, 0xF2)                             \
  X(PUSH_R12, PATCH_NONE, 0, 0x41, 0x54)                                      \
  X(POP_R12, PATCH_NONE, 0, 0x41, 0x5C)                                       \
  X(PUSH_R13, PATCH_NONE, 0, 0x41, 0x55)                                      \
  X(POP_R13, PATCH_NONE, 0, 0x41, 0x5D)                                       \
  X(PUSH_R14, PATCH_NONE, 0, 0x41, 0x56)                                      \
  X(POP_R14, PATCH_NONE, 0, 0x41, 0x5E)                                       \
  X(PUSH_R15, PATCH_NONE, 0, 0x41, 0x57)                                      \
  X(POP_R15, PATCH_NONE, 0, 0x41, 0x5F)                                       \
  X(PUSH_RBX, PATCH_NONE, 0, 0x53)                                            \
  X(POP_RBX, PATCH_NONE, 0, 0x5B)                                             \
  X(MOV_IMM64_R11, PATCH_IMM64, 2, 0x49, 0xBB, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R10_TO_RBP, PATCH_DISP32, 3, 0x4C, 0x89, 0x95, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R11_TO_RBP, PATCH_DISP32, 3, 0x4C, 0x89, 0x9D, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_R10, PATCH_DISP32, 3, 0x4C, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_R11, PATCH_DISP32, 3, 0x4C, 0x8B, 0x9D, 0x00, 0x00, 0x00, 0x00) \
  /* --- 64-bit immediates --- */                                             \
  X(MOV_IMM64_RAX, PATCH_IMM64, 2, 0x48, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_RCX, PATCH_IMM64, 2, 0x48, 0xB9, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_RDX, PATCH_IMM64, 2, 0x48, 0xBA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_RSI, PATCH_IMM64, 2, 0x48, 0xBE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_RDI, PATCH_IMM64, 2, 0x48, 0xBF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_R8, PATCH_IMM64, 2, 0x49, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_R9, PATCH_IMM64, 2, 0x49, 0xB9, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM64_R10, PATCH_IMM64, 2, 0x49, 0xBA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_IMM32_TO_RCX_MEM, PATCH_IMM32, 3, 0x48, 0xC7, 0x01, 0x00, 0x00, 0x00, 0x00) \
  /* --- ALU with imm32 --- */                                                \
  X(ADD_RAX_IMM32, PATCH_IMM32, 2, 0x48, 0x05, 0x00, 0x00, 0x00, 0x00) \
  X(SUB_RAX_IMM32, PATCH_IMM32, 2, 0x48, 0x2D, 0x00, 0x00, 0x00, 0x00) \
  X(AND_RAX_IMM32, PATCH_IMM32, 2, 0x48, 0x25, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32, PATCH_IMM32, 2, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00) \
  X(OR_RAX_IMM32, PATCH_IMM32, 2, 0x48, 0x0D, 0x00, 0x00, 0x00, 0x00) \
  X(XOR_RAX_IMM32, PATCH_IMM32, 2, 0x48, 0x35, 0x00, 0x00, 0x00, 0x00) \
  X(ADD_EAX_IMM32, PATCH_IMM32, 1, 0x05, 0x00, 0x00, 0x00, 0x00) \
  X(SUB_EAX_IMM32, PATCH_IMM32, 1, 0x2D, 0x00, 0x00, 0x00, 0x00) \
  X(AND_EAX_IMM32, PATCH_IMM32, 1, 0x25, 0x00, 0x00, 0x00, 0x00) \
  X(OR_EAX_IMM32, PATCH_IMM32, 1, 0x0D, 0x00, 0x00, 0x00, 0x00) \
  X(XOR_EAX_IMM32, PATCH_IMM32, 1, 0x35, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32, PATCH_IMM32, 1, 0x3D, 0x00, 0x00, 0x00, 0x00) \
  X(IMUL_RAX_IMM32, PATCH_IMM32, 3, 0x48, 0x69, 0xC0, 0x00, 0x00, 0x00, 0x00) \
  X(IMUL_EAX_IMM32, PATCH_IMM32, 2, 0x69, 0xC0, 0x00, 0x00, 0x00, 0x00) \
  X(ADD_RCX_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xC1, 0x00, 0x00, 0x00, 0x00) \
  X(ADD_RCX_RCX, PATCH_NONE, 0, 0x48, 0x01, 0xC9)                             \
  X(AND_RCX_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xE1, 0x00, 0x00, 0x00, 0x00) \
  X(SUB_RCX_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xE9, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RCX_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xF9, 0x00, 0x00, 0x00, 0x00) \
  X(ADD_RDX_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xC2, 0x00, 0x00, 0x00, 0x00) \
  X(ADD_RDI_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xC7, 0x00, 0x00, 0x00, 0x00) \
  X(AND_RDI_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xE7, 0x00, 0x00, 0x00, 0x00) \
  X(SUB_RSI_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xEE, 0x00, 0x00, 0x00, 0x00) \
  X(ADD_R8_IMM32, PATCH_IMM32, 3, 0x49, 0x81, 0xC0, 0x00, 0x00, 0x00, 0x00) \
  X(ADD_R9_IMM32, PATCH_IMM32, 3, 0x49, 0x81, 0xC1, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RSI_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xFE, 0x00, 0x00, 0x00, 0x00) \
  X(ADD_RSP_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xC4, 0x00, 0x00, 0x00, 0x00) \
  X(SUB_RSP_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xEC, 0x00, 0x00, 0x00, 0x00) \
  X(AND_RSP_IMM32, PATCH_IMM32, 3, 0x48, 0x81, 0xE4, 0x00, 0x00, 0x00, 0x00) \
  /* --- shifts by imm8 --- */                                               \
  X(SHL_RAX_IMM8, PATCH_IMM8, 3, 0x48, 0xC1, 0xE0, 0x00) \
  X(SHR_RAX_IMM8, PATCH_IMM8, 3, 0x48, 0xC1, 0xE8, 0x00) \
  X(SHL_RCX_IMM8, PATCH_IMM8, 3, 0x48, 0xC1, 0xE1, 0x00) \
  X(SAR_RAX_IMM8, PATCH_IMM8, 3, 0x48, 0xC1, 0xF8, 0x00) \
  /* --- rbp-relative loads/stores --- */                                     \
  X(MOV_RBP_TO_RAX, PATCH_DISP32, 3, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_RCX, PATCH_DISP32, 3, 0x48, 0x8B, 0x8D, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_RDX, PATCH_DISP32, 3, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_RSI, PATCH_DISP32, 3, 0x48, 0x8B, 0xB5, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_RDI, PATCH_DISP32, 3, 0x48, 0x8B, 0xBD, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_R8, PATCH_DISP32, 3, 0x4C, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RBP_TO_R9, PATCH_DISP32, 3, 0x4C, 0x8B, 0x8D, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RAX_TO_RBP, PATCH_DISP32, 3, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RCX_TO_RBP, PATCH_DISP32, 3, 0x48, 0x89, 0x8D, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RDX_TO_RBP, PATCH_DISP32, 3, 0x48, 0x89, 0x95, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RSI_TO_RBP, PATCH_DISP32, 3, 0x48, 0x89, 0xB5, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RDI_TO_RBP, PATCH_DISP32, 3, 0x48, 0x89, 0xBD, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R8_TO_RBP, PATCH_DISP32, 3, 0x4C, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R9_TO_RBP, PATCH_DISP32, 3, 0x4C, 0x89, 0x8D, 0x00, 0x00, 0x00, 0x00) \
  /* --- RIP-relative LEA --- */                                              \
  X(LEA_RAX_RBP_DISP, PATCH_DISP32, 3, 0x48, 0x8D, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RIP_RAX, PATCH_REL32, 3, 0x48, 0x8D, 0x05, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RIP_RCX, PATCH_REL32, 3, 0x48, 0x8D, 0x0D, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RIP_RDX, PATCH_REL32, 3, 0x48, 0x8D, 0x15, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RIP_RSI, PATCH_REL32, 3, 0x48, 0x8D, 0x35, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RIP_RDI, PATCH_REL32, 3, 0x48, 0x8D, 0x3D, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RIP_R8, PATCH_REL32, 3, 0x4C, 0x8D, 0x05, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RIP_R9, PATCH_REL32, 3, 0x4C, 0x8D, 0x0D, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RIP_R10, PATCH_REL32, 3, 0x4C, 0x8D, 0x15, 0x00, 0x00, 0x00, 0x00) \
  /* --- RIP-relative direct global memory access --- */                    \
  X(MOV_RIP_TO_RAX, PATCH_REL32, 3, 0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RIP_TO_RDX, PATCH_REL32, 3, 0x48, 0x8B, 0x15, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RAX_TO_RIP, PATCH_REL32, 3, 0x48, 0x89, 0x05, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RDX_TO_RIP, PATCH_REL32, 3, 0x48, 0x89, 0x15, 0x00, 0x00, 0x00, 0x00) \
  /* --- ALU reg,reg (64-bit) --- */                                          \
  X(ADD_RAX_RCX, PATCH_NONE, 0, 0x48, 0x01, 0xC8)                             \
  X(SUB_RAX_RCX, PATCH_NONE, 0, 0x48, 0x29, 0xC8)                             \
  X(CMP_RAX_RCX, PATCH_NONE, 0, 0x48, 0x39, 0xC8)                             \
  X(CMP_RAX_RDX, PATCH_NONE, 0, 0x48, 0x39, 0xD0)                             \
  X(AND_RAX_RCX, PATCH_NONE, 0, 0x48, 0x21, 0xC8)                             \
  X(OR_RAX_RCX, PATCH_NONE, 0, 0x48, 0x09, 0xC8)                              \
  X(XOR_RAX_RCX, PATCH_NONE, 0, 0x48, 0x31, 0xC8)                             \
  X(XOR_RAX_RAX, PATCH_NONE, 0, 0x48, 0x31, 0xC0)                             \
  X(ADD_RAX_RDX, PATCH_NONE, 0, 0x48, 0x01, 0xD0)                             \
  X(SUB_RAX_RDX, PATCH_NONE, 0, 0x48, 0x29, 0xD0)                             \
  X(AND_RAX_RDX, PATCH_NONE, 0, 0x48, 0x21, 0xD0)                             \
  X(OR_RAX_RDX, PATCH_NONE, 0, 0x48, 0x09, 0xD0)                              \
  X(XOR_RAX_RDX, PATCH_NONE, 0, 0x48, 0x31, 0xD0)                             \
  X(IMUL_RAX_RDX, PATCH_NONE, 0, 0x48, 0x0F, 0xAF, 0xC2)                      \
  X(ADD_EAX_EDX, PATCH_NONE, 0, 0x01, 0xD0)                                   \
  X(SUB_EAX_EDX, PATCH_NONE, 0, 0x29, 0xD0)                                   \
  X(AND_EAX_EDX, PATCH_NONE, 0, 0x21, 0xD0)                                   \
  X(OR_EAX_EDX, PATCH_NONE, 0, 0x09, 0xD0)                                    \
  X(XOR_EAX_EDX, PATCH_NONE, 0, 0x31, 0xD0)                                   \
  X(IMUL_EAX_EDX, PATCH_NONE, 0, 0x0F, 0xAF, 0xC2)                            \
  X(TEST_RAX_RAX, PATCH_NONE, 0, 0x48, 0x85, 0xC0)                            \
  X(TEST_RCX_RCX, PATCH_NONE, 0, 0x48, 0x85, 0xC9)                            \
  X(TEST_RDX_RDX, PATCH_NONE, 0, 0x48, 0x85, 0xD2)                            \
  X(TEST_RDI_RDI, PATCH_NONE, 0, 0x48, 0x85, 0xFF)                            \
  X(TEST_RSI_RSI, PATCH_NONE, 0, 0x48, 0x85, 0xF6)                            \
  X(IMUL_RAX_RCX, PATCH_NONE, 0, 0x48, 0x0F, 0xAF, 0xC1)                      \
  X(NEG_RAX, PATCH_NONE, 0, 0x48, 0xF7, 0xD8)                                 \
  X(NOT_RAX, PATCH_NONE, 0, 0x48, 0xF7, 0xD0)                                 \
  X(NEG_RDI, PATCH_NONE, 0, 0x48, 0xF7, 0xDF)                                 \
  X(IDIV_RCX, PATCH_NONE, 0, 0x48, 0xF7, 0xF9)                                \
  X(DIV_RCX, PATCH_NONE, 0, 0x48, 0xF7, 0xF1)                                 \
  X(SHL_RAX_CL, PATCH_NONE, 0, 0x48, 0xD3, 0xE0)                              \
  X(SHR_RAX_CL, PATCH_NONE, 0, 0x48, 0xD3, 0xE8)                              \
  X(SAR_RAX_CL, PATCH_NONE, 0, 0x48, 0xD3, 0xF8)                              \
  /* --- ALU reg,reg (32-bit) --- */                                          \
  X(ADD_EAX_ECX, PATCH_NONE, 0, 0x01, 0xC8)                                   \
  X(SUB_EAX_ECX, PATCH_NONE, 0, 0x29, 0xC8)                                   \
  X(CMP_EAX_ECX, PATCH_NONE, 0, 0x39, 0xC8)                                   \
  X(AND_EAX_ECX, PATCH_NONE, 0, 0x21, 0xC8)                                   \
  X(OR_EAX_ECX, PATCH_NONE, 0, 0x09, 0xC8)                                    \
  X(XOR_EAX_ECX, PATCH_NONE, 0, 0x31, 0xC8)                                   \
  X(TEST_EAX_EAX, PATCH_NONE, 0, 0x85, 0xC0)                                  \
  X(IMUL_EAX_ECX, PATCH_NONE, 0, 0x0F, 0xAF, 0xC1)                            \
  X(NEG_EAX, PATCH_NONE, 0, 0xF7, 0xD8)                                       \
  X(NOT_EAX, PATCH_NONE, 0, 0xF7, 0xD0)                                       \
  X(IDIV_ECX, PATCH_NONE, 0, 0xF7, 0xF9)                                      \
  X(DIV_ECX, PATCH_NONE, 0, 0xF7, 0xF1)                                       \
  X(SHL_EAX_CL, PATCH_NONE, 0, 0xD3, 0xE0)                                    \
  X(SHR_EAX_CL, PATCH_NONE, 0, 0xD3, 0xE8)                                    \
  X(SAR_EAX_CL, PATCH_NONE, 0, 0xD3, 0xF8)                                    \
  /* --- cross-register ALU / compares --- */                                 \
  X(ADD_RSI_RAX, PATCH_NONE, 0, 0x48, 0x01, 0xC6)                             \
  X(ADD_RSI_RDX, PATCH_NONE, 0, 0x48, 0x01, 0xD6)                             \
  X(ADD_RSI_RCX, PATCH_NONE, 0, 0x48, 0x01, 0xCE)                             \
  X(ADD_RAX_R8, PATCH_NONE, 0, 0x4C, 0x01, 0xC0)                              \
  X(ADD_RDX_RCX, PATCH_NONE, 0, 0x48, 0x01, 0xCA)                             \
  X(ADD_RDX_RAX, PATCH_NONE, 0, 0x48, 0x01, 0xC2)                             \
  X(ADD_R8_RAX, PATCH_NONE, 0, 0x49, 0x01, 0xC0)                              \
  X(SUB_RDX_RSI, PATCH_NONE, 0, 0x48, 0x29, 0xF2)                             \
  X(CMP_RCX_RAX, PATCH_NONE, 0, 0x48, 0x39, 0xC1)                             \
  X(CMP_RSI_R9, PATCH_NONE, 0, 0x4C, 0x39, 0xCE)                              \
  X(CMP_RSI_RDX, PATCH_NONE, 0, 0x48, 0x39, 0xD6)                             \
  X(CMP_R10_R11, PATCH_NONE, 0, 0x4D, 0x39, 0xDA)                             \
  X(CMP_RCX_R11, PATCH_NONE, 0, 0x4C, 0x39, 0xD9)                             \
  X(CMP_EAX_EDX, PATCH_NONE, 0, 0x39, 0xD0)                                   \
  /* --- memory dereferences --- */                                           \
  X(MOV_RAX_PTR_TO_RAX, PATCH_NONE, 0, 0x48, 0x8B, 0x00)                      \
  X(MOV_RAX_MEM_TO_RSI, PATCH_NONE, 0, 0x48, 0x8B, 0x30)                      \
  X(MOV_RCX_PTR_TO_RAX, PATCH_NONE, 0, 0x48, 0x8B, 0x01)                      \
  X(MOV_RCX_PTR_TO_RCX, PATCH_NONE, 0, 0x48, 0x8B, 0x09)                      \
  X(MOV_RCX_PTR_TO_RDX, PATCH_NONE, 0, 0x48, 0x8B, 0x11)                      \
  X(MOV_RAX_DISP_TO_RAX, PATCH_DISP32, 3, 0x48, 0x8B, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RCX_DISP_TO_RAX, PATCH_DISP32, 3, 0x48, 0x8B, 0x81, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RAX_DISP8_8_TO_RAX, PATCH_NONE, 0, 0x48, 0x8B, 0x40, 0x08)             \
  X(MOV_RAX_DISP8_8_TO_RDX, PATCH_NONE, 0, 0x48, 0x8B, 0x50, 0x08)             \
  X(MOV_RCX_DISP8_8_TO_RDX, PATCH_NONE, 0, 0x48, 0x8B, 0x51, 0x08)             \
  X(MOV_RDX_TO_RAX_MEM, PATCH_NONE, 0, 0x48, 0x89, 0x10)                      \
  X(MOV_RCX_TO_RAX_MEM, PATCH_NONE, 0, 0x48, 0x89, 0x08)                      \
  X(MOV_RAX_TO_RCX_MEM, PATCH_NONE, 0, 0x48, 0x89, 0x01)                      \
  X(MOV_RSI_TO_RCX_MEM, PATCH_NONE, 0, 0x48, 0x89, 0x31)                      \
  X(MOV_RSI_TO_RDX_MEM, PATCH_NONE, 0, 0x48, 0x89, 0x32)                      \
  X(MOV_RDX_TO_RAX_DISP8, PATCH_NONE, 0, 0x48, 0x89, 0x50, 0x08)               \
  X(MOV_RAX_TO_R8_MEM, PATCH_NONE, 0, 0x49, 0x89, 0x00)                       \
  X(MOV_RAX_TO_R8_DISP32, PATCH_DISP32, 3, 0x49, 0x89, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RDX_TO_R8_DISP32, PATCH_DISP32, 3, 0x49, 0x89, 0x90, 0x00, 0x00, 0x00, 0x00) \
  X(MOV32_RAX_PTR_TO_RAX, PATCH_NONE, 0, 0x8B, 0x00)                          \
  X(MOVSXD_RAX_PTR_TO_RAX, PATCH_NONE, 0, 0x48, 0x63, 0x00)                    \
  X(MOVZX8_RAX_PTR_TO_RAX, PATCH_NONE, 0, 0x0F, 0xB6, 0x00)                    \
  X(MOVSX8_RAX_PTR_TO_RAX, PATCH_NONE, 0, 0x48, 0x0F, 0xBE, 0x00)              \
  X(MOVZX16_RAX_PTR_TO_RAX, PATCH_NONE, 0, 0x0F, 0xB7, 0x00)                   \
  X(MOVSX16_RAX_PTR_TO_RAX, PATCH_NONE, 0, 0x48, 0x0F, 0xBF, 0x00)             \
  X(MOV32_RAX_DISP_TO_RAX, PATCH_DISP32, 2, 0x8B, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOVSXD_RAX_DISP_TO_RAX, PATCH_DISP32, 3, 0x48, 0x63, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOVZX8_RAX_DISP_TO_RAX, PATCH_DISP32, 3, 0x0F, 0xB6, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOVSX8_RAX_DISP_TO_RAX, PATCH_DISP32, 4, 0x48, 0x0F, 0xBE, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOVZX16_RAX_DISP_TO_RAX, PATCH_DISP32, 3, 0x0F, 0xB7, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOVSX16_RAX_DISP_TO_RAX, PATCH_DISP32, 4, 0x48, 0x0F, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOV32_RAX_TO_R8_DISP32, PATCH_DISP32, 3, 0x41, 0x89, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOV8_RAX_TO_R8_DISP32, PATCH_DISP32, 3, 0x41, 0x88, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOV16_RAX_TO_R8_DISP32, PATCH_DISP32, 4, 0x66, 0x41, 0x89, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(MOV32_RDX_TO_R8_DISP32, PATCH_DISP32, 3, 0x41, 0x89, 0x90, 0x00, 0x00, 0x00, 0x00) \
  X(MOV8_RDX_TO_R8_DISP32, PATCH_DISP32, 3, 0x41, 0x88, 0x90, 0x00, 0x00, 0x00, 0x00) \
  X(MOV16_RDX_TO_R8_DISP32, PATCH_DISP32, 4, 0x66, 0x41, 0x89, 0x90, 0x00, 0x00, 0x00, 0x00) \
  X(MOV32_RDX_TO_RAX_MEM, PATCH_NONE, 0, 0x89, 0x10)                           \
  X(MOV8_RDX_TO_RAX_MEM, PATCH_NONE, 0, 0x88, 0x10)                            \
  X(MOV16_RDX_TO_RAX_MEM, PATCH_NONE, 0, 0x66, 0x89, 0x10)                     \
  X(MOV_RDI_DISP8_8_TO_RAX, PATCH_NONE, 0, 0x48, 0x8B, 0x47, 0x08)             \
  X(MOV_RDI_DISP8_8_TO_RCX, PATCH_NONE, 0, 0x48, 0x8B, 0x4F, 0x08)             \
  X(MOV_RSI_DISP8_8_TO_RAX, PATCH_NONE, 0, 0x48, 0x8B, 0x46, 0x08)             \
  X(MOV_RSI_DISP8_8_TO_RCX, PATCH_NONE, 0, 0x48, 0x8B, 0x4E, 0x08)             \
  X(MOV_RDI_DISP8_8_TO_R10, PATCH_NONE, 0, 0x4C, 0x8B, 0x57, 0x08)             \
  X(MOV_RSI_DISP8_8_TO_R11, PATCH_NONE, 0, 0x4C, 0x8B, 0x5E, 0x08)             \
  X(MOV_RDI_MEM_TO_R8, PATCH_NONE, 0, 0x4C, 0x8B, 0x07)                       \
  X(MOV_RSI_MEM_TO_R9, PATCH_NONE, 0, 0x4C, 0x8B, 0x0E)                       \
  X(MOV_R8_MEM_TO_RCX, PATCH_NONE, 0, 0x49, 0x8B, 0x08)                       \
  X(MOV_R8_MEM_TO_R9, PATCH_NONE, 0, 0x4D, 0x8B, 0x08)                        \
  X(MOV_R8_MEM_TO_RSI, PATCH_NONE, 0, 0x49, 0x8B, 0x30)                       \
  X(MOV_R8_DISP8_8_TO_RCX, PATCH_NONE, 0, 0x49, 0x8B, 0x48, 0x08)              \
  X(MOV_R8_DISP8_16_TO_RCX, PATCH_NONE, 0, 0x49, 0x8B, 0x48, 0x10)             \
  X(MOV_R8_DISP8_24_TO_RCX, PATCH_NONE, 0, 0x49, 0x8B, 0x48, 0x18)             \
  X(MOV_RDX_DISP8_16_TO_RCX, PATCH_NONE, 0, 0x48, 0x8B, 0x4A, 0x10)             \
  X(MOV_RDX_DISP8_24_TO_RCX, PATCH_NONE, 0, 0x48, 0x8B, 0x4A, 0x18)             \
  X(MOV_R8_DISP8_28_TO_RCX, PATCH_NONE, 0, 0x49, 0x8B, 0x48, 0x1C)             \
  X(MOV_RDX_MEM_TO_RCX, PATCH_NONE, 0, 0x48, 0x8B, 0x0A)                      \
  X(MOV_RDI_TO_RDX_MEM, PATCH_NONE, 0, 0x48, 0x89, 0x3A)                      \
  X(MOVZX_EAX_RDX_PTR, PATCH_NONE, 0, 0x0F, 0xB6, 0x02)                       \
  X(MOVZX_EAX_RAX_PTR, PATCH_NONE, 0, 0x0F, 0xB6, 0x00)                       \
  X(MOVZX_EAX_R8_PTR, PATCH_NONE, 0, 0x41, 0x0F, 0xB6, 0x00)                  \
  X(MOVZX_EDX_R9_PTR, PATCH_NONE, 0, 0x41, 0x0F, 0xB6, 0x11)                  \
  X(MOVZX_EAX_AL, PATCH_NONE, 0, 0x0F, 0xB6, 0xC0)                            \
  X(MOVZX_ECX_CL, PATCH_NONE, 0, 0x0F, 0xB6, 0xC9)                            \
  X(MOV_DL_TO_RSI_MEM, PATCH_NONE, 0, 0x88, 0x16)                             \
  X(LEA_RSP40_RSI, PATCH_NONE, 0, 0x48, 0x8D, 0x74, 0x24, 0x28)               \
  X(LEA_RSP40_RDX, PATCH_NONE, 0, 0x48, 0x8D, 0x54, 0x24, 0x28)               \
  /* --- extern-C aggregate ABI marshalling scratch/memory ops --- */         \
  X(MOV_RAX_RSP_DISP, PATCH_DISP32, 4, 0x48, 0x8B, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R10_RSP_DISP, PATCH_DISP32, 4, 0x4C, 0x8B, 0x94, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RDI_RSP_DISP, PATCH_DISP32, 4, 0x48, 0x8B, 0xBC, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(LEA_RDI_RSP_DISP, PATCH_DISP32, 4, 0x48, 0x8D, 0xBC, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RSI_RSP_DISP, PATCH_DISP32, 4, 0x48, 0x8B, 0xB4, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RDX_RSP_DISP, PATCH_DISP32, 4, 0x48, 0x8B, 0x94, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RCX_RSP_DISP, PATCH_DISP32, 4, 0x48, 0x8B, 0x8C, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R8_RSP_DISP, PATCH_DISP32, 4, 0x4C, 0x8B, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R9_RSP_DISP, PATCH_DISP32, 4, 0x4C, 0x8B, 0x8C, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RAX_RSP_DISP_STORE, PATCH_DISP32, 4, 0x48, 0x89, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RDX_RSP_DISP_STORE, PATCH_DISP32, 4, 0x48, 0x89, 0x94, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV32_RAX_RSP_DISP_STORE, PATCH_DISP32, 3, 0x89, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV8_RAX_RSP_DISP_STORE, PATCH_DISP32, 3, 0x88, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV32_RAX_RSP_DISP, PATCH_DISP32, 3, 0x8B, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOVZX8_RAX_RSP_DISP, PATCH_DISP32, 4, 0x0F, 0xB6, 0x84, 0x24, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RAX_R10_DISP, PATCH_DISP32, 3, 0x49, 0x8B, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RAX_R11_DISP, PATCH_DISP32, 3, 0x49, 0x8B, 0x83, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R11_R10_DISP, PATCH_DISP32, 3, 0x4D, 0x8B, 0x9A, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_R11_R11_DISP, PATCH_DISP32, 3, 0x4D, 0x8B, 0x9B, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RAX_TO_R10_DISP, PATCH_DISP32, 3, 0x49, 0x89, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(MOV_RAX_TO_R11_DISP, PATCH_DISP32, 3, 0x49, 0x89, 0x83, 0x00, 0x00, 0x00, 0x00) \
  /* --- setcc --- */                                                         \
  X(SETE_AL, PATCH_NONE, 0, 0x0F, 0x94, 0xC0)                                 \
  X(SETNE_AL, PATCH_NONE, 0, 0x0F, 0x95, 0xC0)                                \
  X(SETL_AL, PATCH_NONE, 0, 0x0F, 0x9C, 0xC0)                                 \
  X(SETLE_AL, PATCH_NONE, 0, 0x0F, 0x9E, 0xC0)                                \
  X(SETG_AL, PATCH_NONE, 0, 0x0F, 0x9F, 0xC0)                                 \
  X(SETGE_AL, PATCH_NONE, 0, 0x0F, 0x9D, 0xC0)                                \
  X(SETB_AL, PATCH_NONE, 0, 0x0F, 0x92, 0xC0)                                 \
  X(SETBE_AL, PATCH_NONE, 0, 0x0F, 0x96, 0xC0)                                \
  X(SETA_AL, PATCH_NONE, 0, 0x0F, 0x97, 0xC0)                                 \
  X(SETAE_AL, PATCH_NONE, 0, 0x0F, 0x93, 0xC0)                                \
  X(SETP_AL, PATCH_NONE, 0, 0x0F, 0x9A, 0xC0)                                 \
  X(SETNP_AL, PATCH_NONE, 0, 0x0F, 0x9B, 0xC0)                                \
  X(SETP_CL, PATCH_NONE, 0, 0x0F, 0x9A, 0xC1)                                 \
  X(SETNP_CL, PATCH_NONE, 0, 0x0F, 0x9B, 0xC1)                                \
  /* --- branches and calls --- */                                            \
  X(JMP_REL32, PATCH_REL32, 1, 0xE9, 0x00, 0x00, 0x00, 0x00) \
  X(CALL_REL32, PATCH_REL32, 1, 0xE8, 0x00, 0x00, 0x00, 0x00) \
  X(CALL_R11, PATCH_NONE, 0, 0x41, 0xFF, 0xD3) \
  X(JE_REL32, PATCH_REL32, 2, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(JNE_REL32, PATCH_REL32, 2, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(JL_REL32, PATCH_REL32, 2, 0x0F, 0x8C, 0x00, 0x00, 0x00, 0x00) \
  X(JLE_REL32, PATCH_REL32, 2, 0x0F, 0x8E, 0x00, 0x00, 0x00, 0x00) \
  X(JG_REL32, PATCH_REL32, 2, 0x0F, 0x8F, 0x00, 0x00, 0x00, 0x00) \
  X(JGE_REL32, PATCH_REL32, 2, 0x0F, 0x8D, 0x00, 0x00, 0x00, 0x00) \
  X(JB_REL32, PATCH_REL32, 2, 0x0F, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(JBE_REL32, PATCH_REL32, 2, 0x0F, 0x86, 0x00, 0x00, 0x00, 0x00) \
  X(JA_REL32, PATCH_REL32, 2, 0x0F, 0x87, 0x00, 0x00, 0x00, 0x00) \
  X(JAE_REL32, PATCH_REL32, 2, 0x0F, 0x83, 0x00, 0x00, 0x00, 0x00) \
  X(JO_REL32, PATCH_REL32, 2, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(JNO_REL32, PATCH_REL32, 2, 0x0F, 0x81, 0x00, 0x00, 0x00, 0x00) \
  X(JS_REL32, PATCH_REL32, 2, 0x0F, 0x88, 0x00, 0x00, 0x00, 0x00) \
  X(JNS_REL32, PATCH_REL32, 2, 0x0F, 0x89, 0x00, 0x00, 0x00, 0x00) \
  X(JP_REL32, PATCH_REL32, 2, 0x0F, 0x8A, 0x00, 0x00, 0x00, 0x00) \
  /* --- SSE2 scalar double / moves --- */                                    \
  X(MOVQ_XMM0_RAX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xC0)               \
  X(MOVQ_XMM1_RAX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xC8)               \
  X(MOVQ_XMM2_RAX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xD0)               \
  X(MOVQ_XMM3_RAX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xD8)               \
  X(MOVQ_XMM4_RAX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xE0)               \
  X(MOVQ_XMM5_RAX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xE8)               \
  X(MOVQ_XMM6_RAX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xF0)               \
  X(MOVQ_XMM7_RAX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xF8)               \
  X(MOVQ_XMM1_RCX, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x6E, 0xC9)               \
  X(MOVQ_RAX_XMM0, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x7E, 0xC0)               \
  X(MOVQ_RAX_XMM1, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x7E, 0xC8)               \
  X(MOVQ_RAX_XMM2, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x7E, 0xD0)               \
  X(MOVQ_RAX_XMM3, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x7E, 0xD8)               \
  X(MOVQ_RAX_XMM4, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x7E, 0xE0)               \
  X(MOVQ_RAX_XMM5, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x7E, 0xE8)               \
  X(MOVQ_RAX_XMM6, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x7E, 0xF0)               \
  X(MOVQ_RAX_XMM7, PATCH_NONE, 0, 0x66, 0x48, 0x0F, 0x7E, 0xF8)               \
  X(ADDSD_XMM0_XMM1, PATCH_NONE, 0, 0xF2, 0x0F, 0x58, 0xC1)                   \
  X(ADDSD_XMM0_XMM0, PATCH_NONE, 0, 0xF2, 0x0F, 0x58, 0xC0)                   \
  X(SUBSD_XMM0_XMM1, PATCH_NONE, 0, 0xF2, 0x0F, 0x5C, 0xC1)                   \
  X(MULSD_XMM0_XMM1, PATCH_NONE, 0, 0xF2, 0x0F, 0x59, 0xC1)                   \
  X(DIVSD_XMM0_XMM1, PATCH_NONE, 0, 0xF2, 0x0F, 0x5E, 0xC1)                   \
  X(UCOMISD_XMM0_XMM1, PATCH_NONE, 0, 0x66, 0x0F, 0x2E, 0xC1)                 \
  X(CVTSI2SD_XMM0_EAX, PATCH_NONE, 0, 0xF2, 0x0F, 0x2A, 0xC0)                 \
  X(CVTSI2SD_XMM0_RAX, PATCH_NONE, 0, 0xF2, 0x48, 0x0F, 0x2A, 0xC0)           \
  X(CVTTSD2SI_RAX_XMM0, PATCH_NONE, 0, 0xF2, 0x48, 0x0F, 0x2C, 0xC0)       \
  X(UCOMISD_XMM0_XMM0, PATCH_NONE, 0, 0x66, 0x0F, 0x2E, 0xC0)                 \
  X(CVTSD2SS_XMM0_XMM0, PATCH_NONE, 0, 0xF2, 0x0F, 0x5A, 0xC0)                \
  X(CVTSS2SD_XMM0_XMM0, PATCH_NONE, 0, 0xF3, 0x0F, 0x5A, 0xC0)

/* Fused pre-encoded stubs with up to four patch holes.  Each entry gives the
 * name followed by (kind, offset) pairs for four holes (PATCH_NONE, 0 pads
 * unused holes) and then the raw template bytes.  These combine hot
 * multi-instruction sequences (immediate compare + conditional branch,
 * compare + branch, and load-local/op-immediate/store-local) into a single
 * template copy; multi-hole fixups (branch rel32, trap rel32) are recorded by
 * the emitter after the copy is placed. */
/* Parameterised fused template entry helpers.  Condition codes follow the
 * FD_CC_* order: E, NE, L, LE, G, GE, B, BE, A, AE. */
#define FD_TPL_CMP_M32_IMM32_BR(nm, jop) \
  X(nm, PATCH_DISP32, 2, PATCH_IMM32, 6, PATCH_REL32, 12, PATCH_NONE, 0, \
    0x81, 0xBD, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, jop, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_CMP_M64_IMM32_BR(nm, jop) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 7, PATCH_REL32, 13, PATCH_NONE, 0, \
    0x48, 0x81, 0xBD, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, jop, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_CMP_M32_M32_BR(nm, jop) \
  X(nm, PATCH_DISP32, 2, PATCH_DISP32, 8, PATCH_REL32, 14, PATCH_NONE, 0, \
    0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x3B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x0F, jop, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_CMP_M64_M64_BR(nm, jop) \
  X(nm, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_REL32, 16, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x3B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x0F, jop, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(nm, jop) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 10, PATCH_REL32, 16, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x00, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, jop, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_CMP_M32_IMM32_SET(nm, sop) \
  X(nm, PATCH_DISP32, 2, PATCH_IMM32, 7, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_M64_IMM32_SET(nm, sop) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_M32_M32_SET(nm, sop) \
  X(nm, PATCH_DISP32, 2, PATCH_DISP32, 8, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x3B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_M64_M64_SET(nm, sop) \
  X(nm, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x3B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_EAX_IMM32_SET(nm, sop) \
  X(nm, PATCH_IMM32, 1, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_RAX_IMM32_SET(nm, sop) \
  X(nm, PATCH_IMM32, 2, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_EAX_ECX_SET(nm, sop) \
  X(nm, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x39, 0xC8, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_RAX_RCX_SET(nm, sop) \
  X(nm, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x39, 0xC8, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_EAX_EDX_SET(nm, sop) \
  X(nm, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x39, 0xD0, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_CMP_RAX_RDX_SET(nm, sop) \
  X(nm, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x39, 0xD0, 0x0F, sop, 0xC0, 0x0F, 0xB6, 0xC0)
#define FD_TPL_FLI_I32_U(nm, opb) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 8, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, opb, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_FLI_I64_U(nm, opb) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, opb, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_FLI_I32_S(nm, opb) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 8, PATCH_REL32, 14, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, opb, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x63, 0xC0)
#define FD_TPL_FLI_I64_S(nm, opb) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_REL32, 15, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, opb, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_FLI_I32_US(nm, opb) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 8, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, opb, 0x00, 0x00, 0x00, 0x00, 0x48, 0x63, 0xC0)
#define FD_TPL_FLI_MUL32_S(nm) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_REL32, 15, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x69, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x63, 0xC0)
#define FD_TPL_FLI_MUL32_U(nm) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x69, 0xC0, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_FLI_MUL64_S(nm) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 10, PATCH_REL32, 16, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x69, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_FLI_MUL64_U(nm) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM32, 10, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x69, 0xC0, 0x00, 0x00, 0x00, 0x00)
#define FD_TPL_FLI_SHIFT_U(nm, opb) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM8, 10, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0xC1, opb, 0x00)
#define FD_TPL_FLI_SHIFT_I32S(nm, opb) \
  X(nm, PATCH_DISP32, 3, PATCH_IMM8, 10, PATCH_NONE, 0, PATCH_NONE, 0, \
    0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0xC1, opb, 0x00, 0x48, 0x63, 0xC0)

#define FAST_DEV_FUSED_TEMPLATE_LIST(X)                                      \
  /* --- RIP-relative immediate store to a global slot --- */                \
  X(MOV_IMM32_TO_RIP, PATCH_REL32, 3, PATCH_IMM32, 7, PATCH_NONE, 0,        \
    PATCH_NONE, 0, 0x48, 0xC7, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,   \
    0x00, 0x00)                                                             \
  /* --- fused memory compare/branch, local ops and compare-set --- */       \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JE_REL32, 0x84) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JNE_REL32, 0x85) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JL_REL32, 0x8c) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JLE_REL32, 0x8e) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JG_REL32, 0x8f) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JGE_REL32, 0x8d) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JB_REL32, 0x82) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JBE_REL32, 0x86) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JA_REL32, 0x87) \
  FD_TPL_CMP_M32_IMM32_BR(CMP_M32_IMM32_JAE_REL32, 0x83) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JE_REL32, 0x84) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JNE_REL32, 0x85) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JL_REL32, 0x8c) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JLE_REL32, 0x8e) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JG_REL32, 0x8f) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JGE_REL32, 0x8d) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JB_REL32, 0x82) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JBE_REL32, 0x86) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JA_REL32, 0x87) \
  FD_TPL_CMP_M64_IMM32_BR(CMP_M64_IMM32_JAE_REL32, 0x83) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JE_REL32, 0x84) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JNE_REL32, 0x85) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JL_REL32, 0x8c) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JLE_REL32, 0x8e) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JG_REL32, 0x8f) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JGE_REL32, 0x8d) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JB_REL32, 0x82) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JBE_REL32, 0x86) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JA_REL32, 0x87) \
  FD_TPL_CMP_M32_M32_BR(CMP_M32_M32_JAE_REL32, 0x83) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JE_REL32, 0x84) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JNE_REL32, 0x85) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JL_REL32, 0x8c) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JLE_REL32, 0x8e) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JG_REL32, 0x8f) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JGE_REL32, 0x8d) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JB_REL32, 0x82) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JBE_REL32, 0x86) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JA_REL32, 0x87) \
  FD_TPL_CMP_M64_M64_BR(CMP_M64_M64_JAE_REL32, 0x83) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JE_REL32, 0x84) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JNE_REL32, 0x85) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JL_REL32, 0x8c) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JLE_REL32, 0x8e) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JG_REL32, 0x8f) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JGE_REL32, 0x8d) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JB_REL32, 0x82) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JBE_REL32, 0x86) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JA_REL32, 0x87) \
  FD_TPL_ENUM_TAG_LOCAL_IMM32_BR(ENUM_TAG_LOCAL_IMM32_JAE_REL32, 0x83) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETE_RAX, 0x94) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETNE_RAX, 0x95) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETL_RAX, 0x9c) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETG_RAX, 0x9f) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETB_RAX, 0x92) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETBE_RAX, 0x96) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETA_RAX, 0x97) \
  FD_TPL_CMP_M32_IMM32_SET(CMP_M32_IMM32_SETAE_RAX, 0x93) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETE_RAX, 0x94) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETNE_RAX, 0x95) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETL_RAX, 0x9c) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETG_RAX, 0x9f) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETB_RAX, 0x92) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETBE_RAX, 0x96) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETA_RAX, 0x97) \
  FD_TPL_CMP_M64_IMM32_SET(CMP_M64_IMM32_SETAE_RAX, 0x93) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETE_RAX, 0x94) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETNE_RAX, 0x95) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETL_RAX, 0x9c) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETG_RAX, 0x9f) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETB_RAX, 0x92) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETBE_RAX, 0x96) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETA_RAX, 0x97) \
  FD_TPL_CMP_M32_M32_SET(CMP_M32_M32_SETAE_RAX, 0x93) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETE_RAX, 0x94) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETNE_RAX, 0x95) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETL_RAX, 0x9c) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETG_RAX, 0x9f) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETB_RAX, 0x92) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETBE_RAX, 0x96) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETA_RAX, 0x97) \
  FD_TPL_CMP_M64_M64_SET(CMP_M64_M64_SETAE_RAX, 0x93) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETE_RAX, 0x94) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETNE_RAX, 0x95) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETL_RAX, 0x9c) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETG_RAX, 0x9f) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETB_RAX, 0x92) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETBE_RAX, 0x96) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETA_RAX, 0x97) \
  FD_TPL_CMP_EAX_IMM32_SET(CMP_EAX_IMM32_SETAE_RAX, 0x93) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETE_RAX, 0x94) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETNE_RAX, 0x95) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETL_RAX, 0x9c) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETG_RAX, 0x9f) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETB_RAX, 0x92) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETBE_RAX, 0x96) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETA_RAX, 0x97) \
  FD_TPL_CMP_RAX_IMM32_SET(CMP_RAX_IMM32_SETAE_RAX, 0x93) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETE_RAX, 0x94) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETNE_RAX, 0x95) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETL_RAX, 0x9c) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETG_RAX, 0x9f) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETB_RAX, 0x92) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETBE_RAX, 0x96) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETA_RAX, 0x97) \
  FD_TPL_CMP_EAX_ECX_SET(CMP_EAX_ECX_SETAE_RAX, 0x93) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETE_RAX, 0x94) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETNE_RAX, 0x95) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETL_RAX, 0x9c) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETG_RAX, 0x9f) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETB_RAX, 0x92) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETBE_RAX, 0x96) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETA_RAX, 0x97) \
  FD_TPL_CMP_RAX_RCX_SET(CMP_RAX_RCX_SETAE_RAX, 0x93) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETE_RAX, 0x94) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETNE_RAX, 0x95) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETL_RAX, 0x9c) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETG_RAX, 0x9f) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETB_RAX, 0x92) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETBE_RAX, 0x96) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETA_RAX, 0x97) \
  FD_TPL_CMP_EAX_EDX_SET(CMP_EAX_EDX_SETAE_RAX, 0x93) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETE_RAX, 0x94) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETNE_RAX, 0x95) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETL_RAX, 0x9c) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETLE_RAX, 0x9e) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETG_RAX, 0x9f) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETGE_RAX, 0x9d) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETB_RAX, 0x92) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETBE_RAX, 0x96) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETA_RAX, 0x97) \
  FD_TPL_CMP_RAX_RDX_SET(CMP_RAX_RDX_SETAE_RAX, 0x93) \
  X(LOAD_LOCAL_ENUM_TAG, PATCH_DISP32, 3, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x00, 0x48, 0x63, 0xC0) \
  X(LOAD_LOCAL_LOAD_DISP, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x80, 0x00, 0x00, 0x00, 0x00) \
  X(TEST_RAX_RAX_JE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x85, 0xC0, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(TEST_RAX_RAX_JNE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x85, 0xC0, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(TEST_RDX_RDX_JE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x85, 0xD2, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(TEST_RDX_RDX_JNE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x85, 0xD2, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  FD_TPL_FLI_I32_S(FLI_ADD_I32, 0x05) \
  FD_TPL_FLI_I32_U(FLI_ADD_U32, 0x05) \
  FD_TPL_FLI_I64_S(FLI_ADD_I64, 0x05) \
  FD_TPL_FLI_I64_U(FLI_ADD_U64, 0x05) \
  FD_TPL_FLI_I32_S(FLI_SUB_I32, 0x2d) \
  FD_TPL_FLI_I32_U(FLI_SUB_U32, 0x2d) \
  FD_TPL_FLI_I64_S(FLI_SUB_I64, 0x2d) \
  FD_TPL_FLI_I64_U(FLI_SUB_U64, 0x2d) \
  FD_TPL_FLI_MUL32_S(FLI_MUL_I32) \
  FD_TPL_FLI_MUL32_U(FLI_MUL_U32) \
  FD_TPL_FLI_MUL64_S(FLI_MUL_I64) \
  FD_TPL_FLI_MUL64_U(FLI_MUL_U64) \
  FD_TPL_FLI_I32_US(FLI_AND_I32, 0x25) \
  FD_TPL_FLI_I32_U(FLI_AND_U32, 0x25) \
  FD_TPL_FLI_I64_U(FLI_AND_I64, 0x25) \
  FD_TPL_FLI_I64_U(FLI_AND_U64, 0x25) \
  FD_TPL_FLI_I32_US(FLI_OR_I32, 0x0d) \
  FD_TPL_FLI_I32_U(FLI_OR_U32, 0x0d) \
  FD_TPL_FLI_I64_U(FLI_OR_I64, 0x0d) \
  FD_TPL_FLI_I64_U(FLI_OR_U64, 0x0d) \
  FD_TPL_FLI_I32_US(FLI_XOR_I32, 0x35) \
  FD_TPL_FLI_I32_U(FLI_XOR_U32, 0x35) \
  FD_TPL_FLI_I64_U(FLI_XOR_I64, 0x35) \
  FD_TPL_FLI_I64_U(FLI_XOR_U64, 0x35) \
  FD_TPL_FLI_SHIFT_I32S(FLI_SHL_I32, 0xE0) \
  X(FLI_SHL_U32, PATCH_DISP32, 3, PATCH_IMM8, 10, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0xC1, 0xE0, 0x00, 0x89, 0xC0) \
  FD_TPL_FLI_SHIFT_U(FLI_SHL_I64, 0xE0) \
  FD_TPL_FLI_SHIFT_U(FLI_SHL_U64, 0xE0) \
  FD_TPL_FLI_SHIFT_I32S(FLI_SHR_I32, 0xF8) \
  FD_TPL_FLI_SHIFT_U(FLI_SHR_U32, 0xE8) \
  FD_TPL_FLI_SHIFT_U(FLI_SHR_I64, 0xF8) \
  FD_TPL_FLI_SHIFT_U(FLI_SHR_U64, 0xE8) \
  /* --- immediate memory stores / fused compare-branch --- */               \
  X(MOV_IMM32_TO_RBP, PATCH_DISP32, 3, PATCH_IMM32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0xC7, 0x85, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00) \
  X(COPY_LOCAL_LOCAL, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JE_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JNE_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JL_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x8c, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JGE_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x8d, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JLE_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x8e, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JG_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x8f, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JB_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JAE_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x83, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JBE_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x86, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_IMM32_JA_REL32, PATCH_IMM32, 1, PATCH_REL32, 7, PATCH_NONE, 0, PATCH_NONE, 0, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x87, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JE_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JNE_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JL_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x8c, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JGE_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x8d, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JLE_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x8e, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JG_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x8f, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JB_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JAE_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x83, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JBE_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x86, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_IMM32_JA_REL32, PATCH_IMM32, 2, PATCH_REL32, 8, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x87, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JNE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JL_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x8c, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JGE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x8d, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JLE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x8e, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JG_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x8f, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JB_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JAE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x83, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JBE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x86, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_ECX_JA_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xC8, 0x0F, 0x87, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JNE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JL_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x8c, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JGE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x8d, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JLE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x8e, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JG_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x8f, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JB_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JAE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x83, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JBE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x86, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RCX_JA_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xC8, 0x0F, 0x87, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JNE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JL_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x8c, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JGE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x8d, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JLE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x8e, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JG_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x8f, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JB_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JAE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x83, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JBE_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x86, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_RAX_RDX_JA_REL32, PATCH_REL32, 5, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x48, 0x39, 0xD0, 0x0F, 0x87, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JNE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JL_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x8c, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JGE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x8d, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JLE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x8e, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JG_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x8f, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JB_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x82, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JAE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x83, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JBE_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x86, 0x00, 0x00, 0x00, 0x00) \
  X(CMP_EAX_EDX_JA_REL32, PATCH_REL32, 4, PATCH_NONE, 0, PATCH_NONE, 0, PATCH_NONE, 0, 0x39, 0xD0, 0x0F, 0x87, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_ADD_I32, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_REL32, 18, PATCH_DISP32, 28, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x01, 0xD0, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x63, 0xC0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_ADD_U32, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_DISP32, 19, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x01, 0xD0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_SUB_I32, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_REL32, 18, PATCH_DISP32, 28, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x29, 0xD0, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x63, 0xC0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_SUB_U32, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_DISP32, 19, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x29, 0xD0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_MUL_I32, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_REL32, 19, PATCH_DISP32, 29, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xAF, 0xC2, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x63, 0xC0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_MUL_U32, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_DISP32, 20, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xAF, 0xC2, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_ADD_I64, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_REL32, 19, PATCH_DISP32, 26, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x48, 0x01, 0xD0, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_SUB_I64, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_REL32, 19, PATCH_DISP32, 26, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x48, 0x29, 0xD0, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_MUL_I64, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_REL32, 20, PATCH_DISP32, 27, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x48, 0x0F, 0xAF, 0xC2, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_ADD_U64, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_DISP32, 20, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x48, 0x01, 0xD0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_SUB_U64, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_DISP32, 20, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x48, 0x29, 0xD0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLLOS_MUL_U64, PATCH_DISP32, 3, PATCH_DISP32, 10, PATCH_DISP32, 21, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x95, 0x00, 0x00, 0x00, 0x00, 0x48, 0x0F, 0xAF, 0xC2, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  /* --- fused load-local / integer op-immediate / store-local --- */        \
  X(FLOS_ADD_I32, PATCH_DISP32, 3, PATCH_IMM32, 8, PATCH_REL32, 14, PATCH_DISP32, 24, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x63, 0xC0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLOS_SUB_I32, PATCH_DISP32, 3, PATCH_IMM32, 8, PATCH_REL32, 14, PATCH_DISP32, 24, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x2D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x63, 0xC0, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLOS_ADD_U32, PATCH_DISP32, 3, PATCH_IMM32, 8, PATCH_DISP32, 15, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLOS_SUB_U32, PATCH_DISP32, 3, PATCH_IMM32, 8, PATCH_DISP32, 15, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x2D, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLOS_ADD_I64, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_REL32, 15, PATCH_DISP32, 22, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x05, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLOS_SUB_I64, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_REL32, 15, PATCH_DISP32, 22, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x2D, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLOS_ADD_U64, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_DISP32, 16, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x05, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00) \
  X(FLOS_SUB_U64, PATCH_DISP32, 3, PATCH_IMM32, 9, PATCH_DISP32, 16, PATCH_NONE, 0, 0x48, 0x8B, 0x85, 0x00, 0x00, 0x00, 0x00, 0x48, 0x2D, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x85, 0x00, 0x00, 0x00, 0x00)

typedef enum FastTpl {
#define X(name, kind, off, ...) TPL_##name,
  FAST_DEV_TEMPLATE_LIST(X)
#undef X
#define X(name, k0, o0, k1, o1, k2, o2, k3, o3, ...) TPL_##name,
  FAST_DEV_FUSED_TEMPLATE_LIST(X)
#undef X
  TPL_COUNT
} FastTpl;

#define X(name, kind, off, ...)                                               \
  static const uint8_t k_##name[] = {__VA_ARGS__};
FAST_DEV_TEMPLATE_LIST(X)
#undef X
#define X(name, k0, o0, k1, o1, k2, o2, k3, o3, ...)                          \
  static const uint8_t k_##name[] = {__VA_ARGS__};
FAST_DEV_FUSED_TEMPLATE_LIST(X)
#undef X

typedef struct FastTemplate {
  const char *name;
  const uint8_t *bytes;
  size_t len;
  uint8_t npatch;
  uint8_t patch[4];
  uint8_t patch_off[4];
} FastTemplate;

#define FD_ENTRY_NONE(k) 1
#define FD_NPATCH4(k0, k1, k2, k3)                                            \
  (((k0) != PATCH_NONE ? 1 : 0) + ((k1) != PATCH_NONE ? 1 : 0) +             \
   ((k2) != PATCH_NONE ? 1 : 0) + ((k3) != PATCH_NONE ? 1 : 0))

#define X(name, kind, off, ...)                                               \
  {#name, k_##name, sizeof(k_##name),                                        \
   (uint8_t)FD_NPATCH4(kind, PATCH_NONE, PATCH_NONE, PATCH_NONE),             \
   {(uint8_t)(kind), 0, 0, 0}, {(uint8_t)(off), 0, 0, 0}},
static const FastTemplate k_templates[] = {FAST_DEV_TEMPLATE_LIST(X)
#undef X
#define X(name, k0, o0, k1, o1, k2, o2, k3, o3, ...)                          \
  {#name, k_##name, sizeof(k_##name), (uint8_t)FD_NPATCH4(k0, k1, k2, k3),   \
   {(uint8_t)(k0), (uint8_t)(k1), (uint8_t)(k2), (uint8_t)(k3)},              \
   {(uint8_t)(o0), (uint8_t)(o1), (uint8_t)(o2), (uint8_t)(o3)}},
    FAST_DEV_FUSED_TEMPLATE_LIST(X)
#undef X
};

#define FAST_DEV_TPL_COUNT ((size_t)TPL_COUNT)

/* ---------------------------------------------------------------------- */
/* Growable buffers and low-level patch helpers                           */
/* ---------------------------------------------------------------------- */

typedef struct Buf {
  uint8_t *data;
  size_t len;
  size_t cap;
  int oom; /* sticky allocation/patch failure flag */
} Buf;

static void buf_free(Buf *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
  b->oom = 0;
}

static int buf_reserve(Buf *b, size_t extra) {
  if (b->oom) {
    return -1;
  }
  if (extra > SIZE_MAX - b->len) {
    b->oom = 1;
    return -1;
  }
  size_t need = b->len + extra;
  if (need <= b->cap) {
    return 0;
  }
  size_t cap = b->cap == 0 ? 256u : b->cap;
  while (cap < need) {
    if (cap > SIZE_MAX / 2u) {
      b->oom = 1;
      return -1;
    }
    cap *= 2u;
  }
  uint8_t *grown = (uint8_t *)FD_REALLOC(b->data, cap);
  if (grown == NULL) {
    b->oom = 1;
    return -1;
  }
  b->data = grown;
  b->cap = cap;
  return 0;
}

static int buf_append(Buf *b, const void *src, size_t n) {
  if (n == 0) {
    return 0;
  }
  if (buf_reserve(b, n) != 0) {
    return -1;
  }
  memcpy(b->data + b->len, src, n);
  b->len += n;
  return 0;
}

static int buf_zeros(Buf *b, size_t n) {
  if (n == 0) {
    return 0;
  }
  if (buf_reserve(b, n) != 0) {
    return -1;
  }
  memset(b->data + b->len, 0, n);
  b->len += n;
  return 0;
}

static void buf_u8(Buf *b, uint8_t v) { (void)buf_append(b, &v, 1u); }

static void buf_u16(Buf *b, uint16_t v) {
  uint8_t tmp[2];
  tmp[0] = (uint8_t)(v & 0xffu);
  tmp[1] = (uint8_t)((v >> 8) & 0xffu);
  (void)buf_append(b, tmp, sizeof(tmp));
}

static void buf_u32(Buf *b, uint32_t v) {
  uint8_t tmp[4];
  for (size_t i = 0; i < 4u; i++) {
    tmp[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
  }
  (void)buf_append(b, tmp, sizeof(tmp));
}

static void buf_u64(Buf *b, uint64_t v) {
  uint8_t tmp[8];
  for (size_t i = 0; i < 8u; i++) {
    tmp[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
  }
  (void)buf_append(b, tmp, sizeof(tmp));
}

static void buf_write(Buf *b, size_t off, const void *src, size_t n) {
  if (n == 0u || b->oom) {
    return;
  }
  if (src == NULL || off > b->len || b->len - off < n) {
    b->oom = 1;
    return;
  }
  memcpy(b->data + off, src, n);
}

static void buf_patch16(Buf *b, size_t off, uint16_t v) {
  if (b->oom) {
    return;
  }
  if (off > b->len || b->len - off < 2u) {
    b->oom = 1;
    return;
  }
  b->data[off] = (uint8_t)(v & 0xffu);
  b->data[off + 1u] = (uint8_t)((v >> 8) & 0xffu);
}

static void buf_patch32(Buf *b, size_t off, uint32_t v) {
  if (b->oom) {
    return;
  }
  if (off > b->len || b->len - off < 4u) {
    b->oom = 1;
    return;
  }
  b->data[off] = (uint8_t)(v & 0xffu);
  b->data[off + 1u] = (uint8_t)((v >> 8) & 0xffu);
  b->data[off + 2u] = (uint8_t)((v >> 16) & 0xffu);
  b->data[off + 3u] = (uint8_t)((v >> 24) & 0xffu);
}

static void buf_patch64(Buf *b, size_t off, uint64_t v) {
  if (b->oom) {
    return;
  }
  if (off > b->len || b->len - off < 8u) {
    b->oom = 1;
    return;
  }
  for (size_t i = 0; i < 8u; i++) {
    b->data[off + i] = (uint8_t)((v >> (8u * i)) & 0xffu);
  }
}

/* Overflow-checked alignment helper for layout arithmetic. */
static int align_up_checked(size_t v, size_t align, size_t *out) {
  if (out == NULL || align == 0u) {
    return -1;
  }
  size_t rem = v % align;
  if (rem == 0u) {
    *out = v;
    return 0;
  }
  size_t add = align - rem;
  if (v > SIZE_MAX - add) {
    return -1;
  }
  *out = v + add;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Backend state, symbols, fixups                                         */
/* ---------------------------------------------------------------------- */

typedef enum FixKind {
  FIX_LABEL = 0,
  FIX_CSYM,
  FIX_DATA_RIP
} FixKind;

typedef struct FdFixup {
  FixKind kind;
  size_t off;  /* offset of rel32 field in code buffer */
  size_t id;   /* label id, code-symbol id, or data blob offset */
  int64_t addend;
} FdFixup;

typedef struct FdDataReloc {
  size_t at;     /* offset of 8-byte field in data blob */
  size_t target; /* data blob offset or code symbol id */
  int target_code; /* 1 = target is an FdCodeSym id */
} FdDataReloc;

typedef struct FdCodeSym {
  char *name;
  size_t off;
  int defined;
  int global;
  int is_func;
} FdCodeSym;

typedef struct FdDataSym {
  char *name;
  size_t off; /* offset in combined data buffer */
  size_t size;
  int global;
} FdDataSym;

#define FD_CS_REGS 3u
/* Local-variable pin register codes (0 = not pinned).  1..FD_CS_REGS map to
 * RBX/R12/R13; the remaining codes are caller-saved R10/R11. */
#define FD_PIN_NONE 0u
#define FD_PIN_R10 4u
#define FD_PIN_R11 5u
#define FD_PIN_MAX 5u

typedef struct FdFunc {
  char *name;
  size_t low_off;
  size_t high_off;
  size_t body_off;
  uint32_t decl_line;
  DwarfType ret_type;
  DwarfVarInfo *params;
  size_t n_params;
  DwarfVarInfo *locals;
  size_t n_locals;
  DwarfLexBlock *blocks;
  size_t n_blocks;
  uint32_t saved_regs[FD_CS_REGS];
  uint64_t saved_factored[FD_CS_REGS];
  size_t n_saved;
} FdFunc;

typedef struct FdLineRow {
  size_t off; /* offset within .text/code buffer */
  uint32_t line;
  uint32_t col;
  size_t seq; /* per-function sequence ordinal */
} FdLineRow;

typedef struct FdInsert {
  size_t off;
  uint8_t bytes[7u * FD_CS_REGS];
  size_t len;
} FdInsert;

typedef struct Fd {
  int shared_runtime;
  int emit_view_traps; /* resolve alloc/print/string helpers from shared librt */
  int object_mode; /* ET_REL layout: descriptors in writable .data for PIE/so */
  int compact; /* size-optimised executable: no section table/DWARF metadata */
  Buf code;
  Buf data;
  FdFixup *fixups;
  size_t n_fixups;
  size_t cap_fixups;
  FdInsert *inserts;
  size_t n_inserts;
  size_t cap_inserts;
  FdDataReloc *drelocs;
  size_t n_drelocs;
  size_t cap_drelocs;
  size_t *label_off;
  size_t n_labels;
  size_t cap_labels;
  FdCodeSym *csyms;
  size_t n_csyms;
  size_t cap_csyms;
  FdDataSym *dsyms;
  size_t n_dsyms;
  size_t cap_dsyms;
  LangIrIssueList *issues;
  const char *cur_fn;
  int failed;
  FastDevStats stats;
  /* Deterministic data-blob offsets. */
  size_t *str_data;
  size_t *str_desc;
  size_t *global_off;
  size_t n_strings;
  size_t n_globals;
  /* Combined data buffer split: [0, rodata_len) is the read-only .rodata
   * blob (strings/literals/descriptors), [rodata_len, bss_start) is the
   * file-backed writable .data blob (heap state), and [bss_start, len) is
   * zero-initialised writable .bss (globals). */
  size_t rodata_len;
  size_t bss_start;
  size_t bt_off; /* trailing metadata appended after .bss in data buffer */
  size_t bt_len;
  size_t off_heap_cur;
  size_t off_heap_end;
  size_t off_nl;
  size_t len_nl;
  size_t off_minus;
  size_t off_true;
  size_t len_true;
  size_t off_false;
  size_t len_false;
  size_t off_msg_r0001;
  size_t len_r0001;
  size_t off_msg_r0002;
  size_t len_r0002;
  size_t off_msg_cast_range;
  size_t len_cast_range;
  size_t off_msg_r0003;
  size_t len_r0003;
  size_t off_msg_assert;
  size_t off_msg_contract;
  size_t len_assert;
  size_t len_contract;
  size_t off_msg_oom;
  size_t len_oom;
  size_t off_msg_null;
  size_t len_null;
  size_t off_msg_dangling_view;
  size_t len_dangling_view;
  size_t off_msg_readonly_view;
  size_t len_readonly_view;
  size_t off_code_r0002;
  size_t off_code_r0004;
  size_t off_code_r0005;
  size_t off_code_r0006;
  size_t off_code_r0007;
  /* Automatic shadow-frame descriptors and inline frame-stack state. */
  size_t *frame_desc;
  size_t off_shadow_count;
  size_t off_shadow_frames;
  size_t off_bt_prefix;
  size_t off_bt_modsep;
  size_t off_bt_open;
  size_t off_bt_colon;
  size_t off_bt_close;
  size_t off_bt_null;
  size_t lbl_trap_r0001;
  size_t lbl_trap_r0002;
  size_t lbl_trap_cast;
  size_t lbl_trap_r0003;
  size_t lbl_trap_assert;
  size_t lbl_trap_contract;
  size_t lbl_trap_oom;
  size_t lbl_trap_null;
  size_t lbl_trap_dangling_view;
  size_t lbl_trap_readonly_view;
  /* DWARF .debug_line row collection. */
  const char *source_path;
  FdLineRow *dline_rows;
  size_t n_dline_rows;
  size_t cap_dline_rows;
  size_t *dline_ends;
  size_t n_dline_ends;
  size_t cap_dline_ends;
  /* Source-level function ranges for object .debug_info/.eh_frame. */
  FdFunc *dfuncs;
  size_t n_dfuncs;
  size_t cap_dfuncs;
  DwarfTypePool *type_pool;
  uint32_t *type_map;
  size_t n_type_map;
} Fd;

static void fd_fail(Fd *fd, const char *msg) {
  if (fd->failed) {
    return;
  }
  fd->failed = 1;
  if (fd->issues != NULL) {
    (void)lang_ir_issue_add(fd->issues, "E0000",
                            fd->cur_fn != NULL ? fd->cur_fn : NULL, SIZE_MAX,
                            "fast dev x64 backend: %s", msg);
  }
}

/* Record that the code emitted at [off, fd->code.len) corresponds to the
 * source line/column of the instruction currently being lowered.  Callers
 * only invoke this after an instruction actually emitted bytes, so zero-code
 * instructions (NOP/POP/LABEL/unreachable tail) never create rows. */
static void fd_record_line(Fd *fd, size_t off, uint32_t line, uint32_t col) {
  if (fd->failed || line == 0u || off >= fd->code.len) {
    return;
  }
  if (fd->n_dline_rows > 0u) {
    const FdLineRow *prev = &fd->dline_rows[fd->n_dline_rows - 1u];
    if (prev->seq == fd->n_dline_ends && prev->off == off) {
      return; /* never emit duplicate-address rows */
    }
  }
  if (fd->n_dline_rows == fd->cap_dline_rows) {
    size_t nc = fd->cap_dline_rows == 0u ? 64u : fd->cap_dline_rows * 2u;
    FdLineRow *grown =
        (FdLineRow *)FD_REALLOC(fd->dline_rows, nc * sizeof(FdLineRow));
    if (grown == NULL) {
      fd_fail(fd, "out of memory recording DWARF debug lines");
      return;
    }
    fd->dline_rows = grown;
    fd->cap_dline_rows = nc;
  }
  FdLineRow *row = &fd->dline_rows[fd->n_dline_rows++];
  row->off = off;
  row->line = line;
  row->col = col;
  row->seq = fd->n_dline_ends;
}

/* Close the current function's line sequence at the current code offset. */
static void fd_end_debug_sequence(Fd *fd) {
  if (fd->failed) {
    return;
  }
  if (fd->n_dline_ends == fd->cap_dline_ends) {
    size_t nc = fd->cap_dline_ends == 0u ? 16u : fd->cap_dline_ends * 2u;
    size_t *grown =
        (size_t *)FD_REALLOC(fd->dline_ends, nc * sizeof(size_t));
    if (grown == NULL) {
      fd_fail(fd, "out of memory recording DWARF debug sequences");
      return;
    }
    fd->dline_ends = grown;
    fd->cap_dline_ends = nc;
  }
  fd->dline_ends[fd->n_dline_ends++] = fd->code.len;
}

static int fd_patch_hole(Fd *fd, size_t at, uint8_t kind, uint64_t imm) {
  size_t width = 4u;
  if ((FastPatchKind)kind == PATCH_IMM64) {
    width = 8u;
  } else if ((FastPatchKind)kind == PATCH_IMM8) {
    width = 1u;
  }
  if (at > fd->code.len || fd->code.len - at < width) {
    fd_fail(fd, "internal template patch out of range");
    return 1;
  }
  fd->stats.patched_sites++;
  switch ((FastPatchKind)kind) {
    case PATCH_DISP32:
    case PATCH_IMM32:
    case PATCH_REL32:
      buf_patch32(&fd->code, at, (uint32_t)imm);
      break;
    case PATCH_IMM64:
      buf_patch64(&fd->code, at, imm);
      break;
    case PATCH_IMM8:
      fd->code.data[at] = (uint8_t)(imm & 0xffu);
      break;
    default:
      break;
  }
  if (fd->code.oom) {
    fd_fail(fd, "internal template patch failed");
    return 1;
  }
  return 0;
}

/* Copy one pre-encoded template and patch its holes with `imms[i]`. */
static size_t fd_emit_raw4(Fd *fd, FastTpl tpl, const uint64_t imms[4]) {
  if (fd->failed) {
    return 0;
  }
  const FastTemplate *t = &k_templates[(size_t)tpl];
  size_t start = fd->code.len;
  if (buf_append(&fd->code, t->bytes, t->len) != 0 || fd->code.oom) {
    fd_fail(fd, "out of memory");
    return 0;
  }
  fd->stats.template_copies++;
  for (size_t i = 0; i < (size_t)t->npatch; i++) {
    if (fd_patch_hole(fd, start + (size_t)t->patch_off[i], t->patch[i],
                      imms[i]) != 0) {
      return start;
    }
  }
  return start;
}

static size_t fd_emit_raw(Fd *fd, FastTpl tpl, uint64_t imm) {
  uint64_t imms[4] = {imm, 0, 0, 0};
  return fd_emit_raw4(fd, tpl, imms);
}

static void fd_plain(Fd *fd, FastTpl tpl) { (void)fd_emit_raw(fd, tpl, 0); }

static void fd_disp(Fd *fd, FastTpl tpl, int32_t disp) {
  (void)fd_emit_raw(fd, tpl, (uint64_t)(uint32_t)disp);
}

static void fd_imm32(Fd *fd, FastTpl tpl, uint32_t v) {
  (void)fd_emit_raw(fd, tpl, (uint64_t)v);
}

static void fd_imm64(Fd *fd, FastTpl tpl, uint64_t v) {
  (void)fd_emit_raw(fd, tpl, v);
}

/* Narrow compact native-cell loads/stores (direct x86-64 cell layout). */
static void fd_load_cell_disp(Fd *fd, LangIrNativeSlot slot, int32_t disp) {
  if (slot.width == 8u) {
    fd_disp(fd, TPL_MOV_RAX_DISP_TO_RAX, disp);
  } else if (slot.width == 1u) {
    fd_disp(fd, slot.is_signed != 0u ? TPL_MOVSX8_RAX_DISP_TO_RAX
                                     : TPL_MOVZX8_RAX_DISP_TO_RAX, disp);
  } else if (slot.width == 2u) {
    fd_disp(fd, slot.is_signed != 0u ? TPL_MOVSX16_RAX_DISP_TO_RAX
                                     : TPL_MOVZX16_RAX_DISP_TO_RAX, disp);
  } else if (slot.is_signed != 0u) {
    fd_disp(fd, TPL_MOVSXD_RAX_DISP_TO_RAX, disp);
  } else {
    fd_disp(fd, TPL_MOV32_RAX_DISP_TO_RAX, disp);
  }
}

static void fd_load_cell_ptr(Fd *fd, LangIrNativeSlot slot) {
  if (slot.width == 8u) {
    fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
  } else if (slot.width == 1u) {
    fd_plain(fd, slot.is_signed != 0u ? TPL_MOVSX8_RAX_PTR_TO_RAX
                                      : TPL_MOVZX8_RAX_PTR_TO_RAX);
  } else if (slot.width == 2u) {
    fd_plain(fd, slot.is_signed != 0u ? TPL_MOVSX16_RAX_PTR_TO_RAX
                                      : TPL_MOVZX16_RAX_PTR_TO_RAX);
  } else if (slot.is_signed != 0u) {
    fd_plain(fd, TPL_MOVSXD_RAX_PTR_TO_RAX);
  } else {
    fd_plain(fd, TPL_MOV32_RAX_PTR_TO_RAX);
  }
}

static void fd_store_r8_cell(Fd *fd, int src_rdx, LangIrNativeSlot slot,
                             int32_t disp) {
  if (slot.width == 8u) {
    fd_disp(fd, src_rdx ? TPL_MOV_RDX_TO_R8_DISP32
                        : TPL_MOV_RAX_TO_R8_DISP32, disp);
  } else if (slot.width == 1u) {
    fd_disp(fd, src_rdx ? TPL_MOV8_RDX_TO_R8_DISP32
                        : TPL_MOV8_RAX_TO_R8_DISP32, disp);
  } else if (slot.width == 2u) {
    fd_disp(fd, src_rdx ? TPL_MOV16_RDX_TO_R8_DISP32
                        : TPL_MOV16_RAX_TO_R8_DISP32, disp);
  } else {
    fd_disp(fd, src_rdx ? TPL_MOV32_RDX_TO_R8_DISP32
                        : TPL_MOV32_RAX_TO_R8_DISP32, disp);
  }
}

static void fd_store_rax_mem_cell(Fd *fd, LangIrNativeSlot slot) {
  if (slot.width == 8u) {
    fd_plain(fd, TPL_MOV_RDX_TO_RAX_MEM);
  } else if (slot.width == 1u) {
    fd_plain(fd, TPL_MOV8_RDX_TO_RAX_MEM);
  } else if (slot.width == 2u) {
    fd_plain(fd, TPL_MOV16_RDX_TO_RAX_MEM);
  } else {
    fd_plain(fd, TPL_MOV32_RDX_TO_RAX_MEM);
  }
}

static void fd_imm8(Fd *fd, FastTpl tpl, uint8_t v) {
  (void)fd_emit_raw(fd, tpl, (uint64_t)v);
}

static void fd_add_fixup(Fd *fd, FixKind kind, size_t off, size_t id,
                         int64_t addend) {
  if (fd->failed) {
    return;
  }
  if (fd->n_fixups == fd->cap_fixups) {
    size_t ncap = fd->cap_fixups == 0 ? 64u : fd->cap_fixups * 2u;
    FdFixup *grown = (FdFixup *)FD_REALLOC(fd->fixups, ncap * sizeof(FdFixup));
    if (grown == NULL) {
      fd_fail(fd, "out of memory");
      return;
    }
    fd->fixups = grown;
    fd->cap_fixups = ncap;
  }
  fd->fixups[fd->n_fixups].kind = kind;
  fd->fixups[fd->n_fixups].off = off;
  fd->fixups[fd->n_fixups].id = id;
  fd->fixups[fd->n_fixups].addend = addend;
  fd->n_fixups++;
}

static void fd_emit_label(Fd *fd, FastTpl tpl, size_t label) {
  size_t start = fd_emit_raw(fd, tpl, 0);
  fd_add_fixup(fd, FIX_LABEL,
               start + (size_t)k_templates[(size_t)tpl].patch_off[0], label, 0);
}

static size_t fd_codesym_get(Fd *fd, const char *name) {
  if (fd->failed) {
    return 0;
  }
  for (size_t i = 0; i < fd->n_csyms; i++) {
    if (strcmp(fd->csyms[i].name, name) == 0) {
      return i;
    }
  }
  if (fd->n_csyms == fd->cap_csyms) {
    size_t ncap = fd->cap_csyms == 0 ? 32u : fd->cap_csyms * 2u;
    FdCodeSym *grown =
        (FdCodeSym *)FD_REALLOC(fd->csyms, ncap * sizeof(FdCodeSym));
    if (grown == NULL) {
      fd_fail(fd, "out of memory");
      return 0;
    }
    fd->csyms = grown;
    fd->cap_csyms = ncap;
  }
  size_t n = strlen(name);
  char *copy = (char *)FD_MALLOC(n + 1u);
  if (copy == NULL) {
    fd_fail(fd, "out of memory");
    return 0;
  }
  memcpy(copy, name, n + 1u);
  size_t id = fd->n_csyms++;
  fd->csyms[id].name = copy;
  fd->csyms[id].off = 0;
  fd->csyms[id].defined = 0;
  fd->csyms[id].global = 0;
  fd->csyms[id].is_func = 0;
  return id;
}

static size_t fd_begin_code_ex(Fd *fd, const char *name, int global,
                               int is_func) {
  size_t id = fd_codesym_get(fd, name);
  if (fd->failed) {
    return 0;
  }
  if (fd->csyms[id].defined) {
    fd_fail(fd, "duplicate code symbol");
    return 0;
  }
  fd->csyms[id].off = fd->code.len;
  fd->csyms[id].defined = 1;
  fd->csyms[id].global = global ? 1 : 0;
  fd->csyms[id].is_func = is_func ? 1 : 0;
  return id;
}

static size_t fd_begin_code(Fd *fd, const char *name) {
  return fd_begin_code_ex(fd, name, 0, 1);
}

static void fd_emit_call(Fd *fd, const char *name) {
  size_t id = fd_codesym_get(fd, name);
  if (fd->failed) {
    return;
  }
  size_t start = fd_emit_raw(fd, TPL_CALL_REL32, 0);
  fd_add_fixup(fd, FIX_CSYM,
               start + (size_t)k_templates[(size_t)TPL_CALL_REL32].patch_off[0],
               id, 0);
  fd->stats.call_sites++;
}

static void fd_emit_jmp_code(Fd *fd, const char *name) {
  size_t id = fd_codesym_get(fd, name);
  if (fd->failed) {
    return;
  }
  size_t start = fd_emit_raw(fd, TPL_JMP_REL32, 0);
  fd_add_fixup(fd, FIX_CSYM,
               start + (size_t)k_templates[(size_t)TPL_JMP_REL32].patch_off[0],
               id, 0);
}

static void fd_emit_alloc_call(Fd *fd) {
  if (!fd->shared_runtime) {
    fd_emit_call(fd, "__lang_rt_alloc");
    return;
  }
  fd_emit_call(fd, "lang_rt_alloc");
  size_t start = fd_emit_raw(fd, TPL_TEST_RAX_RAX_JE_REL32, 0);
  fd_add_fixup(fd, FIX_LABEL,
               start + (size_t)k_templates[(size_t)TPL_TEST_RAX_RAX_JE_REL32]
                           .patch_off[0],
               fd->lbl_trap_oom, 0);
}

static void fd_emit_rip(Fd *fd, FastTpl tpl, size_t data_off) {
  size_t start = fd_emit_raw(fd, tpl, 0);
  fd_add_fixup(fd, FIX_DATA_RIP,
               start + (size_t)k_templates[(size_t)tpl].patch_off[0], data_off,
               0);
}

/* RIP-relative memory store of a 32-bit sign-extended immediate (fused
 * two-hole stub: hole 0 is the RIP displacement, hole 1 the immediate). */
static void fd_emit_rip_imm32(Fd *fd, FastTpl tpl, size_t data_off,
                              uint32_t imm) {
  if (fd->failed) {
    return;
  }
  uint64_t imms[4] = {0, (uint64_t)imm, 0, 0};
  size_t start = fd_emit_raw4(fd, tpl, imms);
  /* The 4-byte immediate follows the 4-byte displacement, so the
   * instruction ends 4 bytes later than a plain RIP-relative template. */
  fd_add_fixup(fd, FIX_DATA_RIP,
               start + (size_t)k_templates[(size_t)tpl].patch_off[0], data_off,
               -4);
}

/* RIP-relative load of a code symbol's address (function pointers). */
static void fd_emit_csym_rip(Fd *fd, FastTpl tpl, const char *name) {
  size_t id = fd_codesym_get(fd, name);
  if (fd->failed) {
    return;
  }
  size_t start = fd_emit_raw(fd, tpl, 0);
  fd_add_fixup(fd, FIX_CSYM,
               start + (size_t)k_templates[(size_t)tpl].patch_off[0], id, 0);
}

static size_t fd_label_new(Fd *fd) {
  if (fd->failed) {
    return 0;
  }
  if (fd->n_labels == fd->cap_labels) {
    size_t ncap = fd->cap_labels == 0 ? 64u : fd->cap_labels * 2u;
    size_t *grown = (size_t *)FD_REALLOC(fd->label_off, ncap * sizeof(size_t));
    if (grown == NULL) {
      fd_fail(fd, "out of memory");
      return 0;
    }
    fd->label_off = grown;
    fd->cap_labels = ncap;
  }
  size_t id = fd->n_labels++;
  fd->label_off[id] = SIZE_MAX;
  fd->stats.labels++;
  return id;
}

static void fd_label_def(Fd *fd, size_t id) {
  if (fd->failed || id >= fd->n_labels) {
    return;
  }
  if (fd->label_off[id] != SIZE_MAX) {
    fd_fail(fd, "duplicate internal label definition");
    return;
  }
  fd->label_off[id] = fd->code.len;
}

/* ---------------------------------------------------------------------- */
/* Data blob construction                                                 */
/* ---------------------------------------------------------------------- */

static const char k_msg_r0001[] =
    "lang: runtime error [R0001]: index out of bounds\n";
static const char k_msg_r0002[] =
    "lang: runtime error [R0002]: integer overflow\n";
static const char k_msg_cast_range[] =
    "lang: runtime error [R0002]: cast out of range\n";
static const char k_msg_r0003[] =
    "lang: runtime error [R0003]: divide by zero\n";
static const char k_msg_assert[] =
    "lang: runtime error: assertion failed\n";
static const char k_msg_contract[] =
    "lang: runtime error [R0004]: contract violation\n";
static const char k_msg_oom[] =
    "lang: runtime error: out of memory\n";
static const char k_code_r0002[] = "R0002";
static const char k_code_r0004[] = "R0004";
static const char k_code_r0005[] = "R0005";
static const char k_code_r0006[] = "R0007";
static const char k_code_r0007[] = "R0008";
static const char k_msg_null[] =
    "lang: runtime error [R0005]: null pointer dereference\n";
static const char k_msg_dangling_view[] =
    "lang: runtime error [R0007]: dangling view reference\n";
static const char k_msg_readonly_view[] =
    "lang: runtime error [R0008]: mutation through read-only view\n";
static const char k_rt_msg_dangling_view[] = "dangling view reference";
static const char k_rt_msg_readonly_view[] = "mutation through read-only view";

static size_t fd_data_append(Fd *fd, const void *bytes, size_t len) {
  if (fd->failed) {
    return 0;
  }
  size_t off = fd->data.len;
  if (buf_append(&fd->data, bytes, len) != 0) {
    fd_fail(fd, "out of memory");
    return 0;
  }
  return off;
}

static size_t fd_data_zeros(Fd *fd, size_t len) {
  if (fd->failed) {
    return 0;
  }
  size_t off = fd->data.len;
  if (buf_zeros(&fd->data, len) != 0) {
    fd_fail(fd, "out of memory");
    return 0;
  }
  return off;
}

static void fd_data_align(Fd *fd, size_t align) {
  if (fd->failed) {
    return;
  }
  size_t rem = fd->data.len % align;
  if (rem != 0u) {
    (void)fd_data_zeros(fd, align - rem);
  }
}

static void fd_data_sym_add(Fd *fd, const char *name, size_t off,
                            size_t size) {
  if (fd->failed || name == NULL) {
    return;
  }
  if (fd->n_dsyms == fd->cap_dsyms) {
    size_t ncap = fd->cap_dsyms == 0 ? 32u : fd->cap_dsyms * 2u;
    FdDataSym *grown =
        (FdDataSym *)FD_REALLOC(fd->dsyms, ncap * sizeof(FdDataSym));
    if (grown == NULL) {
      fd_fail(fd, "out of memory");
      return;
    }
    fd->dsyms = grown;
    fd->cap_dsyms = ncap;
  }
  size_t n = strlen(name);
  char *copy = (char *)FD_MALLOC(n + 1u);
  if (copy == NULL) {
    fd_fail(fd, "out of memory");
    return;
  }
  memcpy(copy, name, n + 1u);
  size_t id = fd->n_dsyms++;
  fd->dsyms[id].name = copy;
  fd->dsyms[id].off = off;
  fd->dsyms[id].size = size;
  fd->dsyms[id].global = 0;
}

static size_t fd_data_literal(Fd *fd, const char *name, const void *bytes,
                              size_t len, size_t *out_len) {
  size_t off = fd->data.len;
  size_t stored = len;
  if (len == 0u) {
    (void)fd_data_zeros(fd, 1u);
    stored = 1u;
  } else {
    (void)fd_data_append(fd, bytes, len);
  }
  if (out_len != NULL) {
    *out_len = len;
  }
  if (!fd->failed) {
    fd_data_sym_add(fd, name, off, stored);
  }
  return off;
}

static void fd_add_dreloc(Fd *fd, size_t at, size_t target) {
  if (fd->failed) {
    return;
  }
  if (fd->n_drelocs == fd->cap_drelocs) {
    size_t ncap = fd->cap_drelocs == 0 ? 16u : fd->cap_drelocs * 2u;
    FdDataReloc *grown =
        (FdDataReloc *)FD_REALLOC(fd->drelocs, ncap * sizeof(FdDataReloc));
    if (grown == NULL) {
      fd_fail(fd, "out of memory");
      return;
    }
    fd->drelocs = grown;
    fd->cap_drelocs = ncap;
  }
  fd->drelocs[fd->n_drelocs].at = at;
  fd->drelocs[fd->n_drelocs].target = target;
  fd->drelocs[fd->n_drelocs].target_code = 0;
  fd->n_drelocs++;
}

static void fd_add_dreloc_code(Fd *fd, size_t at, size_t target) {
  if (fd->failed) {
    return;
  }
  fd_add_dreloc(fd, at, target);
  if (!fd->failed && fd->n_drelocs > 0u) {
    fd->drelocs[fd->n_drelocs - 1u].target_code = 1;
  }
}

static uint32_t fn_decl_line(const LangIrFunction *fn);
static const char *fd_debug_file_name(const char *source_path, char *buf,
                                      size_t cap);

static int fd_init_data(Fd *fd, const LangIrModule *mod) {
  for (size_t fi = 0; mod != NULL && fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      LangIrOp op = fn->instrs[ii].op;
      if (op == LIR_BOX_FREE ||
          (op >= LIR_VIEW_NEW && op <= LIR_VIEW_INDEX_SET)) {
        fd->emit_view_traps = 1;
      }
    }
  }
  fd->n_strings = mod->n_strings;
  fd->n_globals = mod->n_globals;
  size_t ns = mod->n_strings == 0 ? 1u : mod->n_strings;
  size_t ng = mod->n_globals == 0 ? 1u : mod->n_globals;
  fd->str_data = (size_t *)FD_MALLOC(ns * sizeof(size_t));
  fd->str_desc = (size_t *)FD_MALLOC(ns * sizeof(size_t));
  fd->global_off = (size_t *)FD_MALLOC(ng * sizeof(size_t));
  fd->frame_desc = (size_t *)FD_MALLOC(
      (mod->n_funcs == 0u ? 1u : mod->n_funcs) * sizeof(size_t));
  if (fd->str_data == NULL || fd->str_desc == NULL ||
      fd->global_off == NULL || fd->frame_desc == NULL) {
    fd_fail(fd, "out of memory");
    return 1;
  }
  for (size_t i = 0; i < mod->n_strings; i++) {
    const LangIrString *s = &mod->strings[i];
    char nm[64];
    (void)snprintf(nm, sizeof(nm), "lang_str_data_%zu", i);
    fd->str_data[i] = fd_data_literal(fd, nm, s->data, s->len, NULL);
  }
  fd->off_nl =
      fd_data_literal(fd, "lang_lit_nl", "\n", 1u, &fd->len_nl);
  fd->off_minus =
      fd_data_literal(fd, "lang_lit_minus", "-", 1u, NULL);
  fd->off_true =
      fd_data_literal(fd, "lang_lit_true", "true", 4u, &fd->len_true);
  fd->off_false =
      fd_data_literal(fd, "lang_lit_false", "false", 5u, &fd->len_false);
  fd->off_msg_r0001 = fd_data_literal(fd, "lang_msg_R0001", k_msg_r0001,
                                      sizeof(k_msg_r0001) - 1u,
                                      &fd->len_r0001);
  fd->off_msg_r0002 = fd_data_literal(fd, "lang_msg_R0002", k_msg_r0002,
                                      sizeof(k_msg_r0002) - 1u,
                                      &fd->len_r0002);
  fd->off_msg_cast_range =
      fd_data_literal(fd, "lang_msg_cast_range", k_msg_cast_range,
                      sizeof(k_msg_cast_range) - 1u, &fd->len_cast_range);
  fd->off_msg_r0003 = fd_data_literal(fd, "lang_msg_R0003", k_msg_r0003,
                                      sizeof(k_msg_r0003) - 1u,
                                      &fd->len_r0003);
  fd->off_msg_assert = fd_data_literal(fd, "lang_msg_assert", k_msg_assert,
                                       sizeof(k_msg_assert) - 1u,
                                       &fd->len_assert);
  fd->off_msg_contract = fd_data_literal(
      fd, "lang_msg_contract", k_msg_contract,
      sizeof(k_msg_contract) - 1u, &fd->len_contract);
  fd->off_msg_oom = fd_data_literal(fd, "lang_msg_oom", k_msg_oom,
                                    sizeof(k_msg_oom) - 1u, &fd->len_oom);
  fd->off_msg_null = fd_data_literal(fd, "lang_msg_R0005", k_msg_null,
                                     sizeof(k_msg_null) - 1u, &fd->len_null);
  if (fd->shared_runtime) {
    fd->off_msg_dangling_view = fd_data_literal(
        fd, "lang_msg_R0007", k_rt_msg_dangling_view,
        sizeof(k_rt_msg_dangling_view), &fd->len_dangling_view);
    fd->off_msg_readonly_view = fd_data_literal(
        fd, "lang_msg_R0008", k_rt_msg_readonly_view,
        sizeof(k_rt_msg_readonly_view), &fd->len_readonly_view);
  } else {
    fd->off_msg_dangling_view = fd_data_literal(
        fd, "lang_msg_R0007", k_msg_dangling_view,
        sizeof(k_msg_dangling_view) - 1u, &fd->len_dangling_view);
    fd->off_msg_readonly_view = fd_data_literal(
        fd, "lang_msg_R0008", k_msg_readonly_view,
        sizeof(k_msg_readonly_view) - 1u, &fd->len_readonly_view);
  }
  if (fd->shared_runtime) {
    fd->off_code_r0002 = fd_data_literal(fd, "lang_code_R0002", k_code_r0002,
                                         sizeof(k_code_r0002) - 1u, NULL);
    fd->off_code_r0004 = fd_data_literal(fd, "lang_code_R0004", k_code_r0004,
                                         sizeof(k_code_r0004) - 1u, NULL);
    fd->off_code_r0005 = fd_data_literal(fd, "lang_code_R0005", k_code_r0005,
                                         sizeof(k_code_r0005) - 1u, NULL);
    fd->off_code_r0006 = fd_data_literal(fd, "lang_code_R0007", k_code_r0006,
                                         sizeof(k_code_r0006), NULL);
    fd->off_code_r0007 = fd_data_literal(fd, "lang_code_R0008", k_code_r0007,
                                         sizeof(k_code_r0007), NULL);
  }
  if (fd->object_mode) {
    /* Seal read-only literals before frame descriptors: descriptor pointer
     * fields need PIE/shared-safe relocations and therefore live in .data. */
    fd->rodata_len = fd->data.len;
  }
  for (size_t i = 0; i < mod->n_funcs; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (fn->is_extern) {
      continue;
    }
    const char *fname = fn->name != NULL ? fn->name : "?";
    char nm[96];
    (void)snprintf(nm, sizeof(nm), "__lang_fname_%zu", i);
    size_t fl = fd_data_literal(fd, nm, fname, strlen(fname) + 1u, NULL);
    char fbuf[512];
    const char *file = fd_debug_file_name(fd->source_path, fbuf,
                                          sizeof(fbuf));
    (void)snprintf(nm, sizeof(nm), "__lang_ffile_%zu", i);
    size_t ff = fd_data_literal(fd, nm, file, strlen(file) + 1u, NULL);
    (void)snprintf(nm, sizeof(nm), "__lang_fdesc_%zu", i);
    size_t fd_off = fd_data_zeros(fd, 40u);
    fd->frame_desc[i] = fd_off;
    fd_add_dreloc(fd, fd_off, fl);
    fd_add_dreloc(fd, fd_off + 8u, ff);
    if (!fd->failed) {
      uint32_t line = fn->decl_line;
      if (line == 0u) {
        for (size_t k = 0; k < fn->n_instrs; k++) {
          if (fn->instrs[k].line != 0u) {
            line = fn->instrs[k].line;
            break;
          }
        }
      }
      if (line == 0u) {
        line = 1u;
      }
      uint32_t col = 1u;
      for (size_t k = 0; k < fn->n_instrs; k++) {
        if (fn->instrs[k].line == line && fn->instrs[k].col != 0u) {
          col = fn->instrs[k].col;
          break;
        }
      }
      buf_patch64(&fd->data, fd_off + 24u,
                  ((uint64_t)col << 32) | (uint64_t)line);
      fd_data_sym_add(fd, nm, fd_off, 32u);
    }
  }
  if (!fd->shared_runtime) {
    fd->off_bt_prefix =
        fd_data_literal(fd, "__lang_bt_prefix", "  at ", 6u, NULL);
    fd->off_bt_modsep =
        fd_data_literal(fd, "__lang_bt_modsep", "::", 3u, NULL);
    fd->off_bt_open =
        fd_data_literal(fd, "__lang_bt_open", " (", 3u, NULL);
    fd->off_bt_colon =
        fd_data_literal(fd, "__lang_bt_colon", ":", 2u, NULL);
    fd->off_bt_close =
        fd_data_literal(fd, "__lang_bt_close", ")\n", 3u, NULL);
    fd->off_bt_null =
        fd_data_literal(fd, "__lang_bt_null", "?", 2u, NULL);
  }
  if (fd->failed) {
    return 1;
  }
  fd_data_align(fd, 8u);
  /* Executables keep descriptors inside the read-only blob (maps to an
   * R-only PT_LOAD).  Objects instead place descriptors in writable .data
   * so their R_X86_64_64 string-pointer relocations are PIE/shared-safe and
   * the linker can turn them into R_X86_64_RELATIVE dynamic relocations. */
  for (size_t i = 0; i < mod->n_strings; i++) {
    size_t off = fd_data_zeros(fd, 16u);
    fd->str_desc[i] = off;
    fd_add_dreloc(fd, off, fd->str_data[i]);
    if (!fd->failed) {
      buf_patch64(&fd->data, off + 8u, (uint64_t)mod->strings[i].len);
      char nm[64];
      (void)snprintf(nm, sizeof(nm), "lang_str_desc_%zu", i);
      fd_data_sym_add(fd, nm, off, 16u);
    }
  }
  if (fd->failed) {
    return 1;
  }
  fd_data_align(fd, 8u);
  if (fd->failed) {
    return 1;
  }
  if (!fd->object_mode) {
    /* Seal the read-only blob before any writable state so literals, trap
     * messages and string descriptors can be mapped into an R-only PT_LOAD. */
    fd->rodata_len = fd->data.len;
  }
  /* Writable initialized state (0 in the file, materialised by the PT_LOAD)
   * lives in .data ahead of the zero-initialised .bss globals. */
  fd->off_heap_cur = fd_data_zeros(fd, 8u);
  fd_data_sym_add(fd, "lang_heap_cur", fd->off_heap_cur, 8u);
  fd->off_heap_end = fd_data_zeros(fd, 8u);
  fd_data_sym_add(fd, "lang_heap_end", fd->off_heap_end, 8u);
  fd_data_align(fd, 8u);
  if (fd->failed) {
    return 1;
  }
  fd->bss_start = fd->data.len;
  if (!fd->shared_runtime) {
    fd->off_shadow_count = fd_data_zeros(fd, 8u);
    fd_data_sym_add(fd, "__lang_shadow_count", fd->off_shadow_count, 8u);
    fd_data_align(fd, 8u);
    fd->off_shadow_frames = fd_data_zeros(fd, 2048u);
    fd_data_sym_add(fd, "__lang_shadow_frames", fd->off_shadow_frames, 2048u);
    fd_data_align(fd, 8u);
  }
  for (size_t i = 0; i < mod->n_globals; i++) {
    fd->global_off[i] = fd_data_zeros(fd, 8u);
    char nm[64];
    (void)snprintf(nm, sizeof(nm), "lang_global_%zu", i);
    fd_data_sym_add(fd, nm, fd->global_off[i], 8u);
  }
  if (fd->failed || fd->data.oom) {
    if (!fd->failed) {
      fd_fail(fd, "out of memory");
    }
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Per-function stack depth / type analysis                               */
/* ---------------------------------------------------------------------- */

typedef struct FnAnalysis {
  size_t *depth; /* SIZE_MAX when instruction is unreachable */
  uint32_t *top; /* type of stack top before instruction, or NO_INDEX */
  size_t max_depth;
  size_t max_spill;
  /* Operand-stack slot liveness (bitsets, one byte per 8 slots):
   * live_in/live_out hold one row of live_words bytes per instruction.
   * They drive dead-store elimination for deferred accumulator stores. */
  size_t n_instrs;
  size_t live_words;
  unsigned char *live_in;
  unsigned char *live_out;
  /* Local-variable liveness (bitsets indexed by local slot, one row per
   * instruction) for the cross-block local register allocator. */
  size_t local_words;
  unsigned char *local_live_in;
  unsigned char *local_live_out;
} FnAnalysis;

static void live_set_range(unsigned char *row, size_t words, size_t base,
                           size_t count) {
  for (size_t i = 0; i < count; i++) {
    size_t sl = base + i;
    size_t w = sl >> 3;
    if (w < words) {
      row[w] = (unsigned char)(row[w] | (unsigned char)(1u << (sl & 7u)));
    }
  }
}

/* Compute the operand stack slots read and written (killed) by `in` when it
 * is lowered at entry stack depth d.  The definitions mirror the lowering
 * in emit_function: `reads` are slots whose values are consumed, `writes`
 * are slots whose previous value is overwritten or popped. */
static void instr_slot_rw(const LangIrModule *mod, const LangIrFunction *fn,
                          const LangIrInstr *in, size_t d,
                          unsigned char *reads, unsigned char *writes,
                          size_t words) {
  (void)mod;
  (void)fn;
  switch (in->op) {
    case LIR_NOP:
    case LIR_LABEL:
    case LIR_JMP:
      break;
    case LIR_PUSH_I32:
    case LIR_PUSH_I64:
    case LIR_PUSH_U32:
    case LIR_PUSH_U64:
    case LIR_PUSH_BOOL:
    case LIR_PUSH_F64:
    case LIR_PUSH_STR:
    case LIR_FN_ADDR:
    case LIR_LOAD_LOCAL:
    case LIR_LOAD_GLOBAL:
      live_set_range(writes, words, d, 1u);
      break;
    case LIR_STORE_LOCAL:
    case LIR_STORE_GLOBAL:
      live_set_range(reads, words, d - 1u, 1u);
      live_set_range(writes, words, d - 1u, 1u);
      break;
    case LIR_ARRAY_NEW:
    case LIR_STRUCT_NEW:
      live_set_range(reads, words, d - (size_t)in->a, (size_t)in->a);
      live_set_range(writes, words, d - (size_t)in->a, 1u);
      break;
    case LIR_ENUM_NEW:
      live_set_range(reads, words, d - (size_t)in->b, (size_t)in->b);
      live_set_range(writes, words, d - (size_t)in->b, 1u);
      break;
    case LIR_ARRAY_GET:
    case LIR_STRUCT_SET:
    case LIR_BOX_SET:
    case LIR_STR_GET:
      live_set_range(reads, words, d - 2u, 2u);
      live_set_range(writes, words, d - 2u, 1u);
      break;
    case LIR_ARRAY_SET:
      live_set_range(reads, words, d - 3u, 3u);
      live_set_range(writes, words, d - 3u, 1u);
      break;
    case LIR_BOX_NEW:
    case LIR_BOX_GET:
    case LIR_BOX_FREE:
      live_set_range(reads, words, d - 1u, 1u);
      if (in->op != LIR_BOX_FREE) {
        live_set_range(writes, words, d - 1u, 1u);
      }
      break;
    case LIR_LADDR_LOCAL:
    case LIR_LADDR_GLOBAL:
      live_set_range(writes, words, d, 1u);
      break;
    case LIR_LFIELD_ADDR:
    case LIR_PTR_LOAD:
    case LIR_VIEW_NEW:
    case LIR_VIEW_GET:
    case LIR_VIEW_TARGET:
      live_set_range(reads, words, d - 1u, 1u);
      live_set_range(writes, words, d - 1u, 1u);
      break;
    case LIR_LARRAY_ADDR:
    case LIR_PTR_STORE:
    case LIR_VIEW_SET:
    case LIR_VIEW_INDEX_ADDR:
    case LIR_VIEW_INDEX_GET:
      live_set_range(reads, words, d - 2u, 2u);
      live_set_range(writes, words, d - 2u, 1u);
      break;
    case LIR_VIEW_INDEX_SET:
      live_set_range(reads, words, d - 3u, 3u);
      live_set_range(writes, words, d - 3u, 1u);
      break;
    case LIR_STRUCT_GET:
    case LIR_ENUM_TAG:
    case LIR_ENUM_PAYLOAD:
    case LIR_STR_LEN:
    case LIR_CAST:
    case LIR_NEG:
    case LIR_NOT:
    case LIR_BITNOT:
      live_set_range(reads, words, d - 1u, 1u);
      live_set_range(writes, words, d - 1u, 1u);
      break;
    case LIR_ADD:
    case LIR_SUB:
    case LIR_MUL:
    case LIR_DIV:
    case LIR_MOD:
    case LIR_BITAND:
    case LIR_BITOR:
    case LIR_BITXOR:
    case LIR_SHL:
    case LIR_SHR:
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
      live_set_range(reads, words, d - 2u, 2u);
      live_set_range(writes, words, d - 2u, 1u);
      break;
    case LIR_DUP:
      live_set_range(reads, words, d - 1u, 1u);
      live_set_range(writes, words, d, 1u);
      break;
    case LIR_POP:
      live_set_range(writes, words, d - 1u, 1u);
      break;
    case LIR_JZ:
    case LIR_JNZ:
      live_set_range(reads, words, d - 1u, 1u);
      live_set_range(writes, words, d - 1u, 1u);
      break;
    case LIR_CALL: {
      if (in->a >= mod->n_funcs) {
        break;
      }
      const LangIrFunction *callee = &mod->funcs[in->a];
      size_t n = callee->n_params;
      live_set_range(reads, words, d - n, n);
      if (n > 0u || callee->ret_type != LIR_T_VOID) {
        live_set_range(writes, words, d - n, 1u);
      }
      break;
    }
    case LIR_CALL_BUILTIN: {
      size_t argc = (size_t)in->b;
      live_set_range(reads, words, d - argc, argc);
      if (argc > 0u || in->type != LIR_T_VOID) {
        live_set_range(writes, words, d - argc, 1u);
      }
      break;
    }
    case LIR_CALL_INDIRECT: {
      size_t argc = (size_t)in->b + 1u;
      live_set_range(reads, words, d - argc, argc);
      if (argc > 0u || in->type != LIR_T_VOID) {
        live_set_range(writes, words, d - argc, 1u);
      }
      break;
    }
    case LIR_RET:
      if (in->type != LIR_T_VOID) {
        live_set_range(reads, words, d - 1u, 1u);
      }
      break;
    default:
      break;
  }
}

/* Backward liveness analysis over the reachable CFG.  Returns 0 on success. */
static int compute_liveness(const LangIrModule *mod,
                            const LangIrFunction *fn, FnAnalysis *out,
                            const size_t *label_pos) {
  size_t n = fn->n_instrs;
  if (n == 0u || out->max_depth == 0u) {
    out->n_instrs = n;
    return 0;
  }
  /* Rows are byte-addressed (slot >> 3), so size them in bytes. */
  size_t words = (out->max_depth + 7u) / 8u;
  if (n > SIZE_MAX / words || n * words > SIZE_MAX - 1u) {
    return 1;
  }
  size_t total = n * words;
  out->live_words = words;
  out->n_instrs = n;
  out->live_in = (unsigned char *)FD_CALLOC(total, 1u);
  out->live_out = (unsigned char *)FD_CALLOC(total, 1u);
  unsigned char *reads = (unsigned char *)FD_CALLOC(words, 1u);
  unsigned char *writes = (unsigned char *)FD_CALLOC(words, 1u);
  unsigned char *prev = (unsigned char *)FD_MALLOC(words);
  if (out->live_in == NULL || out->live_out == NULL || reads == NULL ||
      writes == NULL || prev == NULL) {
    free(reads);
    free(writes);
    free(prev);
    return 1;
  }
  int changed = 1;
  while (changed) {
    changed = 0;
    for (size_t pi = n; pi-- > 0;) {
      if (out->depth[pi] == SIZE_MAX) {
        continue;
      }
      unsigned char *lo = out->live_out + pi * words;
      unsigned char *li = out->live_in + pi * words;
      memset(lo, 0, words);
      const LangIrInstr *in = &fn->instrs[pi];
      int fallthrough = in->op != LIR_JMP && in->op != LIR_RET;
      int jump = in->op == LIR_JMP || in->op == LIR_JZ || in->op == LIR_JNZ;
      if (fallthrough && pi + 1u < n && out->depth[pi + 1u] != SIZE_MAX) {
        const unsigned char *sl = out->live_in + (pi + 1u) * words;
        for (size_t w = 0; w < words; w++) {
          lo[w] = (unsigned char)(lo[w] | sl[w]);
        }
      }
      if (jump && label_pos != NULL && (uint32_t)in->a < fn->n_labels) {
        size_t target = label_pos[(uint32_t)in->a];
        if (target != SIZE_MAX && target < n &&
            out->depth[target] != SIZE_MAX) {
          const unsigned char *sl = out->live_in + target * words;
          for (size_t w = 0; w < words; w++) {
            lo[w] = (unsigned char)(lo[w] | sl[w]);
          }
        }
      }
      memcpy(prev, li, words);
      memset(reads, 0, words);
      memset(writes, 0, words);
      instr_slot_rw(mod, fn, in, out->depth[pi], reads, writes, words);
      for (size_t w = 0; w < words; w++) {
        li[w] = (unsigned char)(reads[w] |
                                (unsigned char)(lo[w] & (unsigned char)~writes[w]));
      }
      if (memcmp(prev, li, words) != 0) {
        changed = 1;
      }
    }
  }
  free(reads);
  free(writes);
  free(prev);
  return 0;
}

/* Backward liveness over local variables (`LOAD_LOCAL` reads, `STORE_LOCAL`
 * kills).  Control flow mirrors compute_liveness so loop-carried locals are
 * live across backedges and branch targets.  Returns 0 on success. */
static int compute_local_liveness(const LangIrModule *mod,
                                  const LangIrFunction *fn, FnAnalysis *out,
                                  const size_t *label_pos) {
  (void)mod;
  size_t n = fn->n_instrs;
  size_t nl = fn->n_locals;
  out->local_words = 0;
  if (n == 0u || nl == 0u) {
    return 0;
  }
  size_t words = (nl + 7u) / 8u;
  if (n > SIZE_MAX / words) {
    return 1;
  }
  size_t total = n * words;
  out->local_words = words;
  out->local_live_in = (unsigned char *)FD_CALLOC(total, 1u);
  out->local_live_out = (unsigned char *)FD_CALLOC(total, 1u);
  unsigned char *prev = (unsigned char *)FD_MALLOC(words);
  if (out->local_live_in == NULL || out->local_live_out == NULL ||
      prev == NULL) {
    free(prev);
    return 1;
  }
  int changed = 1;
  while (changed) {
    changed = 0;
    for (size_t pi = n; pi-- > 0;) {
      if (out->depth[pi] == SIZE_MAX) {
        continue;
      }
      unsigned char *lo = out->local_live_out + pi * words;
      unsigned char *li = out->local_live_in + pi * words;
      memset(lo, 0, words);
      const LangIrInstr *in = &fn->instrs[pi];
      int fallthrough = in->op != LIR_JMP && in->op != LIR_RET;
      int jump = in->op == LIR_JMP || in->op == LIR_JZ || in->op == LIR_JNZ;
      if (fallthrough && pi + 1u < n && out->depth[pi + 1u] != SIZE_MAX) {
        const unsigned char *sl = out->local_live_in + (pi + 1u) * words;
        for (size_t w = 0; w < words; w++) {
          lo[w] = (unsigned char)(lo[w] | sl[w]);
        }
      }
      if (jump && label_pos != NULL && (uint32_t)in->a < fn->n_labels) {
        size_t target = label_pos[(uint32_t)in->a];
        if (target != SIZE_MAX && target < n &&
            out->depth[target] != SIZE_MAX) {
          const unsigned char *sl = out->local_live_in + target * words;
          for (size_t w = 0; w < words; w++) {
            lo[w] = (unsigned char)(lo[w] | sl[w]);
          }
        }
      }
      memcpy(prev, li, words);
      memcpy(li, lo, words);
      if (in->op == LIR_STORE_LOCAL && in->a < nl) {
        li[in->a >> 3] =
            (unsigned char)(li[in->a >> 3] &
                            (unsigned char)~(1u << (in->a & 7u)));
      } else if (in->op == LIR_LOAD_LOCAL && in->a < nl) {
        li[in->a >> 3] =
            (unsigned char)(li[in->a >> 3] |
                            (unsigned char)(1u << (in->a & 7u)));
      }
      if (memcmp(prev, li, words) != 0) {
        changed = 1;
      }
    }
  }
  free(prev);
  return 0;
}

typedef struct TState {
  int seen;
  uint32_t *types;
  size_t depth;
  size_t cap;
} TState;

static void tstate_free(TState *s) {
  free(s->types);
  s->types = NULL;
  s->depth = 0;
  s->cap = 0;
  s->seen = 0;
}

static int tstate_push(TState *s, uint32_t type) {
  if (s->depth == s->cap) {
    size_t ncap = s->cap == 0 ? 8u : s->cap * 2u;
    uint32_t *grown = (uint32_t *)FD_REALLOC(s->types, ncap * sizeof(uint32_t));
    if (grown == NULL) {
      return -1;
    }
    s->types = grown;
    s->cap = ncap;
  }
  s->types[s->depth++] = type;
  return 0;
}

static int tstate_pop(TState *s, size_t n) {
  if (n > s->depth) {
    return -1;
  }
  s->depth -= n;
  return 0;
}

static int state_assign(TState *dst, const TState *src, size_t **queue,
                        size_t *qlen, size_t *qcap, size_t pos) {
  if (dst->seen) {
    return 0;
  }
  dst->seen = 1;
  dst->depth = src->depth;
  if (src->depth > 0) {
    dst->types = (uint32_t *)FD_MALLOC(src->depth * sizeof(uint32_t));
    if (dst->types == NULL) {
      return -1;
    }
    memcpy(dst->types, src->types, src->depth * sizeof(uint32_t));
    dst->cap = src->depth;
  }
  if (*qlen == *qcap) {
    size_t ncap = *qcap == 0 ? 32u : *qcap * 2u;
    size_t *grown = (size_t *)FD_REALLOC(*queue, ncap * sizeof(size_t));
    if (grown == NULL) {
      return -1;
    }
    *queue = grown;
    *qcap = ncap;
  }
  (*queue)[(*qlen)++] = pos;
  return 0;
}

static void analysis_free(FnAnalysis *a) {
  free(a->depth);
  free(a->top);
  free(a->live_in);
  free(a->live_out);
  free(a->local_live_in);
  free(a->local_live_out);
  memset(a, 0, sizeof(*a));
}

static int analyze_function(Fd *fd, const LangIrModule *mod,
                            const LangIrFunction *fn, FnAnalysis *out) {
  memset(out, 0, sizeof(*out));
  size_t n = fn->n_instrs;
  size_t nmax = n == 0 ? 1u : n;
  out->depth = (size_t *)FD_MALLOC(nmax * sizeof(size_t));
  out->top = (uint32_t *)FD_MALLOC(nmax * sizeof(uint32_t));
  if (out->depth == NULL || out->top == NULL) {
    analysis_free(out);
    fd_fail(fd, "out of memory in function analysis");
    return 1;
  }
  for (size_t i = 0; i < nmax; i++) {
    out->depth[i] = SIZE_MAX;
    out->top[i] = LANG_IR_NO_INDEX;
  }
  size_t *label_pos = NULL;
  if (fn->n_labels > 0) {
    label_pos = (size_t *)FD_MALLOC((size_t)fn->n_labels * sizeof(size_t));
    if (label_pos == NULL) {
      analysis_free(out);
      fd_fail(fd, "out of memory in function analysis");
      return 1;
    }
    for (uint32_t l = 0; l < fn->n_labels; l++) {
      label_pos[l] = SIZE_MAX;
    }
    for (size_t i = 0; i < n; i++) {
      if (fn->instrs[i].op == LIR_LABEL && fn->instrs[i].a < fn->n_labels) {
        label_pos[fn->instrs[i].a] = i;
      }
    }
  }
  TState *states = (TState *)FD_CALLOC(nmax, sizeof(TState));
  if (states == NULL) {
    free(label_pos);
    analysis_free(out);
    fd_fail(fd, "out of memory in function analysis");
    return 1;
  }
  size_t *queue = NULL;
  size_t qlen = 0;
  size_t qcap = 0;
  int rc = 0;
  if (n > 0) {
    TState empty;
    memset(&empty, 0, sizeof(empty));
    if (state_assign(&states[0], &empty, &queue, &qlen, &qcap, 0) != 0) {
      rc = 1;
    }
  }
  while (qlen > 0 && rc == 0) {
    size_t pos = queue[0];
    if (qlen > 1u) {
      memmove(&queue[0], &queue[1], (qlen - 1u) * sizeof(size_t));
    }
    qlen--;
    TState cur = states[pos];
    states[pos].types = NULL;
    states[pos].depth = 0;
    states[pos].cap = 0;
    states[pos].seen = 1;
    out->depth[pos] = cur.depth;
    out->top[pos] =
        cur.depth > 0 ? cur.types[cur.depth - 1u] : LANG_IR_NO_INDEX;
    if (cur.depth > out->max_depth) {
      out->max_depth = cur.depth;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    int fallthrough = 1;
    int jump_label = -1;
    int conditional = 0;
    switch (in->op) {
      case LIR_NOP:
      case LIR_LABEL:
        break;
      case LIR_PUSH_I32:
      case LIR_PUSH_I64:
      case LIR_PUSH_U32:
      case LIR_PUSH_U64:
      case LIR_PUSH_BOOL:
      case LIR_PUSH_F64:
      case LIR_PUSH_STR:
      case LIR_LOAD_LOCAL:
      case LIR_LOAD_GLOBAL:
        if (tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_FN_ADDR:
        if (in->a >= mod->n_funcs) {
          rc = 1;
        } else if (tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STORE_LOCAL:
      case LIR_STORE_GLOBAL:
        if (tstate_pop(&cur, 1u) != 0) {
          rc = 1;
        }
        break;
      case LIR_ARRAY_NEW:
        if (tstate_pop(&cur, (size_t)in->a) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ARRAY_GET: {
        uint32_t elem = mod->types[in->type].elem;
        if (tstate_pop(&cur, 2u) != 0 || tstate_push(&cur, elem) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_ARRAY_SET:
        if (tstate_pop(&cur, 3u) != 0 || tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STRUCT_NEW:
        if (tstate_pop(&cur, (size_t)in->a) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_STRUCT_GET: {
        uint32_t ft = mod->types[in->type].fields[in->a].type;
        if (tstate_pop(&cur, 1u) != 0 || tstate_push(&cur, ft) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_STRUCT_SET:
        if (tstate_pop(&cur, 2u) != 0 || tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_BOX_NEW:
        if (tstate_pop(&cur, 1u) != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_BOX_GET:
        if (tstate_pop(&cur, 1u) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_BOX_SET:
        if (tstate_pop(&cur, 2u) != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_BOX_FREE:
        if (tstate_pop(&cur, 1u) != 0) {
          rc = 1;
        }
        break;
      case LIR_LADDR_LOCAL:
        if (in->a >= fn->n_locals || tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_LADDR_GLOBAL:
        if (in->a >= mod->n_globals || tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_LFIELD_ADDR:
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_STRUCT ||
            in->a >= mod->types[in->type].n_fields ||
            tstate_pop(&cur, 1u) != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_LARRAY_ADDR:
        if (in->type >= mod->n_types ||
            mod->types[in->type].kind != LIR_T_ARRAY ||
            tstate_pop(&cur, 2u) != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_PTR_LOAD:
        if (tstate_pop(&cur, 1u) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_PTR_STORE:
        if (tstate_pop(&cur, 2u) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_NEW:
        if (tstate_pop(&cur, 2u) != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_GET:
        if (tstate_pop(&cur, 1u) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_SET:
        if (tstate_pop(&cur, 2u) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_TARGET:
        if (tstate_pop(&cur, 1u) != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_INDEX_ADDR:
        if (tstate_pop(&cur, 2u) != 0 ||
            tstate_push(&cur, LIR_T_I64) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_INDEX_GET:
        if (tstate_pop(&cur, 2u) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_VIEW_INDEX_SET:
        if (tstate_pop(&cur, 3u) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_NEW:
        if (tstate_pop(&cur, (size_t)in->b) != 0 ||
            tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_TAG:
        if (tstate_pop(&cur, 1u) != 0 ||
            tstate_push(&cur, LIR_T_I32) != 0) {
          rc = 1;
        }
        break;
      case LIR_ENUM_PAYLOAD: {
        uint32_t pt = mod->types[in->type].variants[in->a].payload_types[in->b];
        if (tstate_pop(&cur, 1u) != 0 || tstate_push(&cur, pt) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_STR_LEN:
        if (tstate_pop(&cur, 1u) != 0 || tstate_push(&cur, LIR_T_U32) != 0) {
          rc = 1;
        }
        break;
      case LIR_STR_GET:
        if (tstate_pop(&cur, 2u) != 0 || tstate_push(&cur, LIR_T_U32) != 0) {
          rc = 1;
        }
        break;
      case LIR_CAST:
      case LIR_NEG:
      case LIR_NOT:
      case LIR_BITNOT:
        if (tstate_pop(&cur, 1u) != 0 || tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
      case LIR_MOD:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR:
        if (tstate_pop(&cur, 2u) != 0 || tstate_push(&cur, in->type) != 0) {
          rc = 1;
        }
        break;
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE:
        if (tstate_pop(&cur, 2u) != 0 || tstate_push(&cur, LIR_T_BOOL) != 0) {
          rc = 1;
        }
        break;
      case LIR_DUP: {
        uint32_t top = 0;
        if (cur.depth > 0) {
          top = cur.types[cur.depth - 1u];
        }
        if (tstate_push(&cur, top) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_POP:
        if (tstate_pop(&cur, 1u) != 0) {
          rc = 1;
        }
        break;
      case LIR_JMP:
        fallthrough = 0;
        jump_label = (int)in->a;
        break;
      case LIR_JZ:
      case LIR_JNZ:
        if (tstate_pop(&cur, 1u) != 0) {
          rc = 1;
        }
        conditional = 1;
        jump_label = (int)in->a;
        break;
      case LIR_CALL: {
        if (in->a >= mod->n_funcs) {
          rc = 1;
          break;
        }
        const LangIrFunction *callee = &mod->funcs[in->a];
        if (tstate_pop(&cur, callee->n_params) != 0) {
          rc = 1;
        } else if (callee->ret_type != LIR_T_VOID &&
                   tstate_push(&cur, callee->ret_type) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_CALL_INDIRECT: {
        if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
          rc = 1;
          break;
        }
        const LangIrType *ft = &mod->types[in->a];
        if (in->b != ft->n_fn_params || in->type != ft->fn_ret) {
          rc = 1;
          break;
        }
        if (tstate_pop(&cur, (size_t)in->b + 1u) != 0) {
          rc = 1;
        } else if (ft->fn_ret != LIR_T_VOID &&
                   tstate_push(&cur, ft->fn_ret) != 0) {
          rc = 1;
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        if (in->a >= (uint32_t)LIR_B_COUNT) {
          rc = 1;
          break;
        }
        if (tstate_pop(&cur, (size_t)in->b) != 0) {
          rc = 1;
        } else {
          uint32_t rt = lang_ir_builtin_ret_type(in->a);
          if (rt != LIR_T_VOID && tstate_push(&cur, rt) != 0) {
            rc = 1;
          }
        }
        break;
      }
      case LIR_RET:
        fallthrough = 0;
        if (in->type != LIR_T_VOID && tstate_pop(&cur, 1u) != 0) {
          rc = 1;
        }
        break;
      default:
        rc = 1;
        break;
    }
    if (rc == 0 && cur.depth > out->max_depth) {
      out->max_depth = cur.depth;
    }
    if (rc == 0 && fallthrough && pos + 1u < n) {
      if (state_assign(&states[pos + 1u], &cur, &queue, &qlen, &qcap,
                       pos + 1u) != 0) {
        rc = 1;
      }
    }
    if (rc == 0 && jump_label >= 0 && label_pos != NULL &&
        (uint32_t)jump_label < fn->n_labels) {
      size_t target = label_pos[(uint32_t)jump_label];
      if (target != SIZE_MAX && target < n) {
        if (state_assign(&states[target], &cur, &queue, &qlen, &qcap,
                         target) != 0) {
          rc = 1;
        }
      }
    }
    (void)conditional;
    tstate_free(&cur);
  }
  for (size_t i = 0; i < nmax; i++) {
    tstate_free(&states[i]);
  }
  free(states);
  free(queue);
  if (rc != 0) {
    free(label_pos);
    analysis_free(out);
    fd_fail(fd,
            "unsupported instruction or out of memory in function analysis");
    return 1;
  }
  if (compute_liveness(mod, fn, out, label_pos) != 0) {
    free(label_pos);
    analysis_free(out);
    fd_fail(fd, "out of memory computing slot liveness");
    return 1;
  }
  if (compute_local_liveness(mod, fn, out, label_pos) != 0) {
    free(label_pos);
    analysis_free(out);
    fd_fail(fd, "out of memory computing local liveness");
    return 1;
  }
  free(label_pos);
  /* Upper bound on outgoing stack arguments across all calls. */
  for (size_t i = 0; i < n; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op != LIR_CALL || in->a >= mod->n_funcs) {
      continue;
    }
    const LangIrFunction *callee = &mod->funcs[in->a];
    size_t gi = 0;
    size_t fi = 0;
    size_t spill = 0;
    for (size_t k = 0; k < callee->n_params; k++) {
      if (callee->param_types[k] == LIR_T_F64) {
        if (fi < 8u) {
          fi++;
        } else {
          spill++;
        }
      } else if (gi < 6u) {
        gi++;
      } else {
        spill++;
      }
    }
    if (spill > out->max_spill) {
      out->max_spill = spill;
    }
  }
  for (size_t i = 0; i < n; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op != LIR_CALL_INDIRECT || in->a >= mod->n_types ||
        mod->types[in->a].kind != LIR_T_FN) {
      continue;
    }
    const LangIrType *ft = &mod->types[in->a];
    size_t gi = 0;
    size_t fi = 0;
    size_t spill = 0;
    for (uint32_t k = 0; k < ft->n_fn_params; k++) {
      if (ft->fn_params[k] == LIR_T_F64) {
        if (fi < 8u) {
          fi++;
        } else {
          spill++;
        }
      } else if (gi < 6u) {
        gi++;
      } else {
        spill++;
      }
    }
    if (spill > out->max_spill) {
      out->max_spill = spill;
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Per-function emission                                                  */
/* ---------------------------------------------------------------------- */

static const FastTpl k_arg_load[6] = {
    TPL_MOV_RBP_TO_RDI, TPL_MOV_RBP_TO_RSI, TPL_MOV_RBP_TO_RDX,
    TPL_MOV_RBP_TO_RCX, TPL_MOV_RBP_TO_R8,  TPL_MOV_RBP_TO_R9};

static const FastTpl k_arg_store[6] = {
    TPL_MOV_RDI_TO_RBP, TPL_MOV_RSI_TO_RBP, TPL_MOV_RDX_TO_RBP,
    TPL_MOV_RCX_TO_RBP, TPL_MOV_R8_TO_RBP,  TPL_MOV_R9_TO_RBP};

static const FastTpl k_fp_param_load[8] = {
    TPL_MOVQ_RAX_XMM0, TPL_MOVQ_RAX_XMM1, TPL_MOVQ_RAX_XMM2,
    TPL_MOVQ_RAX_XMM3, TPL_MOVQ_RAX_XMM4, TPL_MOVQ_RAX_XMM5,
    TPL_MOVQ_RAX_XMM6, TPL_MOVQ_RAX_XMM7};

static const FastTpl k_fp_arg_set[8] = {
    TPL_MOVQ_XMM0_RAX, TPL_MOVQ_XMM1_RAX, TPL_MOVQ_XMM2_RAX,
    TPL_MOVQ_XMM3_RAX, TPL_MOVQ_XMM4_RAX, TPL_MOVQ_XMM5_RAX,
    TPL_MOVQ_XMM6_RAX, TPL_MOVQ_XMM7_RAX};

typedef struct EmitCtx {
  Fd *fd;
  const LangIrModule *mod;
  const LangIrFunction *fn;
  FnAnalysis an;
  size_t n_locals;
  int32_t framesize;
  size_t epi_label;
  size_t *ulabels;
  unsigned char *ulabel_def;
  /* Deferred accumulator cache.  The emitter keeps up to two operand-stack
   * values out of their canonical frame slots:
   *   - rax_valid: RAX currently holds the value of slot rax_slot; the frame
   *     slot may be stale until the value is stored, consumed or elided;
   *   - vconst_valid: slot vconst_slot has a known 64-bit constant value,
   *     which need not have been materialised in a register at all.
   * The two are independent (RAX can hold an older slot while the top of
   * stack is a virtual constant).  Canonical stores are emitted only when
   * the slot is live at the relevant program point, using the analysis
   * liveness bitsets.  Every control-flow boundary canonicalises live cached
   * values before branching/merging so the stack-slot ABI is preserved. */
  int rax_valid;
  size_t rax_slot;
  int rax_const_valid;
  uint64_t rax_const;
  int vconst_valid;
  size_t vconst_slot;
  uint64_t vconst;
  /* Second materialised register cache for a straight-line value in RDX.
   * Used when a new top-of-stack producer arrives while RAX already holds a
   * live lower slot: instead of spilling that slot, the new value is loaded
   * directly into RDX (lhs in RAX, rhs in RDX).  RDX is caller-saved and is
   * flushed before calls/control-flow joins just like RAX. */
  int rdx_valid;
  size_t rdx_slot;
  /* Third and fourth straight-line operand registers (R8/R9).  These are
   * only populated when RAX/RDX/vconst already hold live values; they are
   * caller-saved and flushed before calls, aggregate helpers, branches and
   * labels.  Together with RAX/RDX/vconst this gives a four-register
   * virtual operand cache with spill/reload to canonical frame slots. */
  int r8_valid;
  size_t r8_slot;
  int r9_valid;
  size_t r9_slot;
  /* Callee-saved register pool (RBX, R12, R13).  Like R8/R9 these cache
   * live operand-stack slots, but they survive calls to user functions and
   * runtime helpers (saved lazily into reserved frame slots on first use and
   * restored in the epilogue).  cache_prepare_call moves live-below-call
   * cached values here instead of spilling them to frame slots. */
  int cs_valid[FD_CS_REGS];
  size_t cs_slot[FD_CS_REGS];
  int cs_dirty[FD_CS_REGS];
  /* Cross-block local-variable allocation: local_pin[i] is the pin register
   * code (FD_PIN_*) for local i, or FD_PIN_NONE.  cs_reserved marks the
   * callee-saved registers owned by pinned locals so the operand-slot cache
   * never reuses them. */
  unsigned char *local_pin;
  int cs_reserved[FD_CS_REGS];
  int in_call_args; /* ABI arg registers may already hold values */
  /* Conservative range-proof flags for trapping-check elision. */
  LangIrRangeProof proof;
  /* Liveness row used by store-elision decisions (NULL = store always). */
  const unsigned char *live_row;
  size_t live_words;
  size_t live_max_depth;
  /* Constant rematerialisation table for operand slots.  remat_valid[s]
   * records that slot s currently holds the compile-time constant
   * remat_val[s], whose canonical frame slot was deliberately NOT written:
   * the value is re-materialised with an immediate move at every use
   * instead of occupying a callee-saved register or a frame slot.  Entries
   * are created only at straight-line call/fused-stub preservation points
   * and follow the same flush/invalidate discipline as vconst (flushed
   * before control-flow boundaries and fused templates, dropped on any
   * write to the slot or a lower slot). */
  size_t remat_cap;
  unsigned char *remat_valid;
  uint64_t *remat_val;
  /* slot_clean[s] (remat_cap entries): the canonical frame slot already
   * holds the current value of operand slot s although a register copy is
   * still cached, so evicting that copy needs no store.  Set when a branch
   * canonicalises its live lower slots; cleared on any write to the slot. */
  unsigned char *slot_clean;
  /* Known constant values of pinned locals (n_locals entries): FD_PCONST_*
   * state plus value, used to rematerialise caller-saved pins after a
   * clobbering instruction instead of spilling and reloading them. */
  unsigned char *pin_const_state;
  uint64_t *pin_const_val;
} EmitCtx;

#define FD_PCONST_NONE 0u   /* value unknown */
#define FD_PCONST_BLOCK 1u  /* known since the last control-flow join */
#define FD_PCONST_FIXED 2u  /* every reachable store writes this constant */
#define FD_PCONST_VARIED 3u /* transient state used by pin_const_init */

/* Look up a rematerialisation record for operand slot `slot`. */
static int remat_lookup(const EmitCtx *g, size_t slot, uint64_t *out) {
  if (g->remat_valid == NULL || slot >= g->remat_cap ||
      g->remat_valid[slot] == 0u) {
    return 0;
  }
  if (out != NULL) {
    *out = g->remat_val[slot];
  }
  return 1;
}

/* Record slot -> constant as rematerialisable.  Returns 1 when recorded. */
static int remat_set(EmitCtx *g, size_t slot, uint64_t value) {
  if (g->remat_valid == NULL || slot >= g->remat_cap) {
    return 0;
  }
  if (g->remat_valid[slot] != 0u && g->remat_val[slot] == value) {
    return 1;
  }
  g->remat_valid[slot] = 1u;
  g->remat_val[slot] = value;
  g->fd->stats.rematerialized_constants++;
  return 1;
}

/* Forget every rematerialisation record and clean mark for slots >= `slot`. */
static void remat_clear_from(EmitCtx *g, size_t slot) {
  if (g->remat_valid == NULL || g->slot_clean == NULL) {
    return;
  }
  for (size_t s = slot; s < g->remat_cap; s++) {
    g->remat_valid[s] = 0u;
    g->slot_clean[s] = 0u;
  }
}

static void remat_clear_all(EmitCtx *g) { remat_clear_from(g, 0u); }

/* True when the frame slot already holds the cached value of `slot`. */
static int slot_is_clean(const EmitCtx *g, size_t slot) {
  return g->slot_clean != NULL && slot < g->remat_cap &&
         g->slot_clean[slot] != 0u;
}

static void slot_mark_clean(EmitCtx *g, size_t slot) {
  if (g->slot_clean != NULL && slot < g->remat_cap) {
    g->slot_clean[slot] = 1u;
  }
}

static unsigned fd_proof_bits(const EmitCtx *g, const LangIrInstr *in) {
  if (g == NULL || g->proof.flags == NULL || g->fn == NULL ||
      in == NULL) {
    return 0u;
  }
  size_t pos = (size_t)(in - g->fn->instrs);
  if (pos >= g->fn->n_instrs) {
    return 0u;
  }
  return (unsigned)g->proof.flags[pos];
}

static int fd_proof_elide(EmitCtx *g, const LangIrInstr *in, unsigned bit) {
  if ((fd_proof_bits(g, in) & bit) == 0u) {
    return 0;
  }
  g->fd->stats.proof_checks_elided++;
  return 1;
}

static int32_t fn_local_off(const EmitCtx *g, uint32_t idx) {
  (void)g;
  return -(int32_t)(8u * (size_t)(idx + 1u));
}

static int32_t fn_slot_off(const EmitCtx *g, size_t slot) {
  return -(int32_t)(8u * (g->n_locals + 1u + slot));
}

static int32_t fn_out_off(const EmitCtx *g, size_t spill) {
  return (int32_t)(-(int64_t)g->framesize + (int64_t)(8u * spill));
}

static int32_t fn_cs_save_off(const EmitCtx *g, size_t idx) {
  return fn_slot_off(g, g->an.max_depth + idx);
}

static int slot_must_store(const EmitCtx *g, size_t slot) {
  if (g->live_row == NULL || g->live_words == 0u ||
      slot >= g->live_max_depth) {
    return 1;
  }
  size_t w = slot >> 3;
  if (w >= g->live_words) {
    return 1;
  }
  unsigned v = (unsigned)g->live_row[w];
  return (int)((v >> (unsigned)(slot & 7u)) & 1u);
}

/* True when evicting a register copy of `slot` has to write the frame: the
 * slot is live and its canonical home does not already hold the value. */
static int slot_needs_store(const EmitCtx *g, size_t slot) {
  return slot_must_store(g, slot) && !slot_is_clean(g, slot);
}

static FastTpl rax_to_dest(FastTpl tpl) {
  switch (tpl) {
    case TPL_MOV_RBP_TO_RDI:
      return TPL_MOV_RDI_RAX;
    case TPL_MOV_RBP_TO_RSI:
      return TPL_MOV_RSI_RAX;
    case TPL_MOV_RBP_TO_RDX:
      return TPL_MOV_RDX_RAX;
    case TPL_MOV_RBP_TO_RCX:
      return TPL_MOV_RCX_RAX;
    case TPL_MOV_RBP_TO_R8:
      return TPL_MOV_R8_RAX;
    case TPL_MOV_RBP_TO_R9:
      return TPL_MOV_R9_RAX;
    default:
      return TPL_COUNT;
  }
}

static FastTpl rdx_to_dest(FastTpl tpl) {
  switch (tpl) {
    case TPL_MOV_RBP_TO_RDI:
      return TPL_MOV_RDI_RDX;
    case TPL_MOV_RBP_TO_RSI:
      return TPL_MOV_RSI_RDX;
    case TPL_MOV_RBP_TO_RCX:
      return TPL_MOV_RCX_RDX;
    case TPL_MOV_RBP_TO_RDX:
      return TPL_COUNT;
    case TPL_MOV_RBP_TO_R8:
      return TPL_MOV_R8_RDX;
    case TPL_MOV_RBP_TO_R9:
      return TPL_MOV_R9_RDX;
    default:
      return TPL_COUNT;
  }
}

static FastTpl r8_to_dest(FastTpl tpl) {
  switch (tpl) {
    case TPL_MOV_RBP_TO_RAX:
      return TPL_MOV_RAX_R8;
    case TPL_MOV_RBP_TO_RDX:
      return TPL_MOV_RDX_R8;
    case TPL_MOV_RBP_TO_RCX:
      return TPL_MOV_RCX_R8;
    case TPL_MOV_RBP_TO_RDI:
      return TPL_MOV_RDI_R8;
    case TPL_MOV_RBP_TO_RSI:
      return TPL_MOV_RSI_R8;
    case TPL_MOV_RBP_TO_R9:
      return TPL_MOV_R9_R8;
    default:
      return TPL_COUNT;
  }
}

static FastTpl r9_to_dest(FastTpl tpl) {
  switch (tpl) {
    case TPL_MOV_RBP_TO_RAX:
      return TPL_MOV_RAX_R9;
    case TPL_MOV_RBP_TO_RDX:
      return TPL_MOV_RDX_R9;
    case TPL_MOV_RBP_TO_RCX:
      return TPL_MOV_RCX_R9;
    case TPL_MOV_RBP_TO_RDI:
      return TPL_MOV_RDI_R9;
    case TPL_MOV_RBP_TO_RSI:
      return TPL_MOV_RSI_R9;
    case TPL_MOV_RBP_TO_R8:
      return TPL_MOV_R8_R9;
    default:
      return TPL_COUNT;
  }
}

static FastTpl cs_to_dest(size_t idx, FastTpl tpl) {
  static const FastTpl k_rax[FD_CS_REGS] = {TPL_MOV_RAX_RBX, TPL_MOV_RAX_R12,
                                            TPL_MOV_RAX_R13};
  static const FastTpl k_rdx[FD_CS_REGS] = {TPL_MOV_RDX_RBX, TPL_MOV_RDX_R12,
                                            TPL_MOV_RDX_R13};
  static const FastTpl k_rcx[FD_CS_REGS] = {TPL_MOV_RCX_RBX, TPL_MOV_RCX_R12,
                                            TPL_MOV_RCX_R13};
  static const FastTpl k_rdi[FD_CS_REGS] = {TPL_MOV_RDI_RBX, TPL_MOV_RDI_R12,
                                            TPL_MOV_RDI_R13};
  static const FastTpl k_rsi[FD_CS_REGS] = {TPL_MOV_RSI_RBX, TPL_MOV_RSI_R12,
                                            TPL_MOV_RSI_R13};
  static const FastTpl k_r8[FD_CS_REGS] = {TPL_MOV_R8_RBX, TPL_MOV_R8_R12,
                                           TPL_MOV_R8_R13};
  static const FastTpl k_r9[FD_CS_REGS] = {TPL_MOV_R9_RBX, TPL_MOV_R9_R12,
                                           TPL_MOV_R9_R13};
  if (idx >= FD_CS_REGS) {
    return TPL_COUNT;
  }
  switch (tpl) {
    case TPL_MOV_RBP_TO_RAX:
      return k_rax[idx];
    case TPL_MOV_RBP_TO_RDX:
      return k_rdx[idx];
    case TPL_MOV_RBP_TO_RCX:
      return k_rcx[idx];
    case TPL_MOV_RBP_TO_RDI:
      return k_rdi[idx];
    case TPL_MOV_RBP_TO_RSI:
      return k_rsi[idx];
    case TPL_MOV_RBP_TO_R8:
      return k_r8[idx];
    case TPL_MOV_RBP_TO_R9:
      return k_r9[idx];
    default:
      return TPL_COUNT;
  }
}

static FastTpl cs_from_rax_tpl(size_t idx) {
  static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBX_RAX, TPL_MOV_R12_RAX,
                                        TPL_MOV_R13_RAX};
  return idx < FD_CS_REGS ? k[idx] : TPL_COUNT;
}

static FastTpl cs_from_rdx_tpl(size_t idx) {
  static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBX_RDX, TPL_MOV_R12_RDX,
                                        TPL_MOV_R13_RDX};
  return idx < FD_CS_REGS ? k[idx] : TPL_COUNT;
}

static FastTpl cs_from_r8_tpl(size_t idx) {
  static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBX_R8, TPL_MOV_R12_R8,
                                        TPL_MOV_R13_R8};
  return idx < FD_CS_REGS ? k[idx] : TPL_COUNT;
}

static FastTpl cs_from_r9_tpl(size_t idx) {
  static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBX_R9, TPL_MOV_R12_R9,
                                        TPL_MOV_R13_R9};
  return idx < FD_CS_REGS ? k[idx] : TPL_COUNT;
}

static FastTpl cs_load_tpl(size_t idx) {
  static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBP_TO_RBX, TPL_MOV_RBP_TO_R12,
                                        TPL_MOV_RBP_TO_R13};
  return idx < FD_CS_REGS ? k[idx] : TPL_COUNT;
}

static FastTpl cs_store_tpl(size_t idx) {
  static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBX_TO_RBP, TPL_MOV_R12_TO_RBP,
                                        TPL_MOV_R13_TO_RBP};
  return idx < FD_CS_REGS ? k[idx] : TPL_COUNT;
}

static FastTpl cs_imm_tpl(size_t idx) {
  static const FastTpl k[FD_CS_REGS] = {TPL_MOV_IMM64_RBX, TPL_MOV_IMM64_R12,
                                        TPL_MOV_IMM64_R13};
  return idx < FD_CS_REGS ? k[idx] : TPL_COUNT;
}

static void cs_note_write(EmitCtx *g, size_t idx) {
  if (idx >= FD_CS_REGS || g->cs_dirty[idx]) {
    return;
  }
  g->fd->stats.callee_register_writes++;
  g->cs_dirty[idx] = 1;
}

/* ---- cross-block local-variable pin register helpers ---- */
static int pin_is_cs(unsigned char pin) {
  return pin >= 1u && pin <= (unsigned char)FD_CS_REGS;
}

static size_t pin_cs_index(unsigned char pin) { return (size_t)(pin - 1u); }

static int pin_is_caller(unsigned char pin) {
  return pin == FD_PIN_R10 || pin == FD_PIN_R11;
}

static int fn_local_is_pinned(const EmitCtx *g, uint32_t idx) {
  return g->local_pin != NULL && idx < g->n_locals &&
         g->local_pin[idx] != FD_PIN_NONE;
}

static unsigned char fn_local_pin_code(const EmitCtx *g, uint32_t idx) {
  return fn_local_is_pinned(g, idx) ? g->local_pin[idx] : FD_PIN_NONE;
}

static void pin_note_write(EmitCtx *g, unsigned char pin) {
  if (pin_is_cs(pin)) {
    cs_note_write(g, pin_cs_index(pin));
  }
}

/* Load a pinned local into an operand destination (base template named after
 * the rbp-relative destination form). */
static FastTpl pin_to_dest_tpl(unsigned char pin, FastTpl dest) {
  if (pin_is_cs(pin)) {
    return cs_to_dest(pin_cs_index(pin), dest);
  }
  if (pin == FD_PIN_R10) {
    switch (dest) {
      case TPL_MOV_RBP_TO_RAX:
        return TPL_MOV_RAX_R10;
      case TPL_MOV_RBP_TO_RDX:
        return TPL_MOV_RDX_R10;
      case TPL_MOV_RBP_TO_R8:
        return TPL_MOV_R8_R10;
      case TPL_MOV_RBP_TO_R9:
        return TPL_MOV_R9_R10;
      default:
        return TPL_COUNT;
    }
  }
  if (pin == FD_PIN_R11) {
    switch (dest) {
      case TPL_MOV_RBP_TO_RAX:
        return TPL_MOV_RAX_R11;
      case TPL_MOV_RBP_TO_RDX:
        return TPL_MOV_RDX_R11;
      case TPL_MOV_RBP_TO_R8:
        return TPL_MOV_R8_R11;
      case TPL_MOV_RBP_TO_R9:
        return TPL_MOV_R9_R11;
      default:
        return TPL_COUNT;
    }
  }
  return TPL_COUNT;
}

static FastTpl pin_from_rax_tpl(unsigned char pin) {
  if (pin_is_cs(pin)) {
    return cs_from_rax_tpl(pin_cs_index(pin));
  }
  if (pin == FD_PIN_R10) {
    return TPL_MOV_R10_RAX;
  }
  if (pin == FD_PIN_R11) {
    return TPL_MOV_R11_RAX;
  }
  return TPL_COUNT;
}

static FastTpl pin_from_rdx_tpl(unsigned char pin) {
  if (pin_is_cs(pin)) {
    return cs_from_rdx_tpl(pin_cs_index(pin));
  }
  if (pin == FD_PIN_R10) {
    return TPL_MOV_R10_RDX;
  }
  if (pin == FD_PIN_R11) {
    return TPL_MOV_R11_RDX;
  }
  return TPL_COUNT;
}

static FastTpl pin_from_r8_tpl(unsigned char pin) {
  if (pin_is_cs(pin)) {
    return cs_from_r8_tpl(pin_cs_index(pin));
  }
  if (pin == FD_PIN_R10) {
    return TPL_MOV_R10_R8;
  }
  if (pin == FD_PIN_R11) {
    return TPL_MOV_R11_R8;
  }
  return TPL_COUNT;
}

static FastTpl pin_from_r9_tpl(unsigned char pin) {
  if (pin_is_cs(pin)) {
    return cs_from_r9_tpl(pin_cs_index(pin));
  }
  if (pin == FD_PIN_R10) {
    return TPL_MOV_R10_R9;
  }
  if (pin == FD_PIN_R11) {
    return TPL_MOV_R11_R9;
  }
  return TPL_COUNT;
}

static FastTpl pin_imm_tpl(unsigned char pin) {
  if (pin_is_cs(pin)) {
    return cs_imm_tpl(pin_cs_index(pin));
  }
  if (pin == FD_PIN_R10) {
    return TPL_MOV_IMM64_R10;
  }
  if (pin == FD_PIN_R11) {
    return TPL_MOV_IMM64_R11;
  }
  return TPL_COUNT;
}

static FastTpl pin_load_mem_tpl(unsigned char pin) {
  if (pin_is_cs(pin)) {
    return cs_load_tpl(pin_cs_index(pin));
  }
  if (pin == FD_PIN_R10) {
    return TPL_MOV_RBP_TO_R10;
  }
  if (pin == FD_PIN_R11) {
    return TPL_MOV_RBP_TO_R11;
  }
  return TPL_COUNT;
}

static FastTpl pin_store_mem_tpl(unsigned char pin) {
  if (pin_is_cs(pin)) {
    return cs_store_tpl(pin_cs_index(pin));
  }
  if (pin == FD_PIN_R10) {
    return TPL_MOV_R10_TO_RBP;
  }
  if (pin == FD_PIN_R11) {
    return TPL_MOV_R11_TO_RBP;
  }
  return TPL_COUNT;
}

static FastTpl pin_from_arg_tpl(unsigned char pin, size_t gi) {
  /* gi: 0 RDI, 1 RSI, 2 RDX, 3 RCX, 4 R8, 5 R9 */
  if (pin_is_cs(pin)) {
    size_t idx = pin_cs_index(pin);
    if (gi == 0) {
      static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBX_RDI, TPL_MOV_R12_RDI,
                                            TPL_MOV_R13_RDI};
      return k[idx];
    }
    if (gi == 1) {
      static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBX_RSI, TPL_MOV_R12_RSI,
                                            TPL_MOV_R13_RSI};
      return k[idx];
    }
    if (gi == 2) {
      return cs_from_rdx_tpl(idx);
    }
    if (gi == 3) {
      static const FastTpl k[FD_CS_REGS] = {TPL_MOV_RBX_RCX, TPL_MOV_R12_RCX,
                                            TPL_MOV_R13_RCX};
      return k[idx];
    }
    if (gi == 4) {
      return cs_from_r8_tpl(idx);
    }
    if (gi == 5) {
      return cs_from_r9_tpl(idx);
    }
    return TPL_COUNT;
  }
  if (pin == FD_PIN_R10) {
    switch (gi) {
      case 0:
        return TPL_MOV_R10_RDI;
      case 1:
        return TPL_MOV_R10_RSI;
      case 2:
        return TPL_MOV_R10_RDX;
      case 3:
        return TPL_MOV_R10_RCX;
      case 4:
        return TPL_MOV_R10_R8;
      case 5:
        return TPL_MOV_R10_R9;
      default:
        return TPL_COUNT;
    }
  }
  if (pin == FD_PIN_R11) {
    switch (gi) {
      case 0:
        return TPL_MOV_R11_RDI;
      case 1:
        return TPL_MOV_R11_RSI;
      case 2:
        return TPL_MOV_R11_RDX;
      case 3:
        return TPL_MOV_R11_RCX;
      case 4:
        return TPL_MOV_R11_R8;
      case 5:
        return TPL_MOV_R11_R9;
      default:
        return TPL_COUNT;
    }
  }
  return TPL_COUNT;
}

/* True for instructions that may clobber caller-saved registers (calls,
 * syscalls, aggregate allocation helpers, string concat and shared-runtime
 * checked helpers). */
static int instr_clobbers_pins(const LangIrInstr *in) {
  switch (in->op) {
    case LIR_CALL:
    case LIR_CALL_BUILTIN:
    case LIR_CALL_INDIRECT:
    case LIR_ARRAY_NEW:
    case LIR_STRUCT_NEW:
    case LIR_ARRAY_SET:
    case LIR_STRUCT_SET:
    case LIR_BOX_NEW:
    case LIR_BOX_SET:
    case LIR_BOX_FREE:
    case LIR_ENUM_NEW:
    case LIR_VIEW_NEW:
    case LIR_CAST:
    case LIR_NEG:
      return 1;
    case LIR_ADD:
      return in->type == LIR_T_STR;
    default:
      return 0;
  }
}

/* Look up the known constant value of pinned local `idx`. */
static int pin_const_lookup(const EmitCtx *g, size_t idx, uint64_t *out) {
  if (g->pin_const_state == NULL || g->pin_const_val == NULL ||
      idx >= g->n_locals || g->pin_const_state[idx] == FD_PCONST_NONE) {
    return 0;
  }
  *out = g->pin_const_val[idx];
  return 1;
}

/* Record the outcome of a store to pinned local `idx`. */
static void pin_const_note(EmitCtx *g, size_t idx, int known, uint64_t value) {
  if (g->pin_const_state == NULL || g->pin_const_val == NULL ||
      idx >= g->n_locals || g->pin_const_state[idx] == FD_PCONST_FIXED) {
    return;
  }
  g->pin_const_state[idx] = FD_PCONST_NONE;
  if (known) {
    g->pin_const_state[idx] = FD_PCONST_BLOCK;
    g->pin_const_val[idx] = value;
  }
}

/* Block-local facts do not survive a control-flow join. */
static void pin_const_join(EmitCtx *g) {
  if (g->pin_const_state == NULL) {
    return;
  }
  for (size_t i = 0; i < g->n_locals; i++) {
    if (g->pin_const_state[i] == FD_PCONST_BLOCK) {
      g->pin_const_state[i] = FD_PCONST_NONE;
    }
  }
}

static void evict_cs(EmitCtx *g, size_t idx) {
  if (idx >= FD_CS_REGS || !g->cs_valid[idx]) {
    return;
  }
  if (slot_needs_store(g, g->cs_slot[idx])) {
    g->fd->stats.slot_stores++;
    g->fd->stats.callee_register_spills++;
    fd_disp(g->fd, cs_store_tpl(idx), fn_slot_off(g, g->cs_slot[idx]));
  } else {
    g->fd->stats.slot_stores_elided++;
  }
  g->cs_valid[idx] = 0;
}

static int cs_find_slot(const EmitCtx *g, size_t slot) {
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    if (!g->cs_reserved[i] && g->cs_valid[i] && g->cs_slot[i] == slot) {
      return (int)i;
    }
  }
  return -1;
}

static int cs_find_free(const EmitCtx *g) {
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    if (!g->cs_reserved[i] && !g->cs_valid[i]) {
      return (int)i;
    }
  }
  return -1;
}

static void cache_drop_cs_slot(EmitCtx *g, size_t slot) {
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    if (g->cs_valid[i] && g->cs_slot[i] == slot) {
      g->cs_valid[i] = 0;
    }
  }
}

static void cache_assign_cs(EmitCtx *g, size_t idx, size_t slot) {
  cs_note_write(g, idx);
  g->cs_valid[idx] = 1;
  g->cs_slot[idx] = slot;
}

static int cache_place_in_cs(EmitCtx *g, size_t slot) {
  int existing = cs_find_slot(g, slot);
  if (existing >= 0) {
    return existing;
  }
  int idx = cs_find_free(g);
  if (idx < 0) {
    /* deterministic victim: lowest-numbered non-reserved callee reg */
    for (size_t i = 0; i < FD_CS_REGS; i++) {
      if (!g->cs_reserved[i]) {
        idx = (int)i;
        break;
      }
    }
    if (idx < 0) {
      return -1;
    }
    evict_cs(g, (size_t)idx);
  }
  cache_assign_cs(g, (size_t)idx, slot);
  return idx;
}

/* Move a cached caller-saved/vconst slot value into a callee-saved register
 * (allocating or spilling a victim when necessary).  Returns 1 on success;
 * `existed` is set when the slot already had a callee-saved home. */
static int cache_move_slot_to_cs(EmitCtx *g, size_t slot, int *existed) {
  int ci = cs_find_slot(g, slot);
  if (ci >= 0) {
    if (existed != NULL) {
      *existed = 1;
    }
    return ci;
  }
  if (existed != NULL) {
    *existed = 0;
  }
  int idx = cache_place_in_cs(g, slot);
  if (g->rax_valid && g->rax_slot == slot) {
    if (g->rax_const_valid) {
      fd_imm64(g->fd, cs_imm_tpl((size_t)idx), g->rax_const);
    } else {
      fd_plain(g->fd, cs_from_rax_tpl((size_t)idx));
    }
    g->rax_valid = 0;
    g->rax_const_valid = 0;
  } else if (g->rdx_valid && g->rdx_slot == slot) {
    fd_plain(g->fd, cs_from_rdx_tpl((size_t)idx));
    g->rdx_valid = 0;
  } else if (g->r8_valid && g->r8_slot == slot) {
    fd_plain(g->fd, cs_from_r8_tpl((size_t)idx));
    g->r8_valid = 0;
  } else if (g->r9_valid && g->r9_slot == slot) {
    fd_plain(g->fd, cs_from_r9_tpl((size_t)idx));
    g->r9_valid = 0;
  } else if (g->vconst_valid && g->vconst_slot == slot) {
    fd_imm64(g->fd, cs_imm_tpl((size_t)idx), g->vconst);
    g->vconst_valid = 0;
  }
  return idx;
}

/* Clear caller-saved/virtual cache state but retain callee-saved homes for
 * slots below `base` (fused stubs and helpers preserve RBX/R12/R13). */
static void cache_drop_caller_keep_cs(EmitCtx *g, size_t base) {
  g->rax_valid = 0;
  g->rax_const_valid = 0;
  g->rdx_valid = 0;
  g->r8_valid = 0;
  g->r9_valid = 0;
  g->vconst_valid = 0;
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    if (g->cs_valid[i] && g->cs_slot[i] >= base) {
      g->cs_valid[i] = 0;
    }
  }
  remat_clear_from(g, base);
}

/* Forget caller-saved copies of slots below `base` whose frame slot already
 * holds the value: reloading them later is cheaper than moving them into a
 * callee-saved register across a clobber. */
static void cache_release_clean_caller(EmitCtx *g, size_t base) {
  if (g->rax_valid && g->rax_slot < base && slot_is_clean(g, g->rax_slot)) {
    g->rax_valid = 0;
    g->rax_const_valid = 0;
  }
  if (g->rdx_valid && g->rdx_slot < base && slot_is_clean(g, g->rdx_slot)) {
    g->rdx_valid = 0;
  }
  if (g->r8_valid && g->r8_slot < base && slot_is_clean(g, g->r8_slot)) {
    g->r8_valid = 0;
  }
  if (g->r9_valid && g->r9_slot < base && slot_is_clean(g, g->r9_slot)) {
    g->r9_valid = 0;
  }
}

static void cache_preserve_below_to_cs(EmitCtx *g, size_t boundary,
                                       const unsigned char *row) {
  cache_release_clean_caller(g, boundary);
  const unsigned char *saved = g->live_row;
  g->live_row = row;
  for (int pass = 0; pass < 5; pass++) {
    size_t slot = 0;
    int found = 0;
    switch (pass) {
      case 0:
        if (g->rax_valid && g->rax_slot < boundary) {
          slot = g->rax_slot;
          found = 1;
        }
        break;
      case 1:
        if (g->rdx_valid && g->rdx_slot < boundary) {
          slot = g->rdx_slot;
          found = 1;
        }
        break;
      case 2:
        if (g->r8_valid && g->r8_slot < boundary) {
          slot = g->r8_slot;
          found = 1;
        }
        break;
      case 3:
        if (g->r9_valid && g->r9_slot < boundary) {
          slot = g->r9_slot;
          found = 1;
        }
        break;
      default:
        if (g->vconst_valid && g->vconst_slot < boundary) {
          slot = g->vconst_slot;
          found = 1;
        }
        break;
    }
    if (!found) {
      continue;
    }
    if (!slot_must_store(g, slot)) {
      g->fd->stats.slot_stores_elided++;
      if (pass == 0) {
        g->rax_valid = 0;
        g->rax_const_valid = 0;
      } else if (pass == 1) {
        g->rdx_valid = 0;
      } else if (pass == 2) {
        g->r8_valid = 0;
      } else if (pass == 3) {
        g->r9_valid = 0;
      } else {
        g->vconst_valid = 0;
      }
      continue;
    }
    /* A known constant below the boundary is rematerialised at its uses
     * instead of occupying a callee-saved register across the stub. */
    if (pass == 0 && g->rax_valid && g->rax_const_valid &&
        remat_set(g, slot, g->rax_const)) {
      g->rax_valid = 0;
      g->rax_const_valid = 0;
      continue;
    }
    if (pass == 4 && g->vconst_valid && remat_set(g, slot, g->vconst)) {
      g->vconst_valid = 0;
      continue;
    }
    int existed = 0;
    (void)cache_move_slot_to_cs(g, slot, &existed);
    if (existed) {
      if (pass == 0) {
        g->rax_valid = 0;
        g->rax_const_valid = 0;
      } else if (pass == 1) {
        g->rdx_valid = 0;
      } else if (pass == 2) {
        g->r8_valid = 0;
      } else if (pass == 3) {
        g->r9_valid = 0;
      } else {
        g->vconst_valid = 0;
      }
    }
  }
  g->live_row = saved;
}

static FastTpl imm_to_dest(FastTpl tpl) {
  switch (tpl) {
    case TPL_MOV_RBP_TO_RDI:
      return TPL_MOV_IMM64_RDI;
    case TPL_MOV_RBP_TO_RSI:
      return TPL_MOV_IMM64_RSI;
    case TPL_MOV_RBP_TO_RCX:
      return TPL_MOV_IMM64_RCX;
    case TPL_MOV_RBP_TO_RDX:
      return TPL_MOV_IMM64_RDX;
    case TPL_MOV_RBP_TO_R8:
      return TPL_MOV_IMM64_R8;
    case TPL_MOV_RBP_TO_R9:
      return TPL_MOV_IMM64_R9;
    case TPL_MOV_RBP_TO_RAX:
      return TPL_MOV_IMM64_RAX;
    default:
      return TPL_COUNT;
  }
}

static void emit_imm_rax(EmitCtx *g, uint64_t value) {
  fd_imm64(g->fd, TPL_MOV_IMM64_RAX, value);
}

static void emit_store_slot_rax(EmitCtx *g, size_t slot) {
  g->fd->stats.slot_stores++;
  fd_disp(g->fd, TPL_MOV_RAX_TO_RBP, fn_slot_off(g, slot));
}

/* True when the canonical 64-bit value equals its sign-extended 32-bit
 * representation, i.e. can be patched into a signed imm32 encoding. */
static int fd_const_fits_simm32(uint64_t v) {
  return v <= (uint64_t)INT32_MAX ||
         v >= (uint64_t)(int64_t)INT32_MIN;
}

/* Store a known constant into a stack slot without clobbering RAX (the
 * caller may be preserving an argument value in RAX). */
static void emit_const_store_slot(EmitCtx *g, size_t slot, uint64_t v) {
  int32_t disp = fn_slot_off(g, slot);
  if (fd_const_fits_simm32(v)) {
    uint64_t imms[4] = {(uint64_t)(uint32_t)disp, (uint32_t)v & 0xffffffffu,
                        0, 0};
    g->fd->stats.slot_stores++;
    (void)fd_emit_raw4(g->fd, TPL_MOV_IMM32_TO_RBP, imms);
    return;
  }
  fd_plain(g->fd, TPL_PUSH_RAX);
  emit_imm_rax(g, v);
  emit_store_slot_rax(g, slot);
  fd_plain(g->fd, TPL_POP_RAX);
}

/* Store the cached RAX value to its canonical frame slot if that slot is
 * live at the current program point; otherwise the store is elided (dead
 * store elimination).  Clears the RAX cache entry. */
static void evict_rax(EmitCtx *g) {
  if (!g->rax_valid) {
    return;
  }
  if (slot_needs_store(g, g->rax_slot)) {
    emit_store_slot_rax(g, g->rax_slot);
  } else {
    g->fd->stats.slot_stores_elided++;
  }
  g->rax_valid = 0;
  g->rax_const_valid = 0;
}

static void evict_rdx(EmitCtx *g) {
  if (!g->rdx_valid) {
    return;
  }
  if (slot_needs_store(g, g->rdx_slot)) {
    g->fd->stats.slot_stores++;
    fd_disp(g->fd, TPL_MOV_RDX_TO_RBP, fn_slot_off(g, g->rdx_slot));
  } else {
    g->fd->stats.slot_stores_elided++;
  }
  g->rdx_valid = 0;
}

static void evict_r8(EmitCtx *g) {
  if (!g->r8_valid) {
    return;
  }
  if (slot_needs_store(g, g->r8_slot)) {
    g->fd->stats.slot_stores++;
    g->fd->stats.extra_register_spills++;
    fd_disp(g->fd, TPL_MOV_R8_TO_RBP, fn_slot_off(g, g->r8_slot));
  } else {
    g->fd->stats.slot_stores_elided++;
  }
  g->r8_valid = 0;
}

static void evict_r9(EmitCtx *g) {
  if (!g->r9_valid) {
    return;
  }
  if (slot_needs_store(g, g->r9_slot)) {
    g->fd->stats.slot_stores++;
    g->fd->stats.extra_register_spills++;
    fd_disp(g->fd, TPL_MOV_R9_TO_RBP, fn_slot_off(g, g->r9_slot));
  } else {
    g->fd->stats.slot_stores_elided++;
  }
  g->r9_valid = 0;
}

/* Preserve a live RAX value by moving it into a free register instead of
 * spilling to its canonical frame slot.  Returns 1 when RAX was freed. */
static int cache_relocate_rax(EmitCtx *g) {
  if (!g->rax_valid) {
    return 1;
  }
  if (!slot_needs_store(g, g->rax_slot)) {
    g->fd->stats.slot_stores_elided++;
    g->rax_valid = 0;
    g->rax_const_valid = 0;
    return 1;
  }
  size_t slot = g->rax_slot;
  if (g->in_call_args) {
    /* Argument registers may already hold values; only a callee-saved
     * register (never an ABI argument register) is safe to relocate to. */
    int ci = cs_find_free(g);
    if (ci >= 0) {
      fd_plain(g->fd, cs_from_rax_tpl((size_t)ci));
      cache_assign_cs(g, (size_t)ci, slot);
      g->rax_valid = 0;
      g->rax_const_valid = 0;
      return 1;
    }
    return 0;
  }
  if (!g->rdx_valid) {
    fd_plain(g->fd, TPL_MOV_RDX_RAX);
    g->rdx_valid = 1;
    g->rdx_slot = slot;
    g->rax_valid = 0;
    g->rax_const_valid = 0;
    return 1;
  }
  if (!g->r8_valid) {
    fd_plain(g->fd, TPL_MOV_R8_RAX);
    g->r8_valid = 1;
    g->r8_slot = slot;
    g->rax_valid = 0;
    g->rax_const_valid = 0;
    g->fd->stats.extra_register_writes++;
    return 1;
  }
  if (!g->r9_valid) {
    fd_plain(g->fd, TPL_MOV_R9_RAX);
    g->r9_valid = 1;
    g->r9_slot = slot;
    g->rax_valid = 0;
    g->rax_const_valid = 0;
    g->fd->stats.extra_register_writes++;
    return 1;
  }
  int ci = cs_find_free(g);
  if (ci >= 0) {
    fd_plain(g->fd, cs_from_rax_tpl((size_t)ci));
    cache_assign_cs(g, (size_t)ci, slot);
    g->rax_valid = 0;
    g->rax_const_valid = 0;
    return 1;
  }
  return 0;
}

static void make_rax_free(EmitCtx *g) {
  if (!cache_relocate_rax(g)) {
    evict_rax(g);
  }
}

/* Canonicalise every cached value (live slots only) and clear the cache. */
static void cache_flush(EmitCtx *g) {
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    evict_cs(g, i);
  }
  if (g->r9_valid) {
    evict_r9(g);
  }
  if (g->r8_valid) {
    evict_r8(g);
  }
  if (g->rax_valid) {
    evict_rax(g);
  }
  if (g->rdx_valid) {
    evict_rdx(g);
  }
  if (g->vconst_valid) {
    if (slot_must_store(g, g->vconst_slot)) {
      emit_const_store_slot(g, g->vconst_slot, g->vconst);
    } else {
      g->fd->stats.slot_stores_elided++;
    }
    g->vconst_valid = 0;
  }
  if (g->remat_valid != NULL) {
    for (size_t s = 0; s < g->remat_cap; s++) {
      if (g->remat_valid[s] == 0u) {
        continue;
      }
      if (slot_must_store(g, s)) {
        emit_const_store_slot(g, s, g->remat_val[s]);
      } else {
        g->fd->stats.slot_stores_elided++;
      }
      g->remat_valid[s] = 0u;
    }
  }
  remat_clear_all(g);
}

/* Drop all cached metadata without emitting stores (values dead/consumed). */
static void cache_drop(EmitCtx *g) {
  g->rax_valid = 0;
  g->rax_const_valid = 0;
  g->rdx_valid = 0;
  g->r8_valid = 0;
  g->r9_valid = 0;
  g->vconst_valid = 0;
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    g->cs_valid[i] = 0;
  }
  remat_clear_all(g);
}

/* Drop cached metadata for consumed slots >= `base` only; register copies
 * and rematerialisation records of lower slots stay valid. */
static void cache_drop_from(EmitCtx *g, size_t base) {
  if (g->rax_valid && g->rax_slot >= base) {
    g->rax_valid = 0;
    g->rax_const_valid = 0;
  }
  if (g->rdx_valid && g->rdx_slot >= base) {
    g->rdx_valid = 0;
  }
  if (g->r8_valid && g->r8_slot >= base) {
    g->r8_valid = 0;
  }
  if (g->r9_valid && g->r9_slot >= base) {
    g->r9_valid = 0;
  }
  if (g->vconst_valid && g->vconst_slot >= base) {
    g->vconst_valid = 0;
  }
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    if (g->cs_valid[i] && g->cs_slot[i] >= base) {
      g->cs_valid[i] = 0;
    }
  }
  remat_clear_from(g, base);
}

/* Consume a single slot's cached value without storing it to the frame. */
static void cache_discard_slot(EmitCtx *g, size_t slot) {
  remat_clear_from(g, slot);
  if (g->vconst_valid && g->vconst_slot == slot) {
    g->vconst_valid = 0;
  }
  if (g->rax_valid && g->rax_slot == slot) {
    g->rax_valid = 0;
    g->rax_const_valid = 0;
  }
  if (g->rdx_valid && g->rdx_slot == slot) {
    g->rdx_valid = 0;
  }
  if (g->r8_valid && g->r8_slot == slot) {
    g->r8_valid = 0;
  }
  if (g->r9_valid && g->r9_slot == slot) {
    g->r9_valid = 0;
  }
  cache_drop_cs_slot(g, slot);
}

/* Flush cached slots strictly below `base` (live ones stored) and drop
 * cached argument slots >= base.  Used before calls/syscalls that clobber
 * RAX and all other caller-saved registers. */
static void cache_prepare_call(EmitCtx *g, size_t base) {
  cache_release_clean_caller(g, base);
  /* Callee-saved registers survive the call.  Keep live-below-base values
   * already resident there; drop consumed/dead entries. */
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    if (!g->cs_valid[i]) {
      continue;
    }
    if (g->cs_slot[i] >= base) {
      g->cs_valid[i] = 0;
    } else if (!slot_must_store(g, g->cs_slot[i])) {
      g->fd->stats.slot_stores_elided++;
      g->cs_valid[i] = 0;
    } else {
      g->fd->stats.callee_register_preserves++;
    }
  }
  if (g->r9_valid) {
    if (g->r9_slot < base && slot_must_store(g, g->r9_slot)) {
      if (cs_find_slot(g, g->r9_slot) >= 0) {
        g->fd->stats.callee_register_preserves++;
      } else {
        int idx = cache_place_in_cs(g, g->r9_slot);
        fd_plain(g->fd, cs_from_r9_tpl((size_t)idx));
        g->fd->stats.callee_register_preserves++;
      }
    } else if (g->r9_slot < base) {
      g->fd->stats.slot_stores_elided++;
    }
    g->r9_valid = 0;
  }
  if (g->r8_valid) {
    if (g->r8_slot < base && slot_must_store(g, g->r8_slot)) {
      if (cs_find_slot(g, g->r8_slot) >= 0) {
        g->fd->stats.callee_register_preserves++;
      } else {
        int idx = cache_place_in_cs(g, g->r8_slot);
        fd_plain(g->fd, cs_from_r8_tpl((size_t)idx));
        g->fd->stats.callee_register_preserves++;
      }
    } else if (g->r8_slot < base) {
      g->fd->stats.slot_stores_elided++;
    }
    g->r8_valid = 0;
  }
  if (g->rdx_valid) {
    if (g->rdx_slot < base && slot_must_store(g, g->rdx_slot)) {
      if (cs_find_slot(g, g->rdx_slot) >= 0) {
        g->fd->stats.callee_register_preserves++;
      } else {
        int idx = cache_place_in_cs(g, g->rdx_slot);
        fd_plain(g->fd, cs_from_rdx_tpl((size_t)idx));
        g->fd->stats.callee_register_preserves++;
      }
    } else if (g->rdx_slot < base) {
      g->fd->stats.slot_stores_elided++;
    }
    g->rdx_valid = 0;
  }
  if (g->rax_valid) {
    if (g->rax_slot < base && slot_must_store(g, g->rax_slot)) {
      if (g->rax_const_valid && remat_set(g, g->rax_slot, g->rax_const)) {
        /* Rematerialised at its uses instead of a callee-saved move. */
      } else if (cs_find_slot(g, g->rax_slot) >= 0) {
        g->fd->stats.callee_register_preserves++;
      } else {
        int idx = cache_place_in_cs(g, g->rax_slot);
        if (g->rax_const_valid) {
          fd_imm64(g->fd, cs_imm_tpl((size_t)idx), g->rax_const);
        } else {
          fd_plain(g->fd, cs_from_rax_tpl((size_t)idx));
        }
        g->fd->stats.callee_register_preserves++;
      }
    } else if (g->rax_slot < base) {
      g->fd->stats.slot_stores_elided++;
    }
    g->rax_valid = 0;
    g->rax_const_valid = 0;
  }
  if (g->vconst_valid) {
    if (g->vconst_slot < base) {
      if (slot_must_store(g, g->vconst_slot)) {
        if (remat_set(g, g->vconst_slot, g->vconst)) {
          /* Rematerialised at its uses instead of a callee-saved move. */
        } else if (cs_find_slot(g, g->vconst_slot) >= 0) {
          g->fd->stats.callee_register_preserves++;
        } else {
          int idx = cache_place_in_cs(g, g->vconst_slot);
          fd_imm64(g->fd, cs_imm_tpl((size_t)idx), g->vconst);
          g->fd->stats.callee_register_preserves++;
        }
      } else {
        g->fd->stats.slot_stores_elided++;
      }
    }
    g->vconst_valid = 0;
  }
}

/* Record a produced result held in RAX for operand slot `slot`.  Any cached
 * representation of that slot (or operand slots above it) is consumed. */
static void cache_set_result(EmitCtx *g, size_t slot) {
  if (g->vconst_valid && g->vconst_slot >= slot) {
    g->vconst_valid = 0;
  }
  if (g->rdx_valid && g->rdx_slot >= slot) {
    g->rdx_valid = 0;
  }
  if (g->r8_valid && g->r8_slot >= slot) {
    g->r8_valid = 0;
  }
  if (g->r9_valid && g->r9_slot >= slot) {
    g->r9_valid = 0;
  }
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    if (g->cs_valid[i] && g->cs_slot[i] >= slot) {
      g->cs_valid[i] = 0;
    }
  }
  remat_clear_from(g, slot);
  g->rax_valid = 1;
  g->rax_slot = slot;
  g->rax_const_valid = 0;
  g->fd->stats.accumulator_writes++;
}

/* Push a known constant value for operand slot `slot` without emitting code
 * when possible.  Only one virtual constant is tracked: an older one is
 * materialised into RAX (evicting any older cached slot first). */
static void set_vconst(EmitCtx *g, size_t slot, uint64_t value) {
  if (g->vconst_valid && g->vconst_slot != slot) {
    size_t old_slot = g->vconst_slot;
    uint64_t old_val = g->vconst;
    evict_rax(g);
    emit_imm_rax(g, old_val);
    g->vconst_valid = 0;
    g->rax_valid = 1;
    g->rax_slot = old_slot;
    g->rax_const_valid = 1;
    g->rax_const = old_val;
  }
  if (g->rax_valid && g->rax_slot == slot) {
    g->rax_valid = 0;
    g->rax_const_valid = 0;
  }
  if (g->rdx_valid && g->rdx_slot == slot) {
    g->rdx_valid = 0;
  }
  if (g->r8_valid && g->r8_slot == slot) {
    g->r8_valid = 0;
  }
  if (g->r9_valid && g->r9_slot == slot) {
    g->r9_valid = 0;
  }
  cache_drop_cs_slot(g, slot);
  remat_clear_from(g, slot);
  g->vconst_valid = 1;
  g->vconst_slot = slot;
  g->vconst = value;
  g->fd->stats.accumulator_writes++;
}

/* Ensure RAX holds the value of operand slot `slot`, materialising a virtual
 * constant or loading from the canonical frame slot as needed. */
static void force_rax_slot(EmitCtx *g, size_t slot) {
  if (g->vconst_valid && g->vconst_slot == slot) {
    uint64_t val = g->vconst;
    evict_rax(g);
    emit_imm_rax(g, val);
    g->vconst_valid = 0;
    g->rax_valid = 1;
    g->rax_slot = slot;
    g->rax_const_valid = 1;
    g->rax_const = val;
    g->fd->stats.accumulator_reads++;
    return;
  }
  if (g->rax_valid && g->rax_slot == slot) {
    g->fd->stats.accumulator_reads++;
    return;
  }
  if (g->rdx_valid && g->rdx_slot == slot) {
    evict_rax(g);
    fd_plain(g->fd, TPL_MOV_RAX_RDX);
    g->rdx_valid = 0;
    g->rax_valid = 1;
    g->rax_slot = slot;
    g->rax_const_valid = 0;
    g->fd->stats.accumulator_reads++;
    return;
  }
  if (g->r8_valid && g->r8_slot == slot) {
    evict_rax(g);
    fd_plain(g->fd, TPL_MOV_RAX_R8);
    g->r8_valid = 0;
    g->rax_valid = 1;
    g->rax_slot = slot;
    g->rax_const_valid = 0;
    g->fd->stats.accumulator_reads++;
    g->fd->stats.extra_register_reads++;
    return;
  }
  if (g->r9_valid && g->r9_slot == slot) {
    evict_rax(g);
    fd_plain(g->fd, TPL_MOV_RAX_R9);
    g->r9_valid = 0;
    g->rax_valid = 1;
    g->rax_slot = slot;
    g->rax_const_valid = 0;
    g->fd->stats.accumulator_reads++;
    g->fd->stats.extra_register_reads++;
    return;
  }
  {
    int ci = cs_find_slot(g, slot);
    if (ci >= 0) {
      evict_rax(g);
      fd_plain(g->fd, cs_to_dest((size_t)ci, TPL_MOV_RBP_TO_RAX));
      g->cs_valid[ci] = 0;
      g->rax_valid = 1;
      g->rax_slot = slot;
      g->rax_const_valid = 0;
      g->fd->stats.accumulator_reads++;
      g->fd->stats.callee_register_reads++;
      return;
    }
  }
  {
    uint64_t rv = 0;
    if (remat_lookup(g, slot, &rv)) {
      g->remat_valid[slot] = 0u;
      make_rax_free(g);
      emit_imm_rax(g, rv);
      g->rax_valid = 1;
      g->rax_slot = slot;
      g->rax_const_valid = 1;
      g->rax_const = rv;
      g->fd->stats.accumulator_reads++;
      g->fd->stats.rematerialized_reads++;
      return;
    }
  }
  make_rax_free(g);
  fd_disp(g->fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(g, slot));
  g->fd->stats.slot_loads++;
  g->rax_valid = 1;
  g->rax_slot = slot;
  g->rax_const_valid = 0;
}

static void emit_load_slot_rax(EmitCtx *g, size_t slot) {
  force_rax_slot(g, slot);
}

/* Load operand slot `slot` into the ABI register selected by `tpl` (a
 * MOV_RBP_TO_<reg> template).  Consumes cached/virtual-constant values
 * without a frame-slot load and never clobbers an unrelated cached RAX
 * value when loading into a non-RAX destination. */
static void emit_load_slot(EmitCtx *g, size_t slot, FastTpl tpl) {
  Fd *fd = g->fd;
  int was_rax = g->rax_valid && g->rax_slot == slot;
  int was_vconst = g->vconst_valid && g->vconst_slot == slot;
  int was_rdx = g->rdx_valid && g->rdx_slot == slot;
  int was_r8 = g->r8_valid && g->r8_slot == slot;
  int was_r9 = g->r9_valid && g->r9_slot == slot;
  int was_cs = cs_find_slot(g, slot);
  uint64_t remat_v = 0;
  int was_remat = remat_lookup(g, slot, &remat_v);
  if (tpl == TPL_MOV_RBP_TO_RDX && !was_rdx) {
    evict_rdx(g); /* destination RDX clobbers any unrelated cached value */
  }
  if (tpl == TPL_MOV_RBP_TO_R8 && !was_r8) {
    evict_r8(g);
  }
  if (tpl == TPL_MOV_RBP_TO_R9 && !was_r9) {
    evict_r9(g);
  }
  if (tpl == TPL_MOV_RBP_TO_RAX) {
    if (was_vconst) {
      uint64_t val = g->vconst;
      make_rax_free(g);
      emit_imm_rax(g, val);
      g->fd->stats.accumulator_reads++;
      g->vconst_valid = 0;
    } else if (was_rax) {
      g->fd->stats.accumulator_reads++;
      g->rax_valid = 0;
      g->rax_const_valid = 0;
    } else if (was_rdx) {
      make_rax_free(g);
      fd_plain(fd, TPL_MOV_RAX_RDX);
      g->rdx_valid = 0;
      g->fd->stats.accumulator_reads++;
    } else if (was_r8) {
      make_rax_free(g);
      fd_plain(fd, TPL_MOV_RAX_R8);
      g->r8_valid = 0;
      g->fd->stats.accumulator_reads++;
      g->fd->stats.extra_register_reads++;
    } else if (was_r9) {
      make_rax_free(g);
      fd_plain(fd, TPL_MOV_RAX_R9);
      g->r9_valid = 0;
      g->fd->stats.accumulator_reads++;
      g->fd->stats.extra_register_reads++;
    } else if (was_cs >= 0) {
      make_rax_free(g);
      fd_plain(fd, cs_to_dest((size_t)was_cs, TPL_MOV_RBP_TO_RAX));
      g->cs_valid[was_cs] = 0;
      g->fd->stats.accumulator_reads++;
      g->fd->stats.callee_register_reads++;
    } else if (was_remat) {
      g->remat_valid[slot] = 0u;
      make_rax_free(g);
      emit_imm_rax(g, remat_v);
      g->fd->stats.accumulator_reads++;
      g->fd->stats.rematerialized_reads++;
    } else {
      make_rax_free(g);
      fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(g, slot));
      g->fd->stats.slot_loads++;
    }
    return;
  }
  if (tpl == TPL_MOV_RBP_TO_RDX && was_rdx) {
    g->fd->stats.accumulator_reads++;
    g->rdx_valid = 0; /* value remains in RDX, owned by caller */
    return;
  }
  if (tpl == TPL_MOV_RBP_TO_R8 && was_r8) {
    g->fd->stats.accumulator_reads++;
    g->r8_valid = 0;
    return;
  }
  if (tpl == TPL_MOV_RBP_TO_R9 && was_r9) {
    g->fd->stats.accumulator_reads++;
    g->r9_valid = 0;
    return;
  }
  if (was_vconst) {
    FastTpl imm_tpl = imm_to_dest(tpl);
    if (imm_tpl != TPL_COUNT) {
      fd_imm64(fd, imm_tpl, g->vconst);
    } else {
      fd_disp(fd, tpl, fn_slot_off(g, slot));
      g->fd->stats.slot_loads++;
    }
    g->fd->stats.accumulator_reads++;
    g->vconst_valid = 0;
    return;
  }
  if (was_rax) {
    FastTpl from_rax = rax_to_dest(tpl);
    if (from_rax != TPL_COUNT) {
      fd_plain(fd, from_rax);
    } else {
      fd_disp(fd, tpl, fn_slot_off(g, slot));
      g->fd->stats.slot_loads++;
    }
    g->fd->stats.accumulator_reads++;
    g->rax_valid = 0;
    g->rax_const_valid = 0;
    return;
  }
  if (was_rdx) {
    FastTpl from_rdx = rdx_to_dest(tpl);
    if (from_rdx != TPL_COUNT) {
      fd_plain(fd, from_rdx);
    } else {
      fd_disp(fd, tpl, fn_slot_off(g, slot));
      g->fd->stats.slot_loads++;
    }
    g->fd->stats.accumulator_reads++;
    g->rdx_valid = 0;
    return;
  }
  if (was_r8) {
    FastTpl from_r8 = r8_to_dest(tpl);
    if (from_r8 != TPL_COUNT) {
      fd_plain(fd, from_r8);
    } else {
      fd_disp(fd, tpl, fn_slot_off(g, slot));
      g->fd->stats.slot_loads++;
    }
    g->fd->stats.accumulator_reads++;
    g->fd->stats.extra_register_reads++;
    g->r8_valid = 0;
    return;
  }
  if (was_r9) {
    FastTpl from_r9 = r9_to_dest(tpl);
    if (from_r9 != TPL_COUNT) {
      fd_plain(fd, from_r9);
    } else {
      fd_disp(fd, tpl, fn_slot_off(g, slot));
      g->fd->stats.slot_loads++;
    }
    g->fd->stats.accumulator_reads++;
    g->fd->stats.extra_register_reads++;
    g->r9_valid = 0;
    return;
  }
  if (was_cs >= 0) {
    FastTpl from_cs = cs_to_dest((size_t)was_cs, tpl);
    if (from_cs != TPL_COUNT) {
      fd_plain(fd, from_cs);
    } else {
      fd_disp(fd, tpl, fn_slot_off(g, slot));
      g->fd->stats.slot_loads++;
    }
    g->fd->stats.accumulator_reads++;
    g->fd->stats.callee_register_reads++;
    g->cs_valid[was_cs] = 0;
    return;
  }
  if (was_remat) {
    FastTpl imm_tpl = imm_to_dest(tpl);
    g->remat_valid[slot] = 0u;
    if (imm_tpl != TPL_COUNT) {
      fd_imm64(fd, imm_tpl, remat_v);
    } else {
      fd_disp(fd, tpl, fn_slot_off(g, slot));
      g->fd->stats.slot_loads++;
    }
    g->fd->stats.accumulator_reads++;
    g->fd->stats.rematerialized_reads++;
    return;
  }
  fd_disp(fd, tpl, fn_slot_off(g, slot));
  g->fd->stats.slot_loads++;
}

/* Load the two operands of a binary operation into RAX (lhs) and RCX (rhs),
 * consuming cached/virtual-constant values from RAX/RDX/R8/R9 without frame
 * traffic. */
static void emit_load_binop_operands(EmitCtx *g, size_t lhs_slot,
                                     size_t rhs_slot) {
  Fd *fd = g->fd;
  if (g->rax_valid && g->rax_slot == rhs_slot) {
    fd_plain(fd, TPL_MOV_RCX_RAX);
    g->fd->stats.accumulator_reads++;
    g->rax_valid = 0; /* rhs value now in RCX; RAX is free for lhs */
    g->rax_const_valid = 0;
    force_rax_slot(g, lhs_slot);
    return;
  }
  if (g->rdx_valid && g->rdx_slot == rhs_slot) {
    force_rax_slot(g, lhs_slot);
    fd_plain(fd, TPL_MOV_RCX_RDX);
    g->rdx_valid = 0;
    g->fd->stats.accumulator_reads++;
    return;
  }
  if (g->vconst_valid && g->vconst_slot == rhs_slot) {
    uint64_t val = g->vconst;
    fd_imm64(fd, TPL_MOV_IMM64_RCX, val);
    g->fd->stats.accumulator_reads++;
    g->vconst_valid = 0;
    force_rax_slot(g, lhs_slot);
    return;
  }
  if (g->r8_valid && g->r8_slot == rhs_slot) {
    force_rax_slot(g, lhs_slot);
    fd_plain(fd, TPL_MOV_RCX_R8);
    g->r8_valid = 0;
    g->fd->stats.accumulator_reads++;
    g->fd->stats.extra_register_reads++;
    return;
  }
  if (g->r9_valid && g->r9_slot == rhs_slot) {
    force_rax_slot(g, lhs_slot);
    fd_plain(fd, TPL_MOV_RCX_R9);
    g->r9_valid = 0;
    g->fd->stats.accumulator_reads++;
    g->fd->stats.extra_register_reads++;
    return;
  }
  {
    int ci = cs_find_slot(g, rhs_slot);
    if (ci >= 0) {
      force_rax_slot(g, lhs_slot);
      fd_plain(fd, cs_to_dest((size_t)ci, TPL_MOV_RBP_TO_RCX));
      g->cs_valid[ci] = 0;
      g->fd->stats.accumulator_reads++;
      g->fd->stats.callee_register_reads++;
      return;
    }
  }
  {
    uint64_t rv = 0;
    if (remat_lookup(g, rhs_slot, &rv)) {
      g->remat_valid[rhs_slot] = 0u;
      fd_imm64(fd, TPL_MOV_IMM64_RCX, rv);
      g->fd->stats.accumulator_reads++;
      g->fd->stats.rematerialized_reads++;
      force_rax_slot(g, lhs_slot);
      return;
    }
  }
  fd_disp(fd, TPL_MOV_RBP_TO_RCX, fn_slot_off(g, rhs_slot));
  g->fd->stats.slot_loads++;
  force_rax_slot(g, lhs_slot);
}

static void sanitize_ident(const char *s, char *out, size_t cap) {
  if (cap == 0) {
    return;
  }
  size_t n = 0;
  if (s != NULL) {
    for (size_t i = 0; s[i] != '\0' && n + 1u < cap; i++) {
      unsigned char c = (unsigned char)s[i];
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_') {
        out[n++] = (char)c;
      } else {
        out[n++] = '_';
      }
    }
  }
  if (n == 0 && cap > 1u) {
    out[n++] = 'f';
  }
  out[n] = '\0';
}

static void fn_symbol_name(const LangIrModule *mod, size_t fi, char *buf,
                           size_t cap) {
  const LangIrFunction *fn = &mod->funcs[fi];
  if (fn->is_extern) {
    (void)snprintf(buf, cap, "%s", fn->name != NULL ? fn->name : "extern");
    return;
  }
  if (fn->name != NULL && strcmp(fn->name, "main") == 0) {
    (void)snprintf(buf, cap, "main");
    return;
  }
  char san[65];
  sanitize_ident(fn->name, san, sizeof(san));
  (void)snprintf(buf, cap, "lang_fn_%zu_%s", fi, san);
}

static uint32_t enum_variant_prefix(const LangIrModule *mod, uint32_t etype,
                                    uint32_t variant) {
  uint32_t prefix = 0;
  const LangIrType *t = &mod->types[etype];
  for (uint32_t v = 0; v < variant && v < t->n_variants; v++) {
    prefix += t->variants[v].n_payload;
  }
  return prefix;
}

static uint32_t enum_total_payloads(const LangIrModule *mod,
                                    uint32_t etype) {
  uint32_t total = 0;
  const LangIrType *t = &mod->types[etype];
  for (uint32_t v = 0; v < t->n_variants; v++) {
    total += t->variants[v].n_payload;
  }
  return total;
}

static void fd_enum_mask_rax(Fd *fd, unsigned bits) {
  if (bits >= 64u) {
    return;
  }
  if (bits == 1u) {
    fd_imm32(fd, TPL_AND_RAX_IMM32, 1u);
  } else if (bits == 8u) {
    fd_imm32(fd, TPL_AND_RAX_IMM32, 0xffu);
  } else if (bits == 16u) {
    fd_imm32(fd, TPL_AND_RAX_IMM32, 0xffffu);
  } else if (bits == 32u) {
    fd_plain(fd, TPL_MOV_EAX_EAX);
  }
}

static void fd_enum_mask_rcx(Fd *fd, unsigned bits) {
  if (bits >= 64u) {
    return;
  }
  if (bits == 1u) {
    fd_imm32(fd, TPL_AND_RCX_IMM32, 1u);
  } else if (bits == 8u) {
    fd_imm32(fd, TPL_AND_RCX_IMM32, 0xffu);
  } else if (bits == 16u) {
    fd_imm32(fd, TPL_AND_RCX_IMM32, 0xffffu);
  } else if (bits == 32u) {
    fd_plain(fd, TPL_MOV_ECX_ECX);
  }
}

static void fd_enum_decode_payload(Fd *fd, const LangIrModule *mod,
                                   uint32_t etype, uint32_t variant,
                                   uint32_t payload) {
  unsigned bits =
      lang_ir_enum_payload_width(mod, etype, variant, payload);
  if (bits == 0u) {
    bits = 32u;
  }
  if (lang_ir_enum_payload_signed(mod, etype, variant, payload)) {
    if (bits < 64u) {
      fd_imm8(fd, TPL_SHL_RAX_IMM8, (uint8_t)(64u - bits));
      fd_imm8(fd, TPL_SAR_RAX_IMM8, (uint8_t)(64u - bits));
    }
  } else {
    fd_enum_mask_rax(fd, bits);
  }
}

static void fd_enum_niche_tag(Fd *fd, const LangIrModule *mod,
                              uint32_t etype) {
  int nullary = lang_ir_enum_niche_nullary(mod, etype);
  int payload = lang_ir_enum_niche_payload(mod, etype);
  size_t lbl_nz = fd_label_new(fd);
  size_t lbl_done = fd_label_new(fd);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JNE_REL32, lbl_nz);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, nullary >= 0 ? (uint64_t)nullary : 0u);
  fd_emit_label(fd, TPL_JMP_REL32, lbl_done);
  fd_label_def(fd, lbl_nz);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, payload >= 0 ? (uint64_t)payload : 0u);
  fd_label_def(fd, lbl_done);
}

static void emit_bounds_check_imm(EmitCtx *g, uint64_t len) {
  evict_rdx(g);
  fd_imm64(g->fd, TPL_MOV_IMM64_RDX, len);
  fd_plain(g->fd, TPL_CMP_RAX_RDX);
  fd_emit_label(g->fd, TPL_JAE_REL32, g->fd->lbl_trap_r0001);
}

static int fd_cast_target_unsigned(uint32_t target_kind, uint32_t dst_type) {
  switch (target_kind) {
    case (uint32_t)LANG_TYPE_U8:
    case (uint32_t)LANG_TYPE_U16:
    case (uint32_t)LANG_TYPE_U32:
    case (uint32_t)LANG_TYPE_U64:
    case (uint32_t)LANG_TYPE_USIZE:
      return 1;
    case (uint32_t)LANG_TYPE_I8:
    case (uint32_t)LANG_TYPE_I16:
    case (uint32_t)LANG_TYPE_I32:
    case (uint32_t)LANG_TYPE_I64:
    case (uint32_t)LANG_TYPE_ISIZE:
      return 0;
    default:
      return dst_type == LIR_T_U32 || dst_type == LIR_T_U64;
  }
}

/* Convert f64 bits in RAX via xmm0 to an integer in RAX with the same Lang
 * VM trap/range semantics as the direct x86-64 backend. */
static void fd_emit_f64_cast_to_int(EmitCtx *g, int target_unsigned) {
  Fd *fd = g->fd;
  fd_plain(fd, TPL_MOVQ_XMM0_RAX);
  /* NaN -> trap via UCOMISD parity. */
  fd_plain(fd, TPL_UCOMISD_XMM0_XMM0);
  fd_emit_label(fd, TPL_JP_REL32, fd->lbl_trap_cast);
  /* d < -2^63 -> trap */
  fd_imm64(fd, TPL_MOV_IMM64_RCX, UINT64_C(0xC3E0000000000000));
  fd_plain(fd, TPL_MOVQ_XMM1_RCX);
  fd_plain(fd, TPL_UCOMISD_XMM0_XMM1);
  fd_emit_label(fd, TPL_JB_REL32, fd->lbl_trap_cast);
  /* d >= 2^64 -> trap */
  fd_imm64(fd, TPL_MOV_IMM64_RCX, UINT64_C(0x43F0000000000000));
  fd_plain(fd, TPL_MOVQ_XMM1_RCX);
  fd_plain(fd, TPL_UCOMISD_XMM0_XMM1);
  fd_emit_label(fd, TPL_JAE_REL32, fd->lbl_trap_cast);
  if (!target_unsigned) {
    fd_plain(fd, TPL_CVTTSD2SI_RAX_XMM0);
    return;
  }
  size_t lbl_nonneg = fd_label_new(fd);
  size_t lbl_big = fd_label_new(fd);
  size_t lbl_done = fd_label_new(fd);
  if (fd->failed) {
    return;
  }
  fd_imm64(fd, TPL_MOV_IMM64_RCX, 0u);
  fd_plain(fd, TPL_MOVQ_XMM1_RCX);
  fd_plain(fd, TPL_UCOMISD_XMM0_XMM1);
  fd_emit_label(fd, TPL_JAE_REL32, lbl_nonneg);
  fd_plain(fd, TPL_XOR_EAX_EAX);
  fd_emit_label(fd, TPL_JMP_REL32, lbl_done);
  fd_label_def(fd, lbl_nonneg);
  fd_imm64(fd, TPL_MOV_IMM64_RCX, UINT64_C(0x43E0000000000000));
  fd_plain(fd, TPL_MOVQ_XMM1_RCX);
  fd_plain(fd, TPL_UCOMISD_XMM0_XMM1);
  fd_emit_label(fd, TPL_JAE_REL32, lbl_big);
  fd_plain(fd, TPL_CVTTSD2SI_RAX_XMM0);
  fd_emit_label(fd, TPL_JMP_REL32, lbl_done);
  fd_label_def(fd, lbl_big);
  fd_plain(fd, TPL_SUBSD_XMM0_XMM1);
  fd_plain(fd, TPL_CVTTSD2SI_RAX_XMM0);
  fd_imm64(fd, TPL_MOV_IMM64_RCX, UINT64_C(0x8000000000000000));
  fd_plain(fd, TPL_ADD_RAX_RCX);
  fd_label_def(fd, lbl_done);
}

static void fd_emit_int_cast_range_check(EmitCtx *g,
                                         LangTypeKind src_kind,
                                         LangTypeKind dst_kind) {
  Fd *fd = g->fd;
  int src_signed = lang_type_kind_is_signed_integer(src_kind);
  int dst_signed = 0;
  int64_t min_s = 0;
  uint64_t max_u = 0;
  lang_type_kind_int_bounds(dst_kind, &min_s, &max_u, &dst_signed);
  if (src_signed) {
    if (!dst_signed) {
      fd_plain(fd, TPL_TEST_RAX_RAX);
      fd_emit_label(fd, TPL_JS_REL32, fd->lbl_trap_cast);
      if (max_u != UINT64_MAX && max_u <= (uint64_t)INT64_MAX) {
        fd_imm64(fd, TPL_MOV_IMM64_RDX, max_u);
        fd_plain(fd, TPL_CMP_RAX_RDX);
        fd_emit_label(fd, TPL_JG_REL32, fd->lbl_trap_cast);
      }
    } else {
      fd_imm64(fd, TPL_MOV_IMM64_RDX, (uint64_t)min_s);
      fd_plain(fd, TPL_CMP_RAX_RDX);
      fd_emit_label(fd, TPL_JL_REL32, fd->lbl_trap_cast);
      if (max_u != (uint64_t)INT64_MAX) {
        fd_imm64(fd, TPL_MOV_IMM64_RDX, max_u);
        fd_plain(fd, TPL_CMP_RAX_RDX);
        fd_emit_label(fd, TPL_JG_REL32, fd->lbl_trap_cast);
      }
    }
  } else if (max_u != UINT64_MAX) {
    fd_imm64(fd, TPL_MOV_IMM64_RDX, max_u);
    fd_plain(fd, TPL_CMP_RAX_RDX);
    fd_emit_label(fd, TPL_JA_REL32, fd->lbl_trap_cast);
  }
}

static void emit_cast_value(EmitCtx *g, const LangIrInstr *in,
                            uint32_t src_type) {
  Fd *fd = g->fd;
  uint32_t dst_type = in->type;
  uint32_t target_kind = in->a;
  int unchecked = (in->b & LANG_IR_CAST_UNCHECKED) != 0u;
  LangTypeKind src_kind = lang_ir_cast_kind(g->mod, src_type, in->b);
  LangTypeKind dst_kind = lang_ir_cast_kind(g->mod, dst_type, target_kind);
  if (lang_type_kind_is_integer(src_kind) &&
      lang_type_kind_is_integer(dst_kind) && !unchecked &&
      !lang_integer_cast_lossless(src_kind, dst_kind)) {
    fd_emit_int_cast_range_check(g, src_kind, dst_kind);
  }
  int src_is_f64 = src_type == LIR_T_F64;
  int dst_is_f64 = dst_type == LIR_T_F64;
  int narrow = target_kind == (uint32_t)LANG_TYPE_U8 ||
               target_kind == (uint32_t)LANG_TYPE_U16 ||
               target_kind == (uint32_t)LANG_TYPE_I8 ||
               target_kind == (uint32_t)LANG_TYPE_I16;
  int target_unsigned = fd_cast_target_unsigned(target_kind, dst_type);
  int f32_round = dst_is_f64 && target_kind == (uint32_t)LANG_TYPE_F32;

  if (narrow) {
    if (src_is_f64) {
      fd_emit_f64_cast_to_int(g, target_unsigned);
    }
    if (target_kind == (uint32_t)LANG_TYPE_U8) {
      fd_imm32(fd, TPL_AND_RAX_IMM32, 0xffu);
    } else if (target_kind == (uint32_t)LANG_TYPE_U16) {
      fd_imm32(fd, TPL_AND_RAX_IMM32, 0xffffu);
    } else if (target_kind == (uint32_t)LANG_TYPE_I8) {
      fd_imm8(fd, TPL_SHL_RAX_IMM8, 56u);
      fd_imm8(fd, TPL_SAR_RAX_IMM8, 56u);
    } else {
      fd_imm8(fd, TPL_SHL_RAX_IMM8, 48u);
      fd_imm8(fd, TPL_SAR_RAX_IMM8, 48u);
    }
    return;
  }
  if (src_type == dst_type && !f32_round) {
    return;
  }
  if (dst_is_f64) {
    if (src_is_f64) {
      if (f32_round) {
        fd_plain(fd, TPL_MOVQ_XMM0_RAX);
        fd_plain(fd, TPL_CVTSD2SS_XMM0_XMM0);
        fd_plain(fd, TPL_CVTSS2SD_XMM0_XMM0);
        fd_plain(fd, TPL_MOVQ_RAX_XMM0);
      }
      return;
    }
    if (src_type == LIR_T_U64) {
      size_t lbl_pos = fd_label_new(fd);
      size_t lbl_done = fd_label_new(fd);
      fd_plain(fd, TPL_TEST_RAX_RAX);
      fd_emit_label(fd, TPL_JNS_REL32, lbl_pos);
      fd_plain(fd, TPL_MOV_RCX_RAX);
      fd_imm32(fd, TPL_AND_RCX_IMM32, 1u);
      fd_imm8(fd, TPL_SHR_RAX_IMM8, 1u);
      fd_plain(fd, TPL_OR_RAX_RCX);
      fd_plain(fd, TPL_CVTSI2SD_XMM0_RAX);
      fd_plain(fd, TPL_ADDSD_XMM0_XMM0);
      fd_emit_label(fd, TPL_JMP_REL32, lbl_done);
      fd_label_def(fd, lbl_pos);
      fd_plain(fd, TPL_CVTSI2SD_XMM0_RAX);
      fd_label_def(fd, lbl_done);
    } else if (src_type == LIR_T_I32) {
      fd_plain(fd, TPL_CVTSI2SD_XMM0_EAX);
    } else {
      fd_plain(fd, TPL_CVTSI2SD_XMM0_RAX);
    }
    if (f32_round) {
      fd_plain(fd, TPL_CVTSD2SS_XMM0_XMM0);
      fd_plain(fd, TPL_CVTSS2SD_XMM0_XMM0);
    }
    fd_plain(fd, TPL_MOVQ_RAX_XMM0);
    return;
  }
  if (src_is_f64) {
    if (dst_type == LIR_T_BOOL) {
      fd_plain(fd, TPL_MOVQ_XMM0_RAX);
      fd_imm64(fd, TPL_MOV_IMM64_RCX, 0);
      fd_plain(fd, TPL_MOVQ_XMM1_RCX);
      fd_plain(fd, TPL_UCOMISD_XMM0_XMM1);
      fd_plain(fd, TPL_SETNE_AL);
      fd_plain(fd, TPL_MOVZX_EAX_AL);
      return;
    }
    fd_emit_f64_cast_to_int(g, target_unsigned);
    if (dst_type == LIR_T_I32) {
      fd_plain(fd, TPL_MOVSXD_RAX_EAX);
    } else if (dst_type == LIR_T_U32) {
      fd_plain(fd, TPL_MOV_EAX_EAX);
    }
    return;
  }
  if (dst_type == LIR_T_BOOL) {
    fd_plain(fd, TPL_TEST_RAX_RAX);
    fd_plain(fd, TPL_SETNE_AL);
    fd_plain(fd, TPL_MOVZX_EAX_AL);
  } else if (dst_type == LIR_T_I32) {
    fd_plain(fd, TPL_MOVSXD_RAX_EAX);
  } else if (dst_type == LIR_T_U32) {
    fd_plain(fd, TPL_MOV_EAX_EAX);
  }
}

static FastTpl signed_cc_set(int which, int is_signed) {
  switch (which) {
    case 0:
      return is_signed ? TPL_SETL_AL : TPL_SETB_AL;
    case 1:
      return is_signed ? TPL_SETLE_AL : TPL_SETBE_AL;
    case 2:
      return is_signed ? TPL_SETG_AL : TPL_SETA_AL;
    default:
      return is_signed ? TPL_SETGE_AL : TPL_SETAE_AL;
  }
}

static void emit_int_binop(EmitCtx *g, const LangIrInstr *in) {
  Fd *fd = g->fd;
  uint32_t type = in->type;
  int is64 = type == LIR_T_I64 || type == LIR_T_U64;
  int is_signed = lang_ir_type_is_signed(g->mod, type);
  switch (in->op) {
    case LIR_ADD:
    case LIR_SUB:
      fd_plain(fd, in->op == LIR_ADD
                       ? (is64 ? TPL_ADD_RAX_RCX : TPL_ADD_EAX_ECX)
                       : (is64 ? TPL_SUB_RAX_RCX : TPL_SUB_EAX_ECX));
      if (is_signed && !fd_proof_elide(g, in,
                                       LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
        fd_emit_label(fd, TPL_JO_REL32, fd->lbl_trap_r0002);
      }
      if (!is64 && is_signed) {
        fd_plain(fd, TPL_MOVSXD_RAX_EAX);
      }
      break;
    case LIR_MUL:
      fd_plain(fd, is64 ? TPL_IMUL_RAX_RCX : TPL_IMUL_EAX_ECX);
      if (is_signed && !fd_proof_elide(g, in,
                                       LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
        fd_emit_label(fd, TPL_JO_REL32, fd->lbl_trap_r0002);
      }
      if (!is64 && is_signed) {
        fd_plain(fd, TPL_MOVSXD_RAX_EAX);
      }
      break;
    case LIR_DIV:
    case LIR_MOD:
      if (!fd_proof_elide(g, in, LANG_IR_PROOF_DIV_NONZERO)) {
        fd_plain(fd, TPL_TEST_RCX_RCX);
        fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_r0003);
      }
      if (is_signed) {
        if (!fd_proof_elide(g, in, LANG_IR_PROOF_DIV_NO_OVERFLOW)) {
          size_t lbl_ok = fd_label_new(fd);
          uint64_t minv = is64 ? (uint64_t)INT64_MIN
                               : (uint64_t)(int64_t)INT32_MIN;
          fd_imm64(fd, TPL_MOV_IMM64_RDX, minv);
          fd_plain(fd, TPL_CMP_RAX_RDX);
          fd_emit_label(fd, TPL_JNE_REL32, lbl_ok);
          fd_imm32(fd, TPL_CMP_RCX_IMM32, (uint32_t)(int32_t)-1);
          fd_emit_label(fd, TPL_JNE_REL32, lbl_ok);
          fd_emit_label(fd, TPL_JMP_REL32, fd->lbl_trap_r0002);
          fd_label_def(fd, lbl_ok);
        }
        fd_plain(fd, is64 ? TPL_CQO : TPL_CDQ);
        fd_plain(fd, is64 ? TPL_IDIV_RCX : TPL_IDIV_ECX);
      } else {
        fd_plain(fd, TPL_XOR_EDX_EDX);
        fd_plain(fd, is64 ? TPL_DIV_RCX : TPL_DIV_ECX);
      }
      if (in->op == LIR_MOD) {
        fd_plain(fd, is64 ? TPL_MOV_RAX_RDX : TPL_MOV_EAX_EDX);
      }
      if (!is64 && is_signed) {
        fd_plain(fd, TPL_MOVSXD_RAX_EAX);
      }
      break;
    case LIR_BITAND:
    case LIR_BITOR:
    case LIR_BITXOR: {
      FastTpl t;
      if (is64) {
        t = in->op == LIR_BITAND
                ? TPL_AND_RAX_RCX
                : (in->op == LIR_BITOR ? TPL_OR_RAX_RCX : TPL_XOR_RAX_RCX);
      } else {
        t = in->op == LIR_BITAND
                ? TPL_AND_EAX_ECX
                : (in->op == LIR_BITOR ? TPL_OR_EAX_ECX : TPL_XOR_EAX_ECX);
      }
      fd_plain(fd, t);
      if (!is64 && is_signed) {
        fd_plain(fd, TPL_MOVSXD_RAX_EAX);
      }
      break;
    }
    case LIR_SHL:
      fd_plain(fd, is64 ? TPL_SHL_RAX_CL : TPL_SHL_EAX_CL);
      if (!is64 && is_signed) {
        fd_plain(fd, TPL_MOVSXD_RAX_EAX);
      }
      break;
    case LIR_SHR:
      if (is64) {
        fd_plain(fd, is_signed ? TPL_SAR_RAX_CL : TPL_SHR_RAX_CL);
      } else {
        fd_plain(fd, is_signed ? TPL_SAR_EAX_CL : TPL_SHR_EAX_CL);
      }
      if (!is64 && is_signed) {
        fd_plain(fd, TPL_MOVSXD_RAX_EAX);
      }
      break;
    default:
      fd_fail(fd, "unsupported integer binary operation");
      break;
  }
}

/* Emit an integer binary operation with a known constant RHS using an
 * immediate-operand template instead of materialising the constant in RCX.
 * Caller has already loaded the LHS into RAX and consumed the cached RHS.
 * Returns 0 when no immediate form applies (caller must use the generic
 * reg/reg path before loading operands). */
static int emit_int_binop_imm(EmitCtx *g, const LangIrInstr *in, uint64_t v) {
  Fd *fd = g->fd;
  uint32_t type = in->type;
  int is64 = type == LIR_T_I64 || type == LIR_T_U64;
  int is_signed = lang_ir_type_is_signed(g->mod, type);
  FastTpl t = TPL_COUNT;
  int check_ovf = 0;
  switch (in->op) {
    case LIR_ADD:
      t = is64 ? TPL_ADD_RAX_IMM32 : TPL_ADD_EAX_IMM32;
      check_ovf = is_signed;
      break;
    case LIR_SUB:
      t = is64 ? TPL_SUB_RAX_IMM32 : TPL_SUB_EAX_IMM32;
      check_ovf = is_signed;
      break;
    case LIR_MUL:
      t = is64 ? TPL_IMUL_RAX_IMM32 : TPL_IMUL_EAX_IMM32;
      check_ovf = is_signed;
      break;
    case LIR_BITAND:
      t = is64 ? TPL_AND_RAX_IMM32 : TPL_AND_EAX_IMM32;
      break;
    case LIR_BITOR:
      t = is64 ? TPL_OR_RAX_IMM32 : TPL_OR_EAX_IMM32;
      break;
    case LIR_BITXOR:
      t = is64 ? TPL_XOR_RAX_IMM32 : TPL_XOR_EAX_IMM32;
      break;
    case LIR_SHL: {
      uint8_t cnt = (uint8_t)(v & (is64 ? 63u : 31u));
      fd_imm8(fd, TPL_SHL_RAX_IMM8, cnt);
      if (!is64) {
        fd_plain(fd, is_signed ? TPL_MOVSXD_RAX_EAX : TPL_MOV_EAX_EAX);
      }
      fd->stats.peephole_immediates++;
      return 1;
    }
    case LIR_SHR: {
      uint8_t cnt = (uint8_t)(v & (is64 ? 63u : 31u));
      fd_imm8(fd, is_signed ? TPL_SAR_RAX_IMM8 : TPL_SHR_RAX_IMM8, cnt);
      if (!is64 && is_signed) {
        fd_plain(fd, TPL_MOVSXD_RAX_EAX);
      }
      fd->stats.peephole_immediates++;
      return 1;
    }
    default:
      return 0;
  }
  fd_imm32(fd, t, (uint32_t)(v & 0xffffffffu));
  if (check_ovf &&
      !fd_proof_elide(g, in, LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
    fd_emit_label(fd, TPL_JO_REL32, fd->lbl_trap_r0002);
  }
  if (!is64 && is_signed) {
    fd_plain(fd, TPL_MOVSXD_RAX_EAX);
  }
  fd->stats.peephole_immediates++;
  return 1;
}

/* Emit an integer binary operation whose operands are already in RAX (lhs)
 * and RDX (rhs) using dedicated pre-encoded templates.  Returns 0 when the
 * operation has no RAX,RDX form (caller falls back to the RCX path). */
static int emit_int_binop_rax_rdx(EmitCtx *g, const LangIrInstr *in) {
  Fd *fd = g->fd;
  uint32_t type = in->type;
  int is64 = type == LIR_T_I64 || type == LIR_T_U64;
  int is_signed = lang_ir_type_is_signed(g->mod, type);
  FastTpl t = TPL_COUNT;
  switch (in->op) {
    case LIR_ADD:
      t = is64 ? TPL_ADD_RAX_RDX : TPL_ADD_EAX_EDX;
      break;
    case LIR_SUB:
      t = is64 ? TPL_SUB_RAX_RDX : TPL_SUB_EAX_EDX;
      break;
    case LIR_MUL:
      t = is64 ? TPL_IMUL_RAX_RDX : TPL_IMUL_EAX_EDX;
      break;
    case LIR_BITAND:
      t = is64 ? TPL_AND_RAX_RDX : TPL_AND_EAX_EDX;
      break;
    case LIR_BITOR:
      t = is64 ? TPL_OR_RAX_RDX : TPL_OR_EAX_EDX;
      break;
    case LIR_BITXOR:
      t = is64 ? TPL_XOR_RAX_RDX : TPL_XOR_EAX_EDX;
      break;
    default:
      return 0;
  }
  fd_plain(fd, t);
  if ((in->op == LIR_ADD || in->op == LIR_SUB || in->op == LIR_MUL) &&
      is_signed &&
      !fd_proof_elide(g, in, LANG_IR_PROOF_NO_SIGNED_OVERFLOW)) {
    fd_emit_label(fd, TPL_JO_REL32, fd->lbl_trap_r0002);
  }
  if (!is64 && is_signed) {
    fd_plain(fd, TPL_MOVSXD_RAX_EAX);
  }
  return 1;
}

/* Load integer binary operands and emit the operation, preferring an
 * immediate-operand template when the cached/virtual RHS is a known
 * constant. */
static void emit_int_binop_operands(EmitCtx *g, const LangIrInstr *in,
                                    size_t lhs_slot, size_t rhs_slot) {
  Fd *fd = g->fd;
  if (in->a == 1u && (in->op == LIR_ADD || in->op == LIR_SUB)) {
    emit_load_binop_operands(g, lhs_slot, rhs_slot);
    fd_plain(fd, TPL_ADD_RCX_RCX);
    fd_plain(fd, TPL_ADD_RCX_RCX);
    fd_plain(fd, TPL_ADD_RCX_RCX);
    fd_plain(fd, in->op == LIR_ADD ? TPL_ADD_RAX_RCX : TPL_SUB_RAX_RCX);
    return;
  }
  if (fd->shared_runtime) {
    int is64 = in->type == LIR_T_I64 || in->type == LIR_T_U64;
    int is_signed = lang_ir_type_is_signed(g->mod, in->type);
    const char *sym = NULL;
    if (is_signed && in->op == LIR_ADD) {
      sym = is64 ? "lang_rt_add_i64" : "lang_rt_add_i32";
    } else if (is_signed && in->op == LIR_SUB) {
      sym = is64 ? "lang_rt_sub_i64" : "lang_rt_sub_i32";
    } else if (is_signed && in->op == LIR_MUL) {
      sym = is64 ? "lang_rt_mul_i64" : "lang_rt_mul_i32";
    } else if (in->op == LIR_DIV) {
      sym = is_signed ? (is64 ? "lang_rt_div_i64" : "lang_rt_div_i32")
                      : (is64 ? "lang_rt_div_u64" : "lang_rt_div_u32");
    } else if (in->op == LIR_MOD) {
      sym = is_signed ? (is64 ? "lang_rt_mod_i64" : "lang_rt_mod_i32")
                      : (is64 ? "lang_rt_mod_u64" : "lang_rt_mod_u32");
    }
    if (sym != NULL) {
      emit_load_slot(g, lhs_slot, TPL_MOV_RBP_TO_RDI);
      emit_load_slot(g, rhs_slot, TPL_MOV_RBP_TO_RSI);
      cache_prepare_call(g, lhs_slot);
      fd_emit_call(fd, sym);
      return;
    }
  }
  if (g->vconst_valid && g->vconst_slot == rhs_slot) {
    uint64_t v = g->vconst;
    int is64 = in->type == LIR_T_I64 || in->type == LIR_T_U64;
    int can_imm = 0;
    switch (in->op) {
      case LIR_ADD:
      case LIR_SUB:
      case LIR_MUL:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
        can_imm = !is64 || fd_const_fits_simm32(v);
        break;
      case LIR_SHL:
      case LIR_SHR:
        can_imm = 1;
        break;
      default:
        break;
    }
    if (can_imm) {
      g->vconst_valid = 0; /* rhs consumed */
      g->fd->stats.accumulator_reads++;
      force_rax_slot(g, lhs_slot);
      if (emit_int_binop_imm(g, in, v)) {
        return;
      }
      fd_fail(fd, "internal immediate peephole mismatch");
      return;
    }
    if (in->op == LIR_DIV || in->op == LIR_MOD) {
      int is64d = in->type == LIR_T_I64 || in->type == LIR_T_U64;
      int is_signed = lang_ir_type_is_signed(g->mod, in->type);
      uint64_t low = is64d ? v : (v & 0xffffffffu);
      int is_zero = low == 0u;
      int is_neg1 = is_signed &&
                    (is64d ? (int64_t)v == -1
                           : (uint32_t)v == 0xffffffffu);
      if (!is_zero) {
        g->vconst_valid = 0; /* rhs consumed */
        g->fd->stats.accumulator_reads++;
        force_rax_slot(g, lhs_slot);
        evict_rdx(g);
        fd_imm64(fd, TPL_MOV_IMM64_RCX, v);
        if (is_signed) {
          if (is_neg1 &&
              !fd_proof_elide(g, in, LANG_IR_PROOF_DIV_NO_OVERFLOW)) {
            size_t lbl_ok = fd_label_new(fd);
            uint64_t minv = is64d ? (uint64_t)INT64_MIN
                                  : (uint64_t)(int64_t)INT32_MIN;
            fd_imm64(fd, TPL_MOV_IMM64_RDX, minv);
            fd_plain(fd, TPL_CMP_RAX_RDX);
            fd_emit_label(fd, TPL_JNE_REL32, lbl_ok);
            fd_emit_label(fd, TPL_JMP_REL32, fd->lbl_trap_r0002);
            fd_label_def(fd, lbl_ok);
          }
          fd_plain(fd, is64d ? TPL_CQO : TPL_CDQ);
          fd_plain(fd, is64d ? TPL_IDIV_RCX : TPL_IDIV_ECX);
        } else {
          fd_plain(fd, TPL_XOR_EDX_EDX);
          fd_plain(fd, is64d ? TPL_DIV_RCX : TPL_DIV_ECX);
        }
        if (in->op == LIR_MOD) {
          fd_plain(fd, is64d ? TPL_MOV_RAX_RDX : TPL_MOV_EAX_EDX);
        }
        if (!is64d && is_signed) {
          fd_plain(fd, TPL_MOVSXD_RAX_EAX);
        }
        fd->stats.peephole_immediates++;
        return;
      }
    }
  }
  if (g->rdx_valid && g->rdx_slot == rhs_slot) {
    force_rax_slot(g, lhs_slot);
    if (emit_int_binop_rax_rdx(g, in)) {
      g->rdx_valid = 0;
      return;
    }
    /* Fall back to the RCX path using the values now in RAX/RDX. */
    fd_plain(fd, TPL_MOV_RCX_RDX);
    g->rdx_valid = 0;
    emit_int_binop(g, in);
    return;
  }
  emit_load_binop_operands(g, lhs_slot, rhs_slot);
  if (in->op == LIR_DIV || in->op == LIR_MOD) {
    evict_rdx(g);
  }
  emit_int_binop(g, in);
}

static void emit_f64_binop(EmitCtx *g, LangIrOp op) {
  Fd *fd = g->fd;
  fd_plain(fd, TPL_MOVQ_XMM0_RAX);
  fd_plain(fd, TPL_MOVQ_XMM1_RCX);
  FastTpl t = TPL_ADDSD_XMM0_XMM1;
  if (op == LIR_SUB) {
    t = TPL_SUBSD_XMM0_XMM1;
  } else if (op == LIR_MUL) {
    t = TPL_MULSD_XMM0_XMM1;
  } else if (op == LIR_DIV) {
    t = TPL_DIVSD_XMM0_XMM1;
  }
  fd_plain(fd, t);
  fd_plain(fd, TPL_MOVQ_RAX_XMM0);
}

/* Emit the SETcc/MOVZX tail of an integer comparison whose flags were just
 * produced by CMP. */
static void emit_int_compare_setcc(EmitCtx *g, const LangIrInstr *in) {
  Fd *fd = g->fd;
  int is_signed = lang_ir_type_is_signed(g->mod, in->type);
  FastTpl set = TPL_SETE_AL;
  switch (in->op) {
    case LIR_EQ:
      set = TPL_SETE_AL;
      break;
    case LIR_NE:
      set = TPL_SETNE_AL;
      break;
    case LIR_LT:
      set = signed_cc_set(0, is_signed);
      break;
    case LIR_LE:
      set = signed_cc_set(1, is_signed);
      break;
    case LIR_GT:
      set = signed_cc_set(2, is_signed);
      break;
    default:
      set = signed_cc_set(3, is_signed);
      break;
  }
  fd_plain(fd, set);
  fd_plain(fd, TPL_MOVZX_EAX_AL);
}

/* Coverage of comparison branch conditions: 0=E,1=NE,2=L,3=LE,4=G,5=GE,
 * 6=B,7=BE,8=A,9=AE. */
enum { FD_CC_E = 0, FD_CC_NE, FD_CC_L, FD_CC_LE, FD_CC_G, FD_CC_GE,
       FD_CC_B, FD_CC_BE, FD_CC_A, FD_CC_AE };

static int fd_compare_cc(const LangIrModule *mod, const LangIrInstr *cmp,
                         int invert) {
  int is_signed = lang_ir_type_is_signed(mod, cmp->type);
  int cc;
  switch (cmp->op) {
    case LIR_EQ:
      cc = FD_CC_E;
      break;
    case LIR_NE:
      cc = FD_CC_NE;
      break;
    case LIR_LT:
      cc = is_signed ? FD_CC_L : FD_CC_B;
      break;
    case LIR_LE:
      cc = is_signed ? FD_CC_LE : FD_CC_BE;
      break;
    case LIR_GT:
      cc = is_signed ? FD_CC_G : FD_CC_A;
      break;
    default:
      cc = is_signed ? FD_CC_GE : FD_CC_AE;
      break;
  }
  if (!invert) {
    return cc;
  }
  switch (cc) {
    case FD_CC_E:
      return FD_CC_NE;
    case FD_CC_NE:
      return FD_CC_E;
    case FD_CC_L:
      return FD_CC_GE;
    case FD_CC_GE:
      return FD_CC_L;
    case FD_CC_LE:
      return FD_CC_G;
    case FD_CC_G:
      return FD_CC_LE;
    case FD_CC_B:
      return FD_CC_AE;
    case FD_CC_AE:
      return FD_CC_B;
    case FD_CC_BE:
      return FD_CC_A;
    default:
      return FD_CC_BE;
  }
}

static FastTpl fused_cmp_imm_tpl(int is64, int cc) {
  static const FastTpl eax_tbl[10] = {
      TPL_CMP_EAX_IMM32_JE_REL32, TPL_CMP_EAX_IMM32_JNE_REL32,
      TPL_CMP_EAX_IMM32_JL_REL32, TPL_CMP_EAX_IMM32_JLE_REL32,
      TPL_CMP_EAX_IMM32_JG_REL32, TPL_CMP_EAX_IMM32_JGE_REL32,
      TPL_CMP_EAX_IMM32_JB_REL32, TPL_CMP_EAX_IMM32_JBE_REL32,
      TPL_CMP_EAX_IMM32_JA_REL32, TPL_CMP_EAX_IMM32_JAE_REL32};
  static const FastTpl rax_tbl[10] = {
      TPL_CMP_RAX_IMM32_JE_REL32, TPL_CMP_RAX_IMM32_JNE_REL32,
      TPL_CMP_RAX_IMM32_JL_REL32, TPL_CMP_RAX_IMM32_JLE_REL32,
      TPL_CMP_RAX_IMM32_JG_REL32, TPL_CMP_RAX_IMM32_JGE_REL32,
      TPL_CMP_RAX_IMM32_JB_REL32, TPL_CMP_RAX_IMM32_JBE_REL32,
      TPL_CMP_RAX_IMM32_JA_REL32, TPL_CMP_RAX_IMM32_JAE_REL32};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? rax_tbl[cc] : eax_tbl[cc];
}

static FastTpl fused_cmp_reg_tpl(int is64, int cc) {
  static const FastTpl eax_tbl[10] = {
      TPL_CMP_EAX_ECX_JE_REL32, TPL_CMP_EAX_ECX_JNE_REL32,
      TPL_CMP_EAX_ECX_JL_REL32, TPL_CMP_EAX_ECX_JLE_REL32,
      TPL_CMP_EAX_ECX_JG_REL32, TPL_CMP_EAX_ECX_JGE_REL32,
      TPL_CMP_EAX_ECX_JB_REL32, TPL_CMP_EAX_ECX_JBE_REL32,
      TPL_CMP_EAX_ECX_JA_REL32, TPL_CMP_EAX_ECX_JAE_REL32};
  static const FastTpl rax_tbl[10] = {
      TPL_CMP_RAX_RCX_JE_REL32, TPL_CMP_RAX_RCX_JNE_REL32,
      TPL_CMP_RAX_RCX_JL_REL32, TPL_CMP_RAX_RCX_JLE_REL32,
      TPL_CMP_RAX_RCX_JG_REL32, TPL_CMP_RAX_RCX_JGE_REL32,
      TPL_CMP_RAX_RCX_JB_REL32, TPL_CMP_RAX_RCX_JBE_REL32,
      TPL_CMP_RAX_RCX_JA_REL32, TPL_CMP_RAX_RCX_JAE_REL32};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? rax_tbl[cc] : eax_tbl[cc];
}

static FastTpl fused_cmp_rdx_tpl(int is64, int cc) {
  static const FastTpl eax_tbl[10] = {
      TPL_CMP_EAX_EDX_JE_REL32, TPL_CMP_EAX_EDX_JNE_REL32,
      TPL_CMP_EAX_EDX_JL_REL32, TPL_CMP_EAX_EDX_JLE_REL32,
      TPL_CMP_EAX_EDX_JG_REL32, TPL_CMP_EAX_EDX_JGE_REL32,
      TPL_CMP_EAX_EDX_JB_REL32, TPL_CMP_EAX_EDX_JBE_REL32,
      TPL_CMP_EAX_EDX_JA_REL32, TPL_CMP_EAX_EDX_JAE_REL32};
  static const FastTpl rax_tbl[10] = {
      TPL_CMP_RAX_RDX_JE_REL32, TPL_CMP_RAX_RDX_JNE_REL32,
      TPL_CMP_RAX_RDX_JL_REL32, TPL_CMP_RAX_RDX_JLE_REL32,
      TPL_CMP_RAX_RDX_JG_REL32, TPL_CMP_RAX_RDX_JGE_REL32,
      TPL_CMP_RAX_RDX_JB_REL32, TPL_CMP_RAX_RDX_JBE_REL32,
      TPL_CMP_RAX_RDX_JA_REL32, TPL_CMP_RAX_RDX_JAE_REL32};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? rax_tbl[cc] : eax_tbl[cc];
}

static FastTpl fused_cmp_mem_imm_tpl(int is64, int cc) {
  static const FastTpl t32[10] = {
      TPL_CMP_M32_IMM32_JE_REL32,
      TPL_CMP_M32_IMM32_JNE_REL32,
      TPL_CMP_M32_IMM32_JL_REL32,
      TPL_CMP_M32_IMM32_JLE_REL32,
      TPL_CMP_M32_IMM32_JG_REL32,
      TPL_CMP_M32_IMM32_JGE_REL32,
      TPL_CMP_M32_IMM32_JB_REL32,
      TPL_CMP_M32_IMM32_JBE_REL32,
      TPL_CMP_M32_IMM32_JA_REL32,
      TPL_CMP_M32_IMM32_JAE_REL32};
  static const FastTpl t64[10] = {
      TPL_CMP_M64_IMM32_JE_REL32,
      TPL_CMP_M64_IMM32_JNE_REL32,
      TPL_CMP_M64_IMM32_JL_REL32,
      TPL_CMP_M64_IMM32_JLE_REL32,
      TPL_CMP_M64_IMM32_JG_REL32,
      TPL_CMP_M64_IMM32_JGE_REL32,
      TPL_CMP_M64_IMM32_JB_REL32,
      TPL_CMP_M64_IMM32_JBE_REL32,
      TPL_CMP_M64_IMM32_JA_REL32,
      TPL_CMP_M64_IMM32_JAE_REL32};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? t64[cc] : t32[cc];
}

static FastTpl fused_cmp_mem_mem_tpl(int is64, int cc) {
  static const FastTpl t32[10] = {
      TPL_CMP_M32_M32_JE_REL32,
      TPL_CMP_M32_M32_JNE_REL32,
      TPL_CMP_M32_M32_JL_REL32,
      TPL_CMP_M32_M32_JLE_REL32,
      TPL_CMP_M32_M32_JG_REL32,
      TPL_CMP_M32_M32_JGE_REL32,
      TPL_CMP_M32_M32_JB_REL32,
      TPL_CMP_M32_M32_JBE_REL32,
      TPL_CMP_M32_M32_JA_REL32,
      TPL_CMP_M32_M32_JAE_REL32};
  static const FastTpl t64[10] = {
      TPL_CMP_M64_M64_JE_REL32,
      TPL_CMP_M64_M64_JNE_REL32,
      TPL_CMP_M64_M64_JL_REL32,
      TPL_CMP_M64_M64_JLE_REL32,
      TPL_CMP_M64_M64_JG_REL32,
      TPL_CMP_M64_M64_JGE_REL32,
      TPL_CMP_M64_M64_JB_REL32,
      TPL_CMP_M64_M64_JBE_REL32,
      TPL_CMP_M64_M64_JA_REL32,
      TPL_CMP_M64_M64_JAE_REL32};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? t64[cc] : t32[cc];
}

static FastTpl fused_cmp_loc_imm_set_tpl(int is64, int cc) {
  static const FastTpl t32[10] = {
      TPL_CMP_M32_IMM32_SETE_RAX,
      TPL_CMP_M32_IMM32_SETNE_RAX,
      TPL_CMP_M32_IMM32_SETL_RAX,
      TPL_CMP_M32_IMM32_SETLE_RAX,
      TPL_CMP_M32_IMM32_SETG_RAX,
      TPL_CMP_M32_IMM32_SETGE_RAX,
      TPL_CMP_M32_IMM32_SETB_RAX,
      TPL_CMP_M32_IMM32_SETBE_RAX,
      TPL_CMP_M32_IMM32_SETA_RAX,
      TPL_CMP_M32_IMM32_SETAE_RAX};
  static const FastTpl t64[10] = {
      TPL_CMP_M64_IMM32_SETE_RAX,
      TPL_CMP_M64_IMM32_SETNE_RAX,
      TPL_CMP_M64_IMM32_SETL_RAX,
      TPL_CMP_M64_IMM32_SETLE_RAX,
      TPL_CMP_M64_IMM32_SETG_RAX,
      TPL_CMP_M64_IMM32_SETGE_RAX,
      TPL_CMP_M64_IMM32_SETB_RAX,
      TPL_CMP_M64_IMM32_SETBE_RAX,
      TPL_CMP_M64_IMM32_SETA_RAX,
      TPL_CMP_M64_IMM32_SETAE_RAX};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? t64[cc] : t32[cc];
}

static FastTpl fused_cmp_loc_mem_set_tpl(int is64, int cc) {
  static const FastTpl t32[10] = {
      TPL_CMP_M32_M32_SETE_RAX,
      TPL_CMP_M32_M32_SETNE_RAX,
      TPL_CMP_M32_M32_SETL_RAX,
      TPL_CMP_M32_M32_SETLE_RAX,
      TPL_CMP_M32_M32_SETG_RAX,
      TPL_CMP_M32_M32_SETGE_RAX,
      TPL_CMP_M32_M32_SETB_RAX,
      TPL_CMP_M32_M32_SETBE_RAX,
      TPL_CMP_M32_M32_SETA_RAX,
      TPL_CMP_M32_M32_SETAE_RAX};
  static const FastTpl t64[10] = {
      TPL_CMP_M64_M64_SETE_RAX,
      TPL_CMP_M64_M64_SETNE_RAX,
      TPL_CMP_M64_M64_SETL_RAX,
      TPL_CMP_M64_M64_SETLE_RAX,
      TPL_CMP_M64_M64_SETG_RAX,
      TPL_CMP_M64_M64_SETGE_RAX,
      TPL_CMP_M64_M64_SETB_RAX,
      TPL_CMP_M64_M64_SETBE_RAX,
      TPL_CMP_M64_M64_SETA_RAX,
      TPL_CMP_M64_M64_SETAE_RAX};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? t64[cc] : t32[cc];
}

static FastTpl fused_cmp_imm_set_tpl(int is64, int cc) {
  static const FastTpl t32[10] = {
      TPL_CMP_EAX_IMM32_SETE_RAX,
      TPL_CMP_EAX_IMM32_SETNE_RAX,
      TPL_CMP_EAX_IMM32_SETL_RAX,
      TPL_CMP_EAX_IMM32_SETLE_RAX,
      TPL_CMP_EAX_IMM32_SETG_RAX,
      TPL_CMP_EAX_IMM32_SETGE_RAX,
      TPL_CMP_EAX_IMM32_SETB_RAX,
      TPL_CMP_EAX_IMM32_SETBE_RAX,
      TPL_CMP_EAX_IMM32_SETA_RAX,
      TPL_CMP_EAX_IMM32_SETAE_RAX};
  static const FastTpl t64[10] = {
      TPL_CMP_RAX_IMM32_SETE_RAX,
      TPL_CMP_RAX_IMM32_SETNE_RAX,
      TPL_CMP_RAX_IMM32_SETL_RAX,
      TPL_CMP_RAX_IMM32_SETLE_RAX,
      TPL_CMP_RAX_IMM32_SETG_RAX,
      TPL_CMP_RAX_IMM32_SETGE_RAX,
      TPL_CMP_RAX_IMM32_SETB_RAX,
      TPL_CMP_RAX_IMM32_SETBE_RAX,
      TPL_CMP_RAX_IMM32_SETA_RAX,
      TPL_CMP_RAX_IMM32_SETAE_RAX};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? t64[cc] : t32[cc];
}

static FastTpl fused_cmp_rcx_set_tpl(int is64, int cc) {
  static const FastTpl t32[10] = {
      TPL_CMP_EAX_ECX_SETE_RAX,
      TPL_CMP_EAX_ECX_SETNE_RAX,
      TPL_CMP_EAX_ECX_SETL_RAX,
      TPL_CMP_EAX_ECX_SETLE_RAX,
      TPL_CMP_EAX_ECX_SETG_RAX,
      TPL_CMP_EAX_ECX_SETGE_RAX,
      TPL_CMP_EAX_ECX_SETB_RAX,
      TPL_CMP_EAX_ECX_SETBE_RAX,
      TPL_CMP_EAX_ECX_SETA_RAX,
      TPL_CMP_EAX_ECX_SETAE_RAX};
  static const FastTpl t64[10] = {
      TPL_CMP_RAX_RCX_SETE_RAX,
      TPL_CMP_RAX_RCX_SETNE_RAX,
      TPL_CMP_RAX_RCX_SETL_RAX,
      TPL_CMP_RAX_RCX_SETLE_RAX,
      TPL_CMP_RAX_RCX_SETG_RAX,
      TPL_CMP_RAX_RCX_SETGE_RAX,
      TPL_CMP_RAX_RCX_SETB_RAX,
      TPL_CMP_RAX_RCX_SETBE_RAX,
      TPL_CMP_RAX_RCX_SETA_RAX,
      TPL_CMP_RAX_RCX_SETAE_RAX};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? t64[cc] : t32[cc];
}

static FastTpl fused_cmp_rdx_set_tpl(int is64, int cc) {
  static const FastTpl t32[10] = {
      TPL_CMP_EAX_EDX_SETE_RAX,
      TPL_CMP_EAX_EDX_SETNE_RAX,
      TPL_CMP_EAX_EDX_SETL_RAX,
      TPL_CMP_EAX_EDX_SETLE_RAX,
      TPL_CMP_EAX_EDX_SETG_RAX,
      TPL_CMP_EAX_EDX_SETGE_RAX,
      TPL_CMP_EAX_EDX_SETB_RAX,
      TPL_CMP_EAX_EDX_SETBE_RAX,
      TPL_CMP_EAX_EDX_SETA_RAX,
      TPL_CMP_EAX_EDX_SETAE_RAX};
  static const FastTpl t64[10] = {
      TPL_CMP_RAX_RDX_SETE_RAX,
      TPL_CMP_RAX_RDX_SETNE_RAX,
      TPL_CMP_RAX_RDX_SETL_RAX,
      TPL_CMP_RAX_RDX_SETLE_RAX,
      TPL_CMP_RAX_RDX_SETG_RAX,
      TPL_CMP_RAX_RDX_SETGE_RAX,
      TPL_CMP_RAX_RDX_SETB_RAX,
      TPL_CMP_RAX_RDX_SETBE_RAX,
      TPL_CMP_RAX_RDX_SETA_RAX,
      TPL_CMP_RAX_RDX_SETAE_RAX};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return is64 ? t64[cc] : t32[cc];
}

static FastTpl fused_enum_tag_cmp_tpl(int cc) {
  static const FastTpl tbl[10] = {
      TPL_ENUM_TAG_LOCAL_IMM32_JE_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JNE_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JL_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JLE_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JG_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JGE_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JB_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JBE_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JA_REL32,
      TPL_ENUM_TAG_LOCAL_IMM32_JAE_REL32};
  if (cc < 0 || cc > 9) {
    return TPL_COUNT;
  }
  return tbl[cc];
}

static FastTpl fused_local_imm_tpl(uint32_t type, LangIrOp op) {
  if (type == LIR_T_I32) {
    switch (op) {
      case LIR_ADD: return TPL_FLI_ADD_I32;
      case LIR_SUB: return TPL_FLI_SUB_I32;
      case LIR_MUL: return TPL_FLI_MUL_I32;
      case LIR_BITAND: return TPL_FLI_AND_I32;
      case LIR_BITOR: return TPL_FLI_OR_I32;
      case LIR_BITXOR: return TPL_FLI_XOR_I32;
      case LIR_SHL: return TPL_FLI_SHL_I32;
      case LIR_SHR: return TPL_FLI_SHR_I32;
      default: return TPL_COUNT;
    }
  }
  if (type == LIR_T_U32) {
    switch (op) {
      case LIR_ADD: return TPL_FLI_ADD_U32;
      case LIR_SUB: return TPL_FLI_SUB_U32;
      case LIR_MUL: return TPL_FLI_MUL_U32;
      case LIR_BITAND: return TPL_FLI_AND_U32;
      case LIR_BITOR: return TPL_FLI_OR_U32;
      case LIR_BITXOR: return TPL_FLI_XOR_U32;
      case LIR_SHL: return TPL_FLI_SHL_U32;
      case LIR_SHR: return TPL_FLI_SHR_U32;
      default: return TPL_COUNT;
    }
  }
  if (type == LIR_T_I64) {
    switch (op) {
      case LIR_ADD: return TPL_FLI_ADD_I64;
      case LIR_SUB: return TPL_FLI_SUB_I64;
      case LIR_MUL: return TPL_FLI_MUL_I64;
      case LIR_BITAND: return TPL_FLI_AND_I64;
      case LIR_BITOR: return TPL_FLI_OR_I64;
      case LIR_BITXOR: return TPL_FLI_XOR_I64;
      case LIR_SHL: return TPL_FLI_SHL_I64;
      case LIR_SHR: return TPL_FLI_SHR_I64;
      default: return TPL_COUNT;
    }
  }
  if (type == LIR_T_U64) {
    switch (op) {
      case LIR_ADD: return TPL_FLI_ADD_U64;
      case LIR_SUB: return TPL_FLI_SUB_U64;
      case LIR_MUL: return TPL_FLI_MUL_U64;
      case LIR_BITAND: return TPL_FLI_AND_U64;
      case LIR_BITOR: return TPL_FLI_OR_U64;
      case LIR_BITXOR: return TPL_FLI_XOR_U64;
      case LIR_SHL: return TPL_FLI_SHL_U64;
      case LIR_SHR: return TPL_FLI_SHR_U64;
      default: return TPL_COUNT;
    }
  }
  return TPL_COUNT;
}

/* Emit a comparison producing a canonical bool in RAX for the non-string
 * paths (integer and f64).  String comparisons are emitted separately in
 * emit_compare because they call runtime helpers. */
static void emit_compare_value(EmitCtx *g, const LangIrInstr *in,
                               size_t lhs_slot, size_t rhs_slot) {
  Fd *fd = g->fd;
  uint32_t type = in->type;
  if (type == LIR_T_F64) {
    emit_load_binop_operands(g, lhs_slot, rhs_slot);
    fd_plain(fd, TPL_MOVQ_XMM0_RAX);
    fd_plain(fd, TPL_MOVQ_XMM1_RCX);
    fd_plain(fd, TPL_UCOMISD_XMM0_XMM1);
    switch (in->op) {
      case LIR_EQ:
        fd_plain(fd, TPL_SETE_AL);
        fd_plain(fd, TPL_SETNP_CL);
        fd_plain(fd, TPL_MOVZX_EAX_AL);
        fd_plain(fd, TPL_MOVZX_ECX_CL);
        fd_plain(fd, TPL_AND_EAX_ECX);
        break;
      case LIR_NE:
        fd_plain(fd, TPL_SETNE_AL);
        fd_plain(fd, TPL_SETP_CL);
        fd_plain(fd, TPL_MOVZX_EAX_AL);
        fd_plain(fd, TPL_MOVZX_ECX_CL);
        fd_plain(fd, TPL_OR_EAX_ECX);
        break;
      case LIR_LT:
        fd_plain(fd, TPL_SETB_AL);
        fd_plain(fd, TPL_SETNP_CL);
        fd_plain(fd, TPL_MOVZX_EAX_AL);
        fd_plain(fd, TPL_MOVZX_ECX_CL);
        fd_plain(fd, TPL_AND_EAX_ECX);
        break;
      case LIR_LE:
        fd_plain(fd, TPL_SETBE_AL);
        fd_plain(fd, TPL_SETNP_CL);
        fd_plain(fd, TPL_MOVZX_EAX_AL);
        fd_plain(fd, TPL_MOVZX_ECX_CL);
        fd_plain(fd, TPL_AND_EAX_ECX);
        break;
      case LIR_GT:
        fd_plain(fd, TPL_SETA_AL);
        fd_plain(fd, TPL_MOVZX_EAX_AL);
        break;
      default:
        fd_plain(fd, TPL_SETAE_AL);
        fd_plain(fd, TPL_MOVZX_EAX_AL);
        break;
    }
    return;
  }
  int is64 = type == LIR_T_I64 || type == LIR_T_U64;
  int cc = fd_compare_cc(g->mod, in, 0);
  if (g->rdx_valid && g->rdx_slot == rhs_slot) {
    force_rax_slot(g, lhs_slot);
    g->rdx_valid = 0;
    FastTpl tpl = fused_cmp_rdx_set_tpl(is64, cc);
    if (tpl != TPL_COUNT) {
      fd_plain(fd, tpl);
      g->fd->stats.fused_compare_sets++;
      return;
    }
    fd_plain(fd, is64 ? TPL_CMP_RAX_RDX : TPL_CMP_EAX_EDX);
    emit_int_compare_setcc(g, in);
    return;
  }
  if (g->vconst_valid && g->vconst_slot == rhs_slot &&
      (!is64 || fd_const_fits_simm32(g->vconst))) {
    uint64_t v = g->vconst;
    g->vconst_valid = 0;
    g->fd->stats.accumulator_reads++;
    force_rax_slot(g, lhs_slot);
    FastTpl tpl = fused_cmp_imm_set_tpl(is64, cc);
    if (tpl != TPL_COUNT) {
      fd_imm32(fd, tpl, (uint32_t)(v & 0xffffffffu));
      g->fd->stats.fused_compare_sets++;
      g->fd->stats.peephole_immediates++;
      return;
    }
    fd_imm32(fd, is64 ? TPL_CMP_RAX_IMM32 : TPL_CMP_EAX_IMM32,
             (uint32_t)(v & 0xffffffffu));
    g->fd->stats.peephole_immediates++;
  } else {
    emit_load_binop_operands(g, lhs_slot, rhs_slot);
    FastTpl tpl = fused_cmp_rcx_set_tpl(is64, cc);
    if (tpl != TPL_COUNT) {
      fd_plain(fd, tpl);
      g->fd->stats.fused_compare_sets++;
      return;
    }
    fd_plain(fd, is64 ? TPL_CMP_RAX_RCX : TPL_CMP_EAX_ECX);
  }
  emit_int_compare_setcc(g, in);
}

/* Fused integer compare + conditional branch (JZ/JNZ) using pre-encoded
 * compare-branch templates.  Returns 1 when emitted.  The caller has
 * already verified the pattern and that the comparison result slot is dead
 * after the branch. */
static void cache_flush_below(EmitCtx *g, size_t boundary,
                              const unsigned char *row, int to_cs);

static int emit_compare_branch(EmitCtx *g, const LangIrInstr *cmp,
                               const LangIrInstr *br, size_t d,
                               size_t label, const unsigned char *br_live) {
  if (cmp->type == LIR_T_F64 || cmp->type == LIR_T_STR) {
    return 0;
  }
  int invert = br->op == LIR_JZ;
  int cc = fd_compare_cc(g->mod, cmp, invert);
  int is64 = cmp->type == LIR_T_I64 || cmp->type == LIR_T_U64;
  size_t lhs = d - 2u;
  size_t rhs = d - 1u;
  /* Canonicalise cached values below the operands (live into the branch)
   * before we consume the operand registers. */
  cache_flush_below(g, lhs, br_live, 0);
  Fd *fd = g->fd;
  if (g->vconst_valid && g->vconst_slot == rhs &&
      (!is64 || fd_const_fits_simm32(g->vconst))) {
    uint64_t v = g->vconst;
    g->vconst_valid = 0;
    g->fd->stats.accumulator_reads++;
    force_rax_slot(g, lhs);
    g->rax_valid = 0;
    g->rax_const_valid = 0;
    FastTpl tpl = fused_cmp_imm_tpl(is64, cc);
    if (tpl == TPL_COUNT) {
      return 0;
    }
    size_t start = fd_emit_raw4(
        fd, tpl, (const uint64_t[4]){(uint32_t)(v & 0xffffffffu), 0, 0, 0});
    fd_add_fixup(fd, FIX_LABEL,
                 start +
                     (size_t)k_templates[(size_t)tpl].patch_off[1],
                 label, 0);
    fd->stats.fused_compare_branches++;
    fd->stats.peephole_immediates++;
    cache_drop_from(g, lhs);
    return 1;
  }
  if (g->rdx_valid && g->rdx_slot == rhs) {
    force_rax_slot(g, lhs);
    g->rax_valid = 0;
    g->rax_const_valid = 0;
    g->rdx_valid = 0;
    FastTpl tpl = fused_cmp_rdx_tpl(is64, cc);
    if (tpl != TPL_COUNT) {
      size_t start = fd_emit_raw(fd, tpl, 0);
      fd_add_fixup(fd, FIX_LABEL,
                   start + (size_t)k_templates[(size_t)tpl].patch_off[0],
                   label, 0);
      fd->stats.fused_compare_branches++;
      cache_drop_from(g, lhs);
      return 1;
    }
    /* No fused RDX stub: fall back to RCX compare + branch template. */
    fd_plain(fd, TPL_MOV_RCX_RDX);
    tpl = fused_cmp_reg_tpl(is64, cc);
    size_t start = fd_emit_raw(fd, tpl, 0);
    fd_add_fixup(fd, FIX_LABEL,
                 start + (size_t)k_templates[(size_t)tpl].patch_off[0], label,
                 0);
    fd->stats.fused_compare_branches++;
    cache_drop_from(g, lhs);
    return 1;
  }
  emit_load_binop_operands(g, lhs, rhs);
  g->rax_valid = 0;
  g->rax_const_valid = 0;
  FastTpl tpl = fused_cmp_reg_tpl(is64, cc);
  if (tpl == TPL_COUNT) {
    return 0;
  }
  size_t start = fd_emit_raw(fd, tpl, 0);
  fd_add_fixup(fd, FIX_LABEL,
               start + (size_t)k_templates[(size_t)tpl].patch_off[0],
               label, 0);
  fd->stats.fused_compare_branches++;
  cache_drop_from(g, lhs);
  return 1;
}

/* Comparison entry point for standalone comparisons: string comparisons
 * call runtime helpers (and consume their cached operands); integer/f64
 * delegate to emit_compare_value. */
static void emit_compare(EmitCtx *g, const LangIrInstr *in, size_t lhs_slot,
                         size_t rhs_slot) {
  Fd *fd = g->fd;
  if (in->type == LIR_T_STR) {
    /* Base for helper call consumes operands and produces the bool at
     * lhs_slot; cached values below lhs_slot stay live across the call. */
    emit_load_slot(g, lhs_slot, TPL_MOV_RBP_TO_RDI);
    emit_load_slot(g, rhs_slot, TPL_MOV_RBP_TO_RSI);
    cache_prepare_call(g, lhs_slot);
    if (in->op == LIR_EQ || in->op == LIR_NE) {
      fd_emit_call(fd, "__lang_rt_str_eq");
      if (in->op == LIR_NE) {
        fd_imm32(fd, TPL_XOR_EAX_IMM32, 1u);
      }
    } else {
      fd_emit_call(fd, "__lang_rt_str_cmp");
      fd_imm32(fd, TPL_CMP_RAX_IMM32, 0u);
      int is_signed = 1;
      FastTpl t;
      if (in->op == LIR_LT) {
        t = signed_cc_set(0, is_signed);
      } else if (in->op == LIR_LE) {
        t = signed_cc_set(1, is_signed);
      } else if (in->op == LIR_GT) {
        t = signed_cc_set(2, is_signed);
      } else {
        t = signed_cc_set(3, is_signed);
      }
      fd_plain(fd, t);
      fd_plain(fd, TPL_MOVZX_EAX_AL);
    }
    return;
  }
  emit_compare_value(g, in, lhs_slot, rhs_slot);
}

typedef void (*ExtX64LoadArg)(void *ctx, size_t k, int rid);
/* rid: 0 RDI, 1 RSI, 2 RDX, 3 RCX, 4 R8, 5 R9, 6 RAX, 7 R10 */
enum { FREG_RDI = 0, FREG_RSI = 1, FREG_RDX = 2, FREG_RCX = 3,
       FREG_R8 = 4, FREG_R9 = 5, FREG_RAX = 6, FREG_R10 = 7 };

static int x64_ext_call_needs_marshal_fast(const LangIrModule *mod,
                                           const LangIrFunction *callee) {
  if (mod == NULL || callee == NULL || !callee->is_extern) {
    return 0;
  }
  if (lang_ext_abi_is_agg(mod, callee->ret_type)) {
    return 1;
  }
  for (size_t k = 0u; k < callee->n_params; k++) {
    if (lang_ext_abi_is_agg(mod, callee->param_types[k])) {
      return 1;
    }
  }
  return 0;
}

static void fd_ext_rsp_load_to_arg(Fd *fd, int rid, int32_t disp) {
  switch (rid) {
    case FREG_RDI: fd_disp(fd, TPL_MOV_RDI_RSP_DISP, disp); break;
    case FREG_RSI: fd_disp(fd, TPL_MOV_RSI_RSP_DISP, disp); break;
    case FREG_RDX: fd_disp(fd, TPL_MOV_RDX_RSP_DISP, disp); break;
    case FREG_RCX: fd_disp(fd, TPL_MOV_RCX_RSP_DISP, disp); break;
    case FREG_R8: fd_disp(fd, TPL_MOV_R8_RSP_DISP, disp); break;
    case FREG_R9: fd_disp(fd, TPL_MOV_R9_RSP_DISP, disp); break;
    case FREG_R10: fd_disp(fd, TPL_MOV_R10_RSP_DISP, disp); break;
    default: fd_disp(fd, TPL_MOV_RAX_RSP_DISP, disp); break;
  }
}

static void fd_ext_zero(Fd *fd, int32_t disp, uint64_t bytes) {
  fd_plain(fd, TPL_XOR_EAX_EAX);
  uint64_t nq = (bytes + 7u) / 8u;
  for (uint64_t i = 0u; i < nq; i++) {
    fd_disp(fd, TPL_MOV_RAX_RSP_DISP_STORE, disp + (int32_t)(8u * i));
  }
}

static void fd_ext_emit_guards(Fd *fd, const ExtAbiInfo *info,
                               const ExtAbiLeaf *lf, int32_t rtemp,
                               int from_c, size_t skip) {
  for (uint32_t i = 0u; i < lf->guard_count; i++) {
    const ExtAbiGuard *g = &info->guards[lf->guard_start + i];
    if (from_c) {
      fd_disp(fd, TPL_MOV32_RAX_RSP_DISP,
              rtemp + (int32_t)g->c_tag_off);
      fd_imm32(fd, TPL_CMP_EAX_IMM32, g->variant);
      fd_emit_label(fd, TPL_JNE_REL32, skip);
    } else {
      uint32_t chain[EXT_ABI_MAX_DEPTH + 1u];
      size_t n = 0u;
      int32_t node = (int32_t)g->enum_node;
      while (node >= 0 && n < EXT_ABI_MAX_DEPTH + 1u) {
        chain[n++] = (uint32_t)node;
        node = info->nodes[(uint32_t)node].parent;
      }
      for (size_t j = n; j > 1u; j--) {
        const ExtAbiNode *child = &info->nodes[chain[j - 2u]];
        fd_disp(fd, j == n ? TPL_MOV_R11_R10_DISP
                           : TPL_MOV_R11_R11_DISP,
                (int32_t)child->parent_slot_off);
      }
      fd_disp(fd, TPL_MOV_RAX_R11_DISP, 0);
      fd_imm64(fd, TPL_MOV_IMM64_RCX, (uint64_t)g->variant);
      fd_plain(fd, TPL_CMP_RAX_RCX);
      fd_emit_label(fd, TPL_JNE_REL32, skip);
    }
  }
}

static void fd_ext_copy_out(Fd *fd, const ExtAbiInfo *info, int32_t temp) {
  for (uint32_t i = 0u; i < info->leaf_count; i++) {
    const ExtAbiLeaf *lf = &info->leaves[i];
    size_t skip = lf->depth > 0u || lf->guard_count > 0u
                      ? fd_label_new(fd)
                      : 0u;
    if (lf->guard_count > 0u) {
      fd_ext_emit_guards(fd, info, lf, 0, 0, skip);
    }
    if (lf->depth == 0u) {
      fd_disp(fd, TPL_MOV_RAX_R10_DISP, (int32_t)lf->slot_off[0]);
    } else {
      fd_disp(fd, TPL_MOV_R11_R10_DISP, (int32_t)lf->slot_off[0]);
      fd_plain(fd, TPL_MOV_RAX_R11);
      fd_emit_label(fd, TPL_TEST_RAX_RAX_JE_REL32, skip);
      for (uint8_t d = 1u; d < lf->depth; d++) {
        fd_disp(fd, TPL_MOV_R11_R11_DISP, (int32_t)lf->slot_off[d]);
        fd_plain(fd, TPL_MOV_RAX_R11);
        fd_emit_label(fd, TPL_TEST_RAX_RAX_JE_REL32, skip);
      }
      fd_disp(fd, TPL_MOV_RAX_R11_DISP, (int32_t)lf->slot_off[lf->depth]);
    }
    int32_t dst = temp + (int32_t)lf->c_off;
    if (lf->width == 1u) {
      fd_disp(fd, TPL_MOV8_RAX_RSP_DISP_STORE, dst);
    } else if (lf->width == 4u) {
      fd_disp(fd, TPL_MOV32_RAX_RSP_DISP_STORE, dst);
    } else {
      fd_disp(fd, TPL_MOV_RAX_RSP_DISP_STORE, dst);
    }
    if (lf->depth > 0u || lf->guard_count > 0u) {
      fd_label_def(fd, skip);
    }
  }
}

static void fd_ext_copy_in(Fd *fd, const ExtAbiInfo *info, int32_t rtemp,
                           int32_t nbase) {
  for (uint32_t i = 0u; i < info->node_count; i++) {
    const ExtAbiNode *nd = &info->nodes[i];
    fd_imm64(fd, TPL_MOV_IMM64_RDI, nd->bytes);
    fd_emit_call(fd, "__lang_rt_alloc");
    if (nd->parent >= 0) {
      fd_disp(fd, TPL_MOV_R10_RSP_DISP,
              nbase + (int32_t)(8u * (uint32_t)nd->parent));
      fd_disp(fd, TPL_MOV_RAX_TO_R10_DISP, (int32_t)nd->parent_slot_off);
    }
    fd_disp(fd, TPL_MOV_RAX_RSP_DISP_STORE, nbase + (int32_t)(8u * i));
  }
  for (uint32_t i = 0u; i < info->leaf_count; i++) {
    const ExtAbiLeaf *lf = &info->leaves[i];
    size_t skip = lf->guard_count > 0u ? fd_label_new(fd) : 0u;
    if (lf->guard_count > 0u) {
      fd_ext_emit_guards(fd, info, lf, rtemp, 1, skip);
    }
    int32_t src = rtemp + (int32_t)lf->c_off;
    fd_disp(fd, TPL_MOV_R10_RSP_DISP, nbase + (int32_t)(8u * (uint32_t)lf->node));
    if (lf->width == 1u) {
      fd_disp(fd, TPL_MOVZX8_RAX_RSP_DISP, src);
    } else if (lf->width == 4u) {
      fd_disp(fd, TPL_MOV32_RAX_RSP_DISP, src);
      if (lf->sign_ext != 0u) {
        fd_plain(fd, TPL_MOVSXD_RAX_EAX);
      }
    } else {
      fd_disp(fd, TPL_MOV_RAX_RSP_DISP, src);
    }
    fd_disp(fd, TPL_MOV_RAX_TO_R10_DISP, (int32_t)lf->slot_off[lf->depth]);
    if (lf->guard_count > 0u) {
      fd_label_def(fd, skip);
    }
  }
  fd_disp(fd, TPL_MOV_RAX_RSP_DISP, nbase);
}

typedef struct ExtFastCallCtx {
  EmitCtx *g;
  const LangIrFunction *callee;
  size_t base;
} ExtFastCallCtx;

static void fd_load_frame_arg(void *ctx, size_t k, int rid) {
  ExtFastCallCtx *c = (ExtFastCallCtx *)ctx;
  int32_t disp = fn_slot_off(c->g, c->base + k);
  switch (rid) {
    case FREG_RDI: fd_disp(c->g->fd, TPL_MOV_RBP_TO_RDI, disp); break;
    case FREG_RSI: fd_disp(c->g->fd, TPL_MOV_RBP_TO_RSI, disp); break;
    case FREG_RDX: fd_disp(c->g->fd, TPL_MOV_RBP_TO_RDX, disp); break;
    case FREG_RCX: fd_disp(c->g->fd, TPL_MOV_RBP_TO_RCX, disp); break;
    case FREG_R8: fd_disp(c->g->fd, TPL_MOV_RBP_TO_R8, disp); break;
    case FREG_R9: fd_disp(c->g->fd, TPL_MOV_RBP_TO_R9, disp); break;
    case FREG_R10: fd_disp(c->g->fd, TPL_MOV_RBP_TO_R10, disp); break;
    default: fd_disp(c->g->fd, TPL_MOV_RBP_TO_RAX, disp); break;
  }
}

static void fd_ext_call_core(EmitCtx *g, const LangIrModule *mod, size_t fi,
                             size_t n, void *ctx, ExtX64LoadArg load) {
  Fd *fd = g->fd;
  const LangIrFunction *callee = &mod->funcs[fi];
  ExtAbiInfo ret_info;
  int ret_agg = lang_ext_abi_classify(mod, callee->ret_type, &ret_info);
  if (ret_info.is_agg && !ret_info.supported) {
    fd_fail(fd, "extern C aggregate return shape is not supported by the "
                "fast x86-64 ABI marshaller");
    lang_ext_abi_info_free(&ret_info);
    return;
  }
  cache_flush(g);
  int ret_sret = ret_agg && ret_info.x64_kind == EXT_X64_MEM;
  size_t gi = ret_sret ? 1u : 0u;
  size_t xi = 0u, stack_bytes = 0u, temp_bytes = 0u;
  for (size_t k = 0u; k < n; k++) {
    uint32_t pt = callee->param_types[k];
    ExtAbiInfo info;
    int agg = lang_ext_abi_classify(mod, pt, &info);
    if (info.is_agg && !info.supported) {
      fd_fail(fd, "extern C aggregate parameter shape is not supported by "
                  "the fast x86-64 ABI marshaller");
      lang_ext_abi_info_free(&info);
      lang_ext_abi_info_free(&ret_info);
      return;
    }
    if (agg) {
      temp_bytes += (size_t)info.stack_size;
      if (info.x64_kind == EXT_X64_MEM) {
        stack_bytes += (size_t)info.stack_size;
      } else {
        size_t need_gpr = 0u, need_xmm = 0u;
        for (uint8_t e = 0u; e < info.eb_count; e++) {
          if (info.eb[e] == (uint8_t)EXT_EB_SSE) {
            need_xmm++;
          } else {
            need_gpr++;
          }
        }
        if (gi + need_gpr <= 6u && xi + need_xmm <= 8u) {
          gi += need_gpr;
          xi += need_xmm;
        } else {
          stack_bytes += (size_t)info.stack_size;
        }
      }
    } else if (pt == LIR_T_F64) {
      if (xi < 8u) xi++; else stack_bytes += 8u;
    } else if (gi < 6u) {
      gi++;
    } else {
      stack_bytes += 8u;
    }
    lang_ext_abi_info_free(&info);
  }
  size_t tbase = stack_bytes;
  size_t rtemp = tbase + temp_bytes;
  size_t ret_bytes = ret_agg ? (size_t)ret_info.stack_size : 0u;
  size_t nbase = rtemp + ret_bytes;
  size_t node_bytes = ret_agg ? 8u * (size_t)ret_info.node_count : 0u;
  size_t scratch = (nbase + node_bytes + 15u) & ~(size_t)15u;
  if (scratch > (size_t)INT32_MAX) {
    fd_fail(fd, "extern C scratch frame overflow");
    lang_ext_abi_info_free(&ret_info);
    return;
  }
  fd_imm32(fd, TPL_SUB_RSP_IMM32, (uint32_t)scratch);

  size_t cur_temp = tbase;
  for (size_t k = 0u; k < n; k++) {
    ExtAbiInfo info;
    if (!lang_ext_abi_classify(mod, callee->param_types[k], &info)) {
      continue;
    }
    int32_t toff = (int32_t)cur_temp;
    cur_temp += (size_t)info.stack_size;
    fd_ext_zero(fd, toff, info.size);
    load(ctx, k, FREG_R10);
    fd_ext_copy_out(fd, &info, toff);
    lang_ext_abi_info_free(&info);
  }

  if (ret_sret) {
    fd_disp(fd, TPL_LEA_RDI_RSP_DISP, (int32_t)rtemp);
  }
  gi = ret_sret ? 1u : 0u;
  xi = 0u;
  size_t stack_off = 0u;
  cur_temp = tbase;
  for (size_t k = 0u; k < n; k++) {
    uint32_t pt = callee->param_types[k];
    ExtAbiInfo info;
    int agg = lang_ext_abi_classify(mod, pt, &info);
    if (agg) {
      int32_t toff = (int32_t)cur_temp;
      cur_temp += (size_t)info.stack_size;
      if (info.x64_kind == EXT_X64_MEM) {
        size_t nq = (size_t)(info.stack_size / 8u);
        for (size_t q = 0u; q < nq; q++) {
          fd_ext_rsp_load_to_arg(fd, FREG_RAX, toff + (int32_t)(8u * q));
          fd_disp(fd, TPL_MOV_RAX_RSP_DISP_STORE,
                  (int32_t)(stack_off + 8u * q));
        }
        stack_off += (size_t)info.stack_size;
      } else {
        size_t need_gpr = 0u, need_xmm = 0u;
        for (uint8_t e = 0u; e < info.eb_count; e++) {
          if (info.eb[e] == (uint8_t)EXT_EB_SSE) {
            need_xmm++;
          } else {
            need_gpr++;
          }
        }
        if (gi + need_gpr <= 6u && xi + need_xmm <= 8u) {
          for (uint8_t e = 0u; e < info.eb_count; e++) {
            int32_t eoff = toff + (int32_t)(8u * e);
            if (info.eb[e] == (uint8_t)EXT_EB_SSE) {
              fd_ext_rsp_load_to_arg(fd, FREG_RAX, eoff);
              fd_plain(fd, k_fp_arg_set[xi]);
              xi++;
            } else {
              fd_ext_rsp_load_to_arg(fd, (int)gi, eoff);
              gi++;
            }
          }
        } else {
          size_t nq = (size_t)(info.stack_size / 8u);
          for (size_t q = 0u; q < nq; q++) {
            fd_ext_rsp_load_to_arg(fd, FREG_RAX, toff + (int32_t)(8u * q));
            fd_disp(fd, TPL_MOV_RAX_RSP_DISP_STORE,
                    (int32_t)(stack_off + 8u * q));
          }
          stack_off += (size_t)info.stack_size;
        }
      }
    } else if (pt == LIR_T_F64) {
      if (xi < 8u) {
        load(ctx, k, FREG_RAX);
        fd_plain(fd, k_fp_arg_set[xi]);
        xi++;
      } else {
        load(ctx, k, FREG_RAX);
        fd_disp(fd, TPL_MOV_RAX_RSP_DISP_STORE, (int32_t)stack_off);
        stack_off += 8u;
      }
    } else if (gi < 6u) {
      load(ctx, k, (int)gi);
      gi++;
    } else {
      load(ctx, k, FREG_RAX);
      fd_disp(fd, TPL_MOV_RAX_RSP_DISP_STORE, (int32_t)stack_off);
      stack_off += 8u;
    }
    lang_ext_abi_info_free(&info);
  }
  char name[160];
  fn_symbol_name(mod, fi, name, sizeof(name));
  fd_emit_call(fd, name);
  if (ret_agg) {
    if (ret_info.x64_kind == EXT_X64_REG) {
      size_t rg = 0u, rx = 0u;
      for (uint8_t e = 0u; e < ret_info.eb_count; e++) {
        if (ret_info.eb[e] == (uint8_t)EXT_EB_INT) {
          fd_disp(fd,
                  rg == 0u ? TPL_MOV_RAX_RSP_DISP_STORE
                           : TPL_MOV_RDX_RSP_DISP_STORE,
                  (int32_t)(rtemp + 8u * e));
          rg++;
        }
      }
      for (uint8_t e = 0u; e < ret_info.eb_count; e++) {
        if (ret_info.eb[e] == (uint8_t)EXT_EB_SSE) {
          fd_plain(fd, rx == 0u ? TPL_MOVQ_RAX_XMM0 : TPL_MOVQ_RAX_XMM1);
          fd_disp(fd, TPL_MOV_RAX_RSP_DISP_STORE, (int32_t)(rtemp + 8u * e));
          rx++;
        }
      }
    }
    fd_ext_copy_in(fd, &ret_info, (int32_t)rtemp, (int32_t)nbase);
  } else if (callee->ret_type == LIR_T_F64) {
    fd_plain(fd, TPL_MOVQ_RAX_XMM0);
  }
  fd_imm32(fd, TPL_ADD_RSP_IMM32, (uint32_t)scratch);
  lang_ext_abi_info_free(&ret_info);
}

static void emit_user_call(EmitCtx *g, const LangIrInstr *in, size_t d) {
  Fd *fd = g->fd;
  const LangIrFunction *callee = &g->mod->funcs[in->a];
  size_t n = callee->n_params;
  size_t base = d - n;
  if (x64_ext_call_needs_marshal_fast(g->mod, callee)) {
    ExtFastCallCtx xc;
    xc.g = g;
    xc.callee = callee;
    xc.base = base;
    fd_ext_call_core(g, g->mod, in->a, n, &xc, fd_load_frame_arg);
    return;
  }
  size_t gi = 0;
  size_t xi = 0;
  size_t spill = 0;
  int saved_call_args = g->in_call_args;
  g->in_call_args = 1;
  for (size_t k = 0; k < n; k++) {
    uint32_t pt = callee->param_types[k];
    if (pt == LIR_T_F64) {
      if (xi < 8u) {
        emit_load_slot(g, base + k, TPL_MOV_RBP_TO_RAX);
        fd_plain(fd, k_fp_arg_set[xi]);
        xi++;
      } else {
        emit_load_slot(g, base + k, TPL_MOV_RBP_TO_RAX);
        fd_disp(fd, TPL_MOV_RAX_TO_RBP, fn_out_off(g, spill));
        spill++;
      }
    } else {
      if (gi < 6u) {
        emit_load_slot(g, base + k, k_arg_load[gi]);
        gi++;
      } else {
        emit_load_slot(g, base + k, TPL_MOV_RBP_TO_RAX);
        fd_disp(fd, TPL_MOV_RAX_TO_RBP, fn_out_off(g, spill));
        spill++;
      }
    }
  }
  cache_prepare_call(g, base);
  g->in_call_args = saved_call_args;
  char name[160];
  fn_symbol_name(g->mod, in->a, name, sizeof(name));
  fd_emit_call(fd, name);
  if (callee->ret_type != LIR_T_VOID && callee->ret_type == LIR_T_F64) {
    fd_plain(fd, TPL_MOVQ_RAX_XMM0);
  }
}

static void emit_indirect_call(EmitCtx *g, const LangIrInstr *in, size_t d) {
  Fd *fd = g->fd;
  const LangIrType *ft = &g->mod->types[in->a];
  size_t n = (size_t)in->b;
  size_t base = d - (n + 1u);
  size_t gi = 0;
  size_t xi = 0;
  size_t spill = 0;
  int saved_call_args = g->in_call_args;
  g->in_call_args = 1;
  for (size_t k = 0; k < n; k++) {
    uint32_t pt = ft->fn_params[k];
    if (pt == LIR_T_F64) {
      if (xi < 8u) {
        emit_load_slot(g, base + 1u + k, TPL_MOV_RBP_TO_RAX);
        fd_plain(fd, k_fp_arg_set[xi]);
        xi++;
      } else {
        emit_load_slot(g, base + 1u + k, TPL_MOV_RBP_TO_RAX);
        fd_disp(fd, TPL_MOV_RAX_TO_RBP, fn_out_off(g, spill));
        spill++;
      }
    } else {
      if (gi < 6u) {
        emit_load_slot(g, base + 1u + k, k_arg_load[gi]);
        gi++;
      } else {
        emit_load_slot(g, base + 1u + k, TPL_MOV_RBP_TO_RAX);
        fd_disp(fd, TPL_MOV_RAX_TO_RBP, fn_out_off(g, spill));
        spill++;
      }
    }
  }
  /* Load the indirect target after argument setup so RAX/R11 clobbers from
   * argument loading cannot lose it. */
  emit_load_slot_rax(g, base);
  fd_plain(fd, TPL_MOV_R11_RAX);
  cache_prepare_call(g, base);
  g->in_call_args = saved_call_args;
  fd_plain(fd, TPL_CALL_R11);
  if (ft->fn_ret != LIR_T_VOID && ft->fn_ret == LIR_T_F64) {
    fd_plain(fd, TPL_MOVQ_RAX_XMM0);
  }
}

static void emit_test_branch(EmitCtx *g, int is_rdx, int jz, size_t label) {
  FastTpl tpl;
  if (is_rdx) {
    tpl = jz ? TPL_TEST_RDX_RDX_JE_REL32 : TPL_TEST_RDX_RDX_JNE_REL32;
  } else {
    tpl = jz ? TPL_TEST_RAX_RAX_JE_REL32 : TPL_TEST_RAX_RAX_JNE_REL32;
  }
  size_t start = fd_emit_raw(g->fd, tpl, 0);
  fd_add_fixup(g->fd, FIX_LABEL,
               start + (size_t)k_templates[(size_t)tpl].patch_off[0], label,
               0);
}

static void emit_write_fd_literal(EmitCtx *g, size_t base, size_t lit_off,
                                  size_t len, int fdno) {
  Fd *fd = g->fd;
  cache_prepare_call(g, base);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, lit_off);
  fd_imm64(fd, TPL_MOV_IMM64_RDX, (uint64_t)len);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, (uint64_t)(uint32_t)fdno);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
}

static void emit_write_fd_str(EmitCtx *g, size_t slot, int fdno) {
  Fd *fd = g->fd;
  emit_load_slot(g, slot, TPL_MOV_RBP_TO_RAX);
  /* The operand slot is consumed; flush live cached slots below it and
   * clear any cache metadata before clobbering RAX. */
  cache_prepare_call(g, slot);
  fd_plain(fd, TPL_MOV_RAX_DISP8_8_TO_RDX);
  fd_plain(fd, TPL_MOV_RAX_MEM_TO_RSI);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, (uint64_t)(uint32_t)fdno);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
}

static void emit_builtin_call(EmitCtx *g, const LangIrInstr *in, size_t d) {
  Fd *fd = g->fd;
  unsigned b = in->a;
  size_t argc = (size_t)in->b;
  size_t base = d - argc;
  switch (b) {
    case LIR_B_PRINT_STR:
      emit_write_fd_str(g, base, 1);
      break;
    case LIR_B_PRINT_I32:
      emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
      cache_prepare_call(g, base);
      fd_emit_call(fd, fd->shared_runtime ? "lang_rt_print_i32"
                                         : "__lang_rt_print_i32");
      break;
    case LIR_B_PRINT_I64:
      emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
      cache_prepare_call(g, base);
      fd_emit_call(fd, fd->shared_runtime ? "lang_rt_print_i64"
                                         : "__lang_rt_print_i64");
      break;
    case LIR_B_PRINT_U32:
      emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
      cache_prepare_call(g, base);
      fd_emit_call(fd, fd->shared_runtime ? "lang_rt_print_u32"
                                         : "__lang_rt_print_u32");
      break;
    case LIR_B_PRINT_U64:
      emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
      cache_prepare_call(g, base);
      fd_emit_call(fd, fd->shared_runtime ? "lang_rt_print_u64"
                                         : "__lang_rt_print_u64");
      break;
    case LIR_B_PRINT_BOOL:
      emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
      cache_prepare_call(g, base);
      fd_emit_call(fd, fd->shared_runtime ? "lang_rt_print_bool"
                                         : "__lang_rt_print_bool");
      break;
    case LIR_B_PRINT_NL:
      emit_write_fd_literal(g, d, fd->off_nl, fd->len_nl, 1);
      break;
    case LIR_B_EPRINT_STR:
      emit_write_fd_str(g, base, 2);
      break;
    case LIR_B_EPRINT_NL:
      emit_write_fd_literal(g, d, fd->off_nl, fd->len_nl, 2);
      break;
    case LIR_B_ASSERT:
      if (fd_proof_elide(g, in, LANG_IR_PROOF_ASSERT_TRUE)) {
        break;
      }
      if (fd->shared_runtime) {
        emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
        cache_prepare_call(g, base);
        fd_emit_call(fd, "lang_rt_assert");
      } else {
        emit_load_slot(g, base, TPL_MOV_RBP_TO_RAX);
        cache_prepare_call(g, base);
        emit_test_branch(g, 0, 1, fd->lbl_trap_assert);
      }
      break;
    case LIR_B_CONTRACT:
      if (fd_proof_elide(g, in, LANG_IR_PROOF_CONTRACT_TRUE)) {
        break;
      }
      emit_load_slot(g, base, TPL_MOV_RBP_TO_RAX);
      cache_prepare_call(g, base);
      emit_test_branch(g, 0, 1, fd->lbl_trap_contract);
      break;
    case LIR_B_STR_LEN:
      if (fd->shared_runtime) {
        emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
        cache_prepare_call(g, base);
        fd_plain(fd, TPL_MOV_RDI_MEM_TO_R8);
        fd_plain(fd, TPL_MOV_RDI_DISP8_8_TO_RAX);
        fd_plain(fd, TPL_MOV_RSI_RAX);
        fd_plain(fd, TPL_MOV_RDI_R8);
        fd_emit_call(fd, "lang_rt_str_len");
        fd_plain(fd, TPL_MOV_EAX_EAX);
      } else {
        emit_load_slot(g, base, TPL_MOV_RBP_TO_RAX);
        fd_plain(fd, TPL_MOV_RAX_DISP8_8_TO_RAX);
        fd_plain(fd, TPL_MOV_EAX_EAX);
      }
      break;
    case LIR_B_STR_CONCAT:
      emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
      emit_load_slot(g, base + 1u, TPL_MOV_RBP_TO_RSI);
      cache_prepare_call(g, base);
      fd_emit_call(fd, "__lang_rt_str_concat");
      break;
    default: {
      const char *sym = lang_ir_os_builtin_symbol(b);
      if (sym != NULL) {
        if (argc > 0u) {
          emit_load_slot(g, base, TPL_MOV_RBP_TO_RDI);
        }
        if (argc > 1u) {
          emit_load_slot(g, base + 1u, TPL_MOV_RBP_TO_RSI);
        }
        cache_prepare_call(g, base);
        fd_emit_call(fd, sym);
        break;
      }
      fd_fail(fd, "unsupported builtin in fast dev x64 backend");
      break;
    }
  }
}

static void fd_free_vars(DwarfVarInfo *vars, size_t n) {
  if (vars == NULL) {
    return;
  }
  for (size_t i = 0u; i < n; i++) {
    free(vars[i].loc_ranges);
    vars[i].loc_ranges = NULL;
    vars[i].n_loc_ranges = 0u;
  }
  free(vars);
}

static int fd_copy_vars(const DwarfVarInfo *src, size_t n, uint64_t add,
                        DwarfVarInfo **out) {
  *out = NULL;
  if (n == 0u || src == NULL) {
    return 0;
  }
  DwarfVarInfo *dst = (DwarfVarInfo *)calloc(n, sizeof(DwarfVarInfo));
  if (dst == NULL) {
    return -1;
  }
  for (size_t i = 0u; i < n; i++) {
    dst[i] = src[i];
    dst[i].loc_ranges = NULL;
    dst[i].n_loc_ranges = 0u;
    if (src[i].loc_low != 0u || src[i].loc_high != 0u) {
      if (src[i].loc_low > UINT64_MAX - add ||
          src[i].loc_high > UINT64_MAX - add) {
        fd_free_vars(dst, n);
        return -1;
      }
      dst[i].loc_low = src[i].loc_low + add;
      dst[i].loc_high = src[i].loc_high + add;
    }
    if (src[i].n_loc_ranges > 0u && src[i].loc_ranges != NULL) {
      DwarfLocRange *ranges = (DwarfLocRange *)calloc(
          src[i].n_loc_ranges, sizeof(DwarfLocRange));
      if (ranges == NULL) {
        fd_free_vars(dst, n);
        return -1;
      }
      for (size_t r = 0u; r < src[i].n_loc_ranges; r++) {
        const DwarfLocRange *sr = &src[i].loc_ranges[r];
        if (sr->low_pc > UINT64_MAX - add ||
            sr->high_pc > UINT64_MAX - add) {
          free(ranges);
          fd_free_vars(dst, n);
          return -1;
        }
        ranges[r] = *sr;
        ranges[r].low_pc = sr->low_pc + add;
        ranges[r].high_pc = sr->high_pc + add;
      }
      dst[i].loc_ranges = ranges;
      dst[i].n_loc_ranges = src[i].n_loc_ranges;
    }
  }
  *out = dst;
  return 0;
}

static void fd_free_lex_blocks(DwarfLexBlock *blocks, size_t n) {
  if (blocks == NULL) {
    return;
  }
  for (size_t i = 0u; i < n; i++) {
    fd_free_vars(blocks[i].vars, blocks[i].n_vars);
    fd_free_lex_blocks(blocks[i].children, blocks[i].n_children);
  }
  free(blocks);
}

static int fd_clone_lex_blocks(const DwarfLexBlock *src, size_t n,
                               uint64_t add, DwarfLexBlock **out) {
  *out = NULL;
  if (n == 0u || src == NULL) {
    return 0;
  }
  DwarfLexBlock *dst = (DwarfLexBlock *)calloc(n, sizeof(DwarfLexBlock));
  if (dst == NULL) {
    return -1;
  }
  for (size_t i = 0u; i < n; i++) {
    if (src[i].low_pc > UINT64_MAX - add ||
        src[i].high_pc > UINT64_MAX - add) {
      fd_free_lex_blocks(dst, n);
      return -1;
    }
    dst[i].low_pc = src[i].low_pc + add;
    dst[i].high_pc = src[i].high_pc + add;
    if (src[i].n_vars > 0u && src[i].vars != NULL) {
      if (fd_copy_vars(src[i].vars, src[i].n_vars, add,
                       &dst[i].vars) != 0) {
        fd_free_lex_blocks(dst, n);
        return -1;
      }
      dst[i].n_vars = src[i].n_vars;
    }
    if (src[i].n_children > 0u && src[i].children != NULL) {
      if (fd_clone_lex_blocks(src[i].children, src[i].n_children, add,
                              &dst[i].children) != 0) {
        fd_free_lex_blocks(dst, n);
        return -1;
      }
      dst[i].n_children = src[i].n_children;
    }
  }
  *out = dst;
  return 0;
}

static void fd_shift_ranges(DwarfVarInfo *vars, size_t n, size_t off,
                            size_t len) {
  if (vars == NULL) {
    return;
  }
  for (size_t i = 0u; i < n; i++) {
    if (vars[i].n_loc_ranges > 0u && vars[i].loc_ranges != NULL) {
      DwarfLocRange *ranges = vars[i].loc_ranges;
      for (size_t r = 0u; r < vars[i].n_loc_ranges; r++) {
        if (ranges[r].low_pc >= off) {
          ranges[r].low_pc += len;
        }
        if (ranges[r].high_pc >= off) {
          ranges[r].high_pc += len;
        }
      }
    }
    if (vars[i].loc_low >= off) {
      vars[i].loc_low += len;
    }
    if (vars[i].loc_high >= off) {
      vars[i].loc_high += len;
    }
  }
}

static void fd_shift_lex_blocks(DwarfLexBlock *blocks, size_t n, size_t off,
                                size_t len) {
  for (size_t i = 0u; i < n; i++) {
    if (blocks[i].low_pc >= off) {
      blocks[i].low_pc += len;
    }
    if (blocks[i].high_pc >= off) {
      blocks[i].high_pc += len;
    }
    fd_shift_ranges(blocks[i].vars, blocks[i].n_vars, off, len);
    fd_shift_lex_blocks(blocks[i].children, blocks[i].n_children, off, len);
  }
}

static DwarfTypeKind fd_ir_type_kind(LangIrTypeKind k) {
  switch (k) {
  case LIR_T_VOID: return DWARF_TYPE_VOID;
  case LIR_T_BOOL: return DWARF_TYPE_BOOL;
  case LIR_T_I32: return DWARF_TYPE_I32;
  case LIR_T_I64: return DWARF_TYPE_I64;
  case LIR_T_U32: return DWARF_TYPE_U32;
  case LIR_T_U64: return DWARF_TYPE_U64;
  case LIR_T_F64: return DWARF_TYPE_F64;
  case LIR_T_STR: return DWARF_TYPE_STR;
  case LIR_T_ARRAY: return DWARF_TYPE_ARRAY;
  case LIR_T_STRUCT: return DWARF_TYPE_STRUCT;
  case LIR_T_ENUM: return DWARF_TYPE_ENUM;
  default: return DWARF_TYPE_OPAQUE;
  }
}

static void fd_init_type_pool(Fd *fd, const LangIrModule *mod) {
  if (mod == NULL || mod->n_types == 0u) {
    return;
  }
  if (dwarf_type_pool_new == NULL || dwarf_type_pool_free == NULL ||
      dwarf_type_pool_alloc == NULL || dwarf_type_pool_set_pointer == NULL ||
      dwarf_type_pool_set_array == NULL ||
      dwarf_type_pool_set_fields == NULL ||
      dwarf_type_pool_set_enum == NULL || dwarf_type_pool_set_size == NULL ||
      dwarf_type_pool_add_int == NULL) {
    return;
  }
  size_t n = mod->n_types;
  uint32_t *map = (uint32_t *)FD_CALLOC(n, sizeof(uint32_t));
  uint32_t *desc = (uint32_t *)FD_CALLOC(n, sizeof(uint32_t));
  uint32_t *aux = (uint32_t *)FD_CALLOC(n, sizeof(uint32_t));
  DwarfTypePool *pool = dwarf_type_pool_new();
  if (map == NULL || desc == NULL || aux == NULL || pool == NULL) {
    free(map);
    free(desc);
    free(aux);
    if (pool != NULL) dwarf_type_pool_free(pool);
    fd_fail(fd, "out of memory building DWARF type pool");
    return;
  }
  uint32_t char_idx = 0u;
  int failed = 0;
  for (size_t i = 0u; i < n && !failed; i++) {
    const LangIrType *t = &mod->types[i];
    if (t->kind == LIR_T_VOID) {
      continue;
    }
    if (t->kind == LIR_T_STR) {
      if (char_idx == 0u) {
        char_idx = dwarf_type_pool_alloc(pool, DWARF_TYPE_CHAR, "char");
        if (char_idx == 0u) { failed = 1; break; }
      }
      uint32_t data_ptr =
          dwarf_type_pool_alloc(pool, DWARF_TYPE_POINTER, NULL);
      uint32_t sdesc = dwarf_type_pool_alloc(pool, DWARF_TYPE_STRUCT, "str");
      uint32_t vptr = dwarf_type_pool_alloc(pool, DWARF_TYPE_POINTER, NULL);
      if (data_ptr == 0u || sdesc == 0u || vptr == 0u ||
          dwarf_type_pool_set_pointer(pool, data_ptr, char_idx) != 0) {
        failed = 1;
        break;
      }
      desc[i] = sdesc;
      aux[i] = data_ptr;
      map[i] = vptr;
      continue;
    }
    if (t->kind == LIR_T_ARRAY || t->kind == LIR_T_STRUCT ||
        t->kind == LIR_T_ENUM) {
      uint32_t d = dwarf_type_pool_alloc(pool, fd_ir_type_kind(t->kind),
                                         t->name);
      uint32_t vptr = dwarf_type_pool_alloc(pool, DWARF_TYPE_POINTER, NULL);
      if (d == 0u || vptr == 0u) {
        failed = 1;
        break;
      }
      desc[i] = d;
      map[i] = vptr;
      continue;
    }
    uint32_t idx = dwarf_type_pool_alloc(pool, fd_ir_type_kind(t->kind),
                                         NULL);
    if (idx == 0u) {
      failed = 1;
      break;
    }
    map[i] = idx;
  }
  for (size_t i = 0u; i < n && !failed; i++) {
    const LangIrType *t = &mod->types[i];
    if (t->kind == LIR_T_STR) {
      if (LIR_T_U64 >= n || map[LIR_T_U64] == 0u) {
        failed = 1;
        break;
      }
      DwarfFieldInfo fields[2];
      memset(fields, 0, sizeof(fields));
      fields[0].name = "data";
      fields[0].type = aux[i];
      fields[0].byte_offset = 0u;
      fields[1].name = "len";
      fields[1].type = map[LIR_T_U64];
      fields[1].byte_offset = 8u;
      if (dwarf_type_pool_set_fields(pool, desc[i], fields, 2u) != 0 ||
          dwarf_type_pool_set_pointer(pool, map[i], desc[i]) != 0) {
        failed = 1;
      }
      continue;
    }
    if (t->kind == LIR_T_ARRAY) {
      uint32_t elem_dbg = t->elem < n ? map[t->elem] : 0u;
      if (elem_dbg == 0u) {
        failed = 1;
        continue;
      }
      if (t->compact_elem_width != 0u && t->elem < n) {
        uint32_t ek = (uint32_t)mod->types[t->elem].kind;
        if (ek == (uint32_t)LIR_T_I32) {
          elem_dbg = dwarf_type_pool_add_int(pool, t->compact_elem_width, 1);
        } else if (ek == (uint32_t)LIR_T_U32 || ek == (uint32_t)LIR_T_ENUM) {
          elem_dbg = dwarf_type_pool_add_int(pool, t->compact_elem_width, 0);
        }
        if (elem_dbg == 0u) {
          failed = 1;
          continue;
        }
      }
      if (dwarf_type_pool_set_array(pool, desc[i], elem_dbg, t->len) != 0 ||
          dwarf_type_pool_set_pointer(pool, map[i], desc[i]) != 0) {
        failed = 1;
        continue;
      }
      if (t->compact_elem_width != 0u) {
        uint64_t bytes = t->len > 0
                             ? (uint64_t)t->compact_elem_width *
                                   (uint64_t)t->len
                             : (uint64_t)t->compact_elem_width;
        if (dwarf_type_pool_set_size(pool, desc[i], bytes) != 0) {
          failed = 1;
        }
      }
      continue;
    }
    if (t->kind == LIR_T_STRUCT) {
      DwarfFieldInfo *fields = NULL;
      if (t->n_fields > 0u) {
        if (t->fields == NULL) { failed = 1; break; }
        fields = (DwarfFieldInfo *)FD_CALLOC(t->n_fields,
                                             sizeof(DwarfFieldInfo));
        if (fields == NULL) { failed = 1; break; }
        for (uint32_t k = 0u; k < t->n_fields; k++) {
          uint32_t ft = t->fields[k].type;
          if (ft >= n || map[ft] == 0u) {
            failed = 1;
            break;
          }
          uint32_t dbg_ft = map[ft];
          if (t->fields[k].compact_width != 0u) {
            uint32_t fk = (uint32_t)mod->types[ft].kind;
            if (fk == (uint32_t)LIR_T_I32) {
              dbg_ft = dwarf_type_pool_add_int(
                  pool, t->fields[k].compact_width, 1);
            } else if (fk == (uint32_t)LIR_T_U32 ||
                       fk == (uint32_t)LIR_T_ENUM) {
              dbg_ft = dwarf_type_pool_add_int(
                  pool, t->fields[k].compact_width, 0);
            }
            if (dbg_ft == 0u) {
              failed = 1;
              break;
            }
          }
          fields[k].name = t->fields[k].name;
          fields[k].type = dbg_ft;
          fields[k].byte_offset =
              lang_ir_native_field(mod, (uint32_t)i, k).offset;
        }
      }
      if (!failed &&
          (dwarf_type_pool_set_fields(pool, desc[i], fields, t->n_fields) != 0 ||
           dwarf_type_pool_set_size(
               pool, desc[i],
               t->n_fields > 0u
                   ? 8u * lang_ir_native_struct_words(mod, (uint32_t)i)
                   : 8u) != 0 ||
           dwarf_type_pool_set_pointer(pool, map[i], desc[i]) != 0)) {
        failed = 1;
      }
      free(fields);
      continue;
    }
    if (t->kind == LIR_T_ENUM) {
      if (LIR_T_I64 >= n || map[LIR_T_I64] == 0u) {
        failed = 1;
        break;
      }
      DwarfEnumValueInfo *vals = NULL;
      if (t->n_variants > 0u) {
        if (t->variants == NULL) { failed = 1; break; }
        vals = (DwarfEnumValueInfo *)FD_CALLOC(t->n_variants,
                                               sizeof(DwarfEnumValueInfo));
        if (vals == NULL) { failed = 1; break; }
        for (uint32_t k = 0u; k < t->n_variants; k++) {
          vals[k].name = t->variants[k].name;
          vals[k].value = (int64_t)k;
        }
      }
      if (!failed &&
          (dwarf_type_pool_set_enum(pool, desc[i], map[LIR_T_I64], vals,
                                    t->n_variants) != 0 ||
           dwarf_type_pool_set_pointer(pool, map[i], desc[i]) != 0)) {
        failed = 1;
      }
      free(vals);
      continue;
    }
  }
  free(desc);
  free(aux);
  if (failed) {
    free(map);
    dwarf_type_pool_free(pool);
    fd_fail(fd, "failed to build DWARF type pool");
    return;
  }
  fd->type_pool = pool;
  fd->type_map = map;
  fd->n_type_map = n;
}

static DwarfType fd_dwarf_type_for_ir(const Fd *fd, const LangIrModule *mod,
                                      uint32_t type) {
  DwarfType dt;
  memset(&dt, 0, sizeof(dt));
  dt.kind = DWARF_TYPE_NONE;
  if (mod == NULL || type == LANG_IR_NO_INDEX || (size_t)type >= mod->n_types) {
    return dt;
  }
  if (fd != NULL && fd->type_map != NULL && (size_t)type < fd->n_type_map &&
      fd->type_map[type] != 0u && mod->types[type].kind != LIR_T_VOID) {
    dt.type_index = fd->type_map[type];
  }
  switch (mod->types[type].kind) {
  case LIR_T_VOID: dt.kind = DWARF_TYPE_VOID; break;
  case LIR_T_BOOL: dt.kind = DWARF_TYPE_BOOL; break;
  case LIR_T_I32: dt.kind = DWARF_TYPE_I32; break;
  case LIR_T_I64: dt.kind = DWARF_TYPE_I64; break;
  case LIR_T_U32: dt.kind = DWARF_TYPE_U32; break;
  case LIR_T_U64: dt.kind = DWARF_TYPE_U64; break;
  case LIR_T_F64: dt.kind = DWARF_TYPE_F64; break;
  case LIR_T_STR: dt.kind = DWARF_TYPE_STR; break;
  case LIR_T_ARRAY: dt.kind = DWARF_TYPE_ARRAY; break;
  case LIR_T_STRUCT:
    dt.kind = DWARF_TYPE_STRUCT;
    dt.name = mod->types[type].name;
    break;
  case LIR_T_ENUM:
    dt.kind = DWARF_TYPE_ENUM;
    dt.name = mod->types[type].name;
    break;
  default: dt.kind = DWARF_TYPE_OPAQUE; break;
  }
  return dt;
}

static uint32_t fd_local_decl_line(const LangIrFunction *fn, uint32_t idx,
                                   uint32_t fallback) {
  for (size_t i = 0u; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if ((in->op == LIR_LOAD_LOCAL || in->op == LIR_STORE_LOCAL) &&
        in->a == idx && in->line != 0u) {
      return in->line;
    }
  }
  return fallback;
}

static const char *fd_local_name(const LangIrFunction *fn, size_t k) {
  if (fn->locals != NULL && k < fn->n_locals) {
    return fn->locals[k].name;
  }
  return NULL;
}

static uint32_t fd_pin_dwarf_reg(unsigned char pin) {
  switch (pin) {
  case 1u: return 3u;  /* RBX */
  case 2u: return 12u; /* R12 */
  case 3u: return 13u; /* R13 */
  case FD_PIN_R10: return 10u;
  case FD_PIN_R11: return 11u;
  default: return 0u;
  }
}

static void fd_build_vars(Fd *fd, const LangIrModule *mod,
                          const LangIrFunction *fn,
                          const unsigned char *pins, uint32_t decl_line,
                          DwarfVarInfo **out_params, size_t *out_nparams,
                          DwarfVarInfo **out_locals, size_t *out_nlocals) {
  *out_params = NULL;
  *out_nparams = 0u;
  *out_locals = NULL;
  *out_nlocals = 0u;
  size_t np = fn->n_params;
  size_t start = fn->n_params;
  size_t nl = fn->n_locals > start ? fn->n_locals - start : 0u;
  if (np > 0u) {
    DwarfVarInfo *vars =
        (DwarfVarInfo *)FD_CALLOC(np, sizeof(DwarfVarInfo));
    if (vars == NULL) {
      fd_fail(fd, "out of memory recording debug variables");
      return;
    }
    for (size_t k = 0u; k < np; k++) {
      vars[k].name = fd_local_name(fn, k);
      vars[k].decl_line = decl_line;
      if (k < fn->n_locals) {
        vars[k].type = fd_dwarf_type_for_ir(
            fd, mod, fn->locals != NULL
                         ? fn->locals[k].type
                         : (fn->param_types != NULL ? fn->param_types[k]
                                                    : LANG_IR_NO_INDEX));
      } else if (fn->param_types != NULL) {
        vars[k].type = fd_dwarf_type_for_ir(fd, mod, fn->param_types[k]);
      } else {
        vars[k].type = fd_dwarf_type_for_ir(fd, mod, LANG_IR_NO_INDEX);
      }
      unsigned char pin = (k < fn->n_locals && pins != NULL) ? pins[k] : 0u;
      if (pin != FD_PIN_NONE) {
        vars[k].loc.kind = DWARF_LOC_REG;
        vars[k].loc.reg = fd_pin_dwarf_reg(pin);
      } else if (k < fn->n_locals) {
        vars[k].loc.kind = DWARF_LOC_FBREG;
        vars[k].loc.offset =
            -(int64_t)(8u * (k + 1u)) - (int64_t)16u;
      }
    }
    *out_params = vars;
    *out_nparams = np;
  }
  if (nl > 0u) {
    DwarfVarInfo *vars =
        (DwarfVarInfo *)FD_CALLOC(nl, sizeof(DwarfVarInfo));
    if (vars == NULL) {
      free(*out_params);
      *out_params = NULL;
      *out_nparams = 0u;
      fd_fail(fd, "out of memory recording debug variables");
      return;
    }
    for (size_t j = 0u; j < nl; j++) {
      size_t idx = start + j;
      vars[j].name = fd_local_name(fn, idx);
      vars[j].type = fd_dwarf_type_for_ir(
          fd, mod,
          fn->locals != NULL ? fn->locals[idx].type : LANG_IR_NO_INDEX);
      vars[j].decl_line =
          fd_local_decl_line(fn, (uint32_t)idx, decl_line);
      unsigned char pin = (pins != NULL) ? pins[idx] : 0u;
      if (pin != FD_PIN_NONE) {
        vars[j].loc.kind = DWARF_LOC_REG;
        vars[j].loc.reg = fd_pin_dwarf_reg(pin);
      } else {
        vars[j].loc.kind = DWARF_LOC_FBREG;
        vars[j].loc.offset =
            -(int64_t)(8u * (idx + 1u)) - (int64_t)16u;
      }
    }
    *out_locals = vars;
    *out_nlocals = nl;
  }
}

static int fd_build_lex_blocks(const LangIrFunction *fn,
                               const DwarfVarInfo *locals, size_t n_locals,
                               size_t low_off, size_t high_off,
                               const size_t *local_low,
                               const size_t *local_high,
                               DwarfLexBlock **out_blocks, size_t *out_n) {
  *out_blocks = NULL;
  *out_n = 0u;
  if (n_locals == 0u || locals == NULL || high_off <= low_off) {
    return 0;
  }
  size_t *lo = (size_t *)calloc(n_locals, sizeof(size_t));
  size_t *hi = (size_t *)calloc(n_locals, sizeof(size_t));
  size_t *suf_lo = (size_t *)calloc(n_locals, sizeof(size_t));
  size_t *suf_hi = (size_t *)calloc(n_locals, sizeof(size_t));
  if (lo == NULL || hi == NULL || suf_lo == NULL || suf_hi == NULL) {
    free(lo);
    free(hi);
    free(suf_lo);
    free(suf_hi);
    return -1;
  }
  for (size_t j = 0u; j < n_locals; j++) {
    size_t idx = fn->n_params + j;
    size_t l = (local_low != NULL && idx < fn->n_locals)
                   ? local_low[idx]
                   : SIZE_MAX;
    size_t h = (local_high != NULL && idx < fn->n_locals)
                   ? local_high[idx]
                   : 0u;
    if (l == SIZE_MAX || h == 0u || h <= l || l < low_off || h > high_off) {
      l = low_off;
      h = high_off;
    }
    lo[j] = l;
    hi[j] = h;
  }
  suf_lo[n_locals - 1u] = lo[n_locals - 1u];
  suf_hi[n_locals - 1u] = hi[n_locals - 1u];
  for (size_t j = n_locals - 1u; j > 0u; j--) {
    size_t k = j - 1u;
    suf_lo[k] = lo[k] < suf_lo[j] ? lo[k] : suf_lo[j];
    suf_hi[k] = hi[k] > suf_hi[j] ? hi[k] : suf_hi[j];
  }
  DwarfLexBlock *child = NULL;
  size_t j = n_locals;
  while (j > 0u) {
    size_t first = j - 1u;
    while (first > 0u && suf_lo[first - 1u] == suf_lo[first] &&
           suf_hi[first - 1u] == suf_hi[first]) {
      first--;
    }
    size_t nv = j - first;
    DwarfLexBlock *node =
        (DwarfLexBlock *)calloc(1u, sizeof(DwarfLexBlock));
    DwarfVarInfo *vars = NULL;
    if (node == NULL ||
        fd_copy_vars(&locals[first], nv, 0u, &vars) != 0) {
      free(node);
      fd_free_lex_blocks(child, 1u);
      free(lo);
      free(hi);
      free(suf_lo);
      free(suf_hi);
      return -1;
    }
    node->vars = vars;
    node->n_vars = nv;
    node->low_pc = suf_lo[first];
    node->high_pc = suf_hi[first];
    if (child != NULL) {
      node->children = child;
      node->n_children = 1u;
    }
    child = node;
    j = first;
  }
  free(lo);
  free(hi);
  free(suf_lo);
  free(suf_hi);
  *out_blocks = child;
  *out_n = 1u;
  return 0;
}

static uint32_t fn_decl_line(const LangIrFunction *fn) {
  if (fn == NULL) {
    return 1u;
  }
  if (fn->decl_line != 0u) {
    return fn->decl_line;
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    if (fn->instrs[i].line != 0u) {
      return fn->instrs[i].line;
    }
  }
  return 1u;
}

static void fd_add_dfunc(Fd *fd, const char *name, size_t low_off,
                         size_t high_off, uint32_t decl_line,
                         size_t body_off, DwarfType ret_type,
                         const DwarfVarInfo *params, size_t n_params,
                         const DwarfVarInfo *locals, size_t n_locals,
                         const DwarfLexBlock *blocks, size_t n_blocks,
                         const uint32_t *saved_regs,
                         const uint64_t *saved_factored, size_t n_saved) {
  if (fd->failed || high_off <= low_off) {
    return;
  }
  if (fd->n_dfuncs == fd->cap_dfuncs) {
    size_t ncap = fd->cap_dfuncs == 0 ? 16u : fd->cap_dfuncs * 2u;
    FdFunc *grown =
        (FdFunc *)FD_REALLOC(fd->dfuncs, ncap * sizeof(FdFunc));
    if (grown == NULL) {
      fd_fail(fd, "out of memory recording debug functions");
      return;
    }
    fd->dfuncs = grown;
    fd->cap_dfuncs = ncap;
  }
  const char *src = (name != NULL && name[0] != '\0') ? name : "?";
  size_t n = strlen(src);
  char *copy = (char *)FD_MALLOC(n + 1u);
  if (copy == NULL) {
    fd_fail(fd, "out of memory recording debug functions");
    return;
  }
  memcpy(copy, src, n + 1u);
  DwarfVarInfo *pcopy = NULL;
  DwarfVarInfo *lcopy = NULL;
  if (n_params > 0u && params != NULL) {
    if (fd_copy_vars(params, n_params, 0u, &pcopy) != 0) {
      free(copy);
      fd_fail(fd, "out of memory recording debug functions");
      return;
    }
  } else {
    n_params = 0u;
  }
  if (n_locals > 0u && locals != NULL) {
    if (fd_copy_vars(locals, n_locals, 0u, &lcopy) != 0) {
      free(copy);
      fd_free_vars(pcopy, n_params);
      fd_fail(fd, "out of memory recording debug functions");
      return;
    }
  } else {
    n_locals = 0u;
  }
  DwarfLexBlock *bcopy = NULL;
  if (fd_clone_lex_blocks(blocks, n_blocks, 0u, &bcopy) != 0) {
    free(copy);
    fd_free_vars(pcopy, n_params);
    fd_free_vars(lcopy, n_locals);
    fd_fail(fd, "out of memory recording debug lexical blocks");
    return;
  }
  if (blocks == NULL) {
    n_blocks = 0u;
  }
  FdFunc *df = &fd->dfuncs[fd->n_dfuncs++];
  memset(df, 0, sizeof(*df));
  df->name = copy;
  df->low_off = low_off;
  df->high_off = high_off;
  df->body_off = body_off;
  df->decl_line = decl_line == 0u ? 1u : decl_line;
  df->ret_type = ret_type;
  df->params = pcopy;
  df->n_params = n_params;
  df->locals = lcopy;
  df->n_locals = n_locals;
  df->blocks = bcopy;
  df->n_blocks = n_blocks;
  if (n_saved > FD_CS_REGS) {
    n_saved = FD_CS_REGS;
  }
  df->n_saved = n_saved;
  if (n_saved > 0u && saved_regs != NULL && saved_factored != NULL) {
    for (size_t i = 0u; i < n_saved; i++) {
      df->saved_regs[i] = saved_regs[i];
      df->saved_factored[i] = saved_factored[i];
    }
  } else {
    df->n_saved = 0u;
  }
}

/* True when the next reachable instruction consumes the newly pushed top
 * directly in a form that has a cheap RAX/RDX two-register path (binary op,
 * compare, store, dup, pop, branch).  This avoids placing a value in RDX when
 * the next instruction would immediately force it back into RAX (e.g. a
 * constant push followed by an immediate op). */
static int fd_next_prefers_rdx(const LangIrFunction *fn,
                               const FnAnalysis *an, size_t pos) {
  if (pos + 1u >= fn->n_instrs || an->depth[pos + 1u] == SIZE_MAX) {
    return 0;
  }
  switch (fn->instrs[pos + 1u].op) {
    case LIR_ADD:
    case LIR_SUB:
    case LIR_MUL:
    case LIR_DIV:
    case LIR_MOD:
    case LIR_BITAND:
    case LIR_BITOR:
    case LIR_BITXOR:
    case LIR_SHL:
    case LIR_SHR:
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
    case LIR_STORE_LOCAL:
    case LIR_STORE_GLOBAL:
    case LIR_DUP:
    case LIR_POP:
    case LIR_JZ:
    case LIR_JNZ:
    case LIR_LOAD_LOCAL:
    case LIR_LOAD_GLOBAL:
    case LIR_PUSH_STR:
    case LIR_FN_ADDR:
    case LIR_CALL:
    case LIR_CALL_BUILTIN:
    case LIR_CALL_INDIRECT:
      return 1;
    default:
      return 0;
  }
}

/* True when the instruction after a DUP consumes the copy without branching,
 * so holding both values in RAX/RDX avoids a frame store and reload. */
static int fd_dup_prefers_registers(const LangIrFunction *fn, size_t pos) {
  if (pos + 1u >= fn->n_instrs) {
    return 0;
  }
  switch (fn->instrs[pos + 1u].op) {
    case LIR_ADD:
    case LIR_SUB:
    case LIR_MUL:
    case LIR_BITAND:
    case LIR_BITOR:
    case LIR_BITXOR:
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
    case LIR_STORE_LOCAL:
    case LIR_STORE_GLOBAL:
      return 1;
    default:
      return 0;
  }
}

static const unsigned char *live_row_for(const FnAnalysis *an,
                                          const unsigned char *base,
                                          size_t pos) {
  if (base == NULL || an->live_words == 0u || pos >= an->n_instrs) {
    return NULL;
  }
  return base + pos * an->live_words;
}

static int live_row_has(const FnAnalysis *an, const unsigned char *base,
                        size_t pos, size_t slot) {
  const unsigned char *row = live_row_for(an, base, pos);
  if (row == NULL || slot >= an->max_depth) {
    return 0;
  }
  unsigned v = (unsigned)row[slot >> 3];
  return (int)((v >> (unsigned)(slot & 7u)) & 1u);
}

static int u_has_label(const EmitCtx *g, uint32_t id) {
  return g->ulabels != NULL && id < g->fn->n_labels;
}

static int fd_is_compare_op(LangIrOp op) {
  return op == LIR_EQ || op == LIR_NE || op == LIR_LT || op == LIR_LE ||
         op == LIR_GT || op == LIR_GE;
}

static int fd_push_const_value(const LangIrInstr *in, uint64_t *out) {
  switch (in->op) {
    case LIR_PUSH_I32:
      *out = (uint64_t)(int64_t)(int32_t)in->i64;
      return 1;
    case LIR_PUSH_I64:
      *out = (uint64_t)in->i64;
      return 1;
    case LIR_PUSH_U32:
      *out = (uint64_t)(uint32_t)in->u64;
      return 1;
    case LIR_PUSH_U64:
      *out = in->u64;
      return 1;
    case LIR_PUSH_BOOL:
      *out = in->u64 != 0u ? 1u : 0u;
      return 1;
    default:
      return 0;
  }
}

/* Attempt the fused load-local / integer add-or-sub immediate / store-local
 * pattern.  Returns 1 when the four-instruction sequence was lowered into a
 * single pre-encoded template copy. */
static int emit_fused_load_op_store(EmitCtx *g, const LangIrInstr *ld,
                                    const LangIrInstr *pc,
                                    const LangIrInstr *op,
                                    const LangIrInstr *st, size_t depth,
                                    const unsigned char *after_live) {
  if (op->op != LIR_ADD && op->op != LIR_SUB) {
    return 0;
  }
  uint32_t ty = op->type;
  int is64;
  int is_signed;
  if (ty == LIR_T_I32) {
    is64 = 0;
    is_signed = 1;
  } else if (ty == LIR_T_U32) {
    is64 = 0;
    is_signed = 0;
  } else if (ty == LIR_T_I64) {
    is64 = 1;
    is_signed = 1;
  } else if (ty == LIR_T_U64) {
    is64 = 1;
    is_signed = 0;
  } else {
    return 0;
  }
  if (ld->type != ty || pc->type != ty) {
    return 0;
  }
  uint64_t v = 0;
  if (!fd_push_const_value(pc, &v)) {
    return 0;
  }
  if (is64 && !fd_const_fits_simm32(v)) {
    return 0;
  }
  FastTpl tpl;
  int trap_idx = -1;
  int store_idx = 3;
  if (op->op == LIR_ADD) {
    if (is64) {
      tpl = is_signed ? TPL_FLOS_ADD_I64 : TPL_FLOS_ADD_U64;
    } else {
      tpl = is_signed ? TPL_FLOS_ADD_I32 : TPL_FLOS_ADD_U32;
    }
  } else {
    if (is64) {
      tpl = is_signed ? TPL_FLOS_SUB_I64 : TPL_FLOS_SUB_U64;
    } else {
      tpl = is_signed ? TPL_FLOS_SUB_I32 : TPL_FLOS_SUB_U32;
    }
  }
  if (is_signed) {
    trap_idx = 2;
    store_idx = 3;
  } else {
    store_idx = 2;
  }
  int32_t d1 = fn_local_off(g, ld->a);
  int32_t d2 = fn_local_off(g, st->a);
  uint64_t imms[4] = {(uint64_t)(uint32_t)d1, (uint32_t)v & 0xffffffffu, 0, 0};
  imms[store_idx] = (uint64_t)(uint32_t)d2;
  if (trap_idx >= 0) {
    imms[2] = 0;
  }
  /* The stub uses RAX as scratch: preserve live lower operand slots. */
  cache_flush_below(g, depth, after_live, 1);
  cache_drop_caller_keep_cs(g, depth);
  size_t start = fd_emit_raw4(g->fd, tpl, imms);
  if (trap_idx >= 0) {
    fd_add_fixup(g->fd, FIX_LABEL,
                 start + (size_t)k_templates[(size_t)tpl].patch_off[trap_idx],
                 g->fd->lbl_trap_r0002, 0);
  } else {
    (void)store_idx;
  }
  g->fd->stats.fused_load_op_stores++;
  g->fd->stats.peephole_immediates++;
  return 1;
}

static void cache_flush_below(EmitCtx *g, size_t boundary,
                              const unsigned char *row, int to_cs);

/* Fuse `LOAD_LOCAL x; STORE_LOCAL y` (or its expression-statement form
 * `LOAD_LOCAL x; DUP; STORE_LOCAL y; POP`) into one copy-local stub. */
static int emit_fused_local_copy(EmitCtx *g, const LangIrInstr *ld,
                                 const LangIrInstr *st, size_t depth,
                                 const unsigned char *after_live) {
  (void)ld;
  cache_flush_below(g, depth, after_live, 1);
  cache_drop_caller_keep_cs(g, depth);
  int32_t d1 = fn_local_off(g, ld->a);
  int32_t d2 = fn_local_off(g, st->a);
  uint64_t imms[4] = {(uint64_t)(uint32_t)d1, (uint64_t)(uint32_t)d2, 0, 0};
  (void)fd_emit_raw4(g->fd, TPL_COPY_LOCAL_LOCAL, imms);
  g->fd->stats.fused_local_copies++;
  return 1;
}

/* Match `LOAD_LOCAL x; STORE_LOCAL y` (or its expression-statement form
 * `LOAD_LOCAL x; DUP; STORE_LOCAL y; POP`) at `pos` when x and y share one
 * pinned register (normally because the allocator coalesced them).  Every
 * instruction of the sequence is then a register self-move, so nothing has to
 * be emitted.  Returns 1 and the last covered instruction index on a match. */
static int match_pinned_self_copy(const EmitCtx *g, size_t pos, size_t n_in,
                                  const unsigned char *is_target,
                                  const unsigned char *skip, size_t d,
                                  size_t *last_out) {
  const LangIrInstr *ins = g->fn->instrs;
  if (ins[pos].op != LIR_LOAD_LOCAL || !fn_local_is_pinned(g, ins[pos].a)) {
    return 0;
  }
  size_t st = 0;
  size_t last = 0;
  if (pos + 1u < n_in && ins[pos + 1u].op == LIR_STORE_LOCAL) {
    st = pos + 1u;
    last = pos + 1u;
  } else if (pos + 3u < n_in && ins[pos + 1u].op == LIR_DUP &&
             ins[pos + 2u].op == LIR_STORE_LOCAL &&
             ins[pos + 3u].op == LIR_POP &&
             g->an.depth[pos + 2u] == d + 2u &&
             g->an.depth[pos + 3u] == d + 1u) {
    st = pos + 2u;
    last = pos + 3u;
  } else {
    return 0;
  }
  if (g->an.depth[pos + 1u] != d + 1u ||
      fn_local_pin_code(g, ins[st].a) != fn_local_pin_code(g, ins[pos].a)) {
    return 0;
  }
  for (size_t k = pos + 1u; k <= last; k++) {
    if (is_target[k] != 0u || skip[k] != 0u) {
      return 0;
    }
  }
  *last_out = last;
  return 1;
}

/* Attempt the fused load-local / load-local / integer add-sub-mul /
 * store-local pattern, emitted as one template copy. */
static int emit_fused_llos(EmitCtx *g, const LangIrInstr *ld1,
                           const LangIrInstr *ld2, const LangIrInstr *op,
                           const LangIrInstr *st, size_t depth,
                           const unsigned char *after_live) {
  uint32_t ty = op->type;
  int is64;
  int is_signed;
  if (ty == LIR_T_I32) {
    is64 = 0;
    is_signed = 1;
  } else if (ty == LIR_T_U32) {
    is64 = 0;
    is_signed = 0;
  } else if (ty == LIR_T_I64) {
    is64 = 1;
    is_signed = 1;
  } else if (ty == LIR_T_U64) {
    is64 = 1;
    is_signed = 0;
  } else {
    return 0;
  }
  if (ld1->type != ty || ld2->type != ty || st->type != ty) {
    return 0;
  }
  FastTpl tpl = TPL_COUNT;
  if (op->op == LIR_ADD) {
    tpl = ty == LIR_T_I32   ? TPL_FLLOS_ADD_I32
          : ty == LIR_T_U32 ? TPL_FLLOS_ADD_U32
          : ty == LIR_T_I64 ? TPL_FLLOS_ADD_I64
                            : TPL_FLLOS_ADD_U64;
  } else if (op->op == LIR_SUB) {
    tpl = ty == LIR_T_I32   ? TPL_FLLOS_SUB_I32
          : ty == LIR_T_U32 ? TPL_FLLOS_SUB_U32
          : ty == LIR_T_I64 ? TPL_FLLOS_SUB_I64
                            : TPL_FLLOS_SUB_U64;
  } else if (op->op == LIR_MUL) {
    tpl = ty == LIR_T_I32   ? TPL_FLLOS_MUL_I32
          : ty == LIR_T_U32 ? TPL_FLLOS_MUL_U32
          : ty == LIR_T_I64 ? TPL_FLLOS_MUL_I64
                            : TPL_FLLOS_MUL_U64;
  } else {
    return 0;
  }
  if (tpl == TPL_COUNT) {
    return 0;
  }
  /* Canonicalise/cache-flush everything below the operand stack depth; the
   * intermediate slots d/d+1 never reach the stack and the fused stub uses
   * RAX/RDX as scratch. */
  cache_flush_below(g, depth, after_live, 1);
  cache_drop_caller_keep_cs(g, depth);
  int32_t d1 = fn_local_off(g, ld1->a);
  int32_t d2 = fn_local_off(g, ld2->a);
  int32_t d3 = fn_local_off(g, st->a);
  uint64_t imms[4] = {(uint64_t)(uint32_t)d1, (uint64_t)(uint32_t)d2, 0, 0};
  if (is_signed) {
    imms[2] = 0;
    imms[3] = (uint64_t)(uint32_t)d3;
  } else {
    imms[2] = (uint64_t)(uint32_t)d3;
  }
  size_t start = fd_emit_raw4(g->fd, tpl, imms);
  if (is_signed) {
    fd_add_fixup(g->fd, FIX_LABEL,
                 start + (size_t)k_templates[(size_t)tpl].patch_off[2],
                 g->fd->lbl_trap_r0002, 0);
  }
  (void)is64;
  g->fd->stats.fused_load_op_stores++;
  return 1;
}

/* Decide how a branch treats one register copy of `slot`.  Returns 1 when the
 * caller must emit the canonical store; `*valid` is cleared for dead slots and
 * kept (with the slot marked clean) for live ones, so the fallthrough path
 * keeps reading the register. */
static int branch_retain_slot(EmitCtx *g, size_t slot, int *valid) {
  if (!slot_must_store(g, slot)) {
    g->fd->stats.slot_stores_elided++;
    *valid = 0;
    return 0;
  }
  g->fd->stats.branch_register_retains++;
  if (slot_is_clean(g, slot)) {
    return 0;
  }
  slot_mark_clean(g, slot);
  g->fd->stats.slot_stores++;
  return 1;
}

/* Settle cached values in slots strictly below `boundary` using `row` for the
 * store-liveness decision, leaving cached operand slots >= boundary intact.
 * With `to_cs` nonzero, live values are preserved in callee-saved registers
 * instead of being written to frame slots; that is only valid for stubs that
 * do not branch to user labels.  With `to_cs` zero (branches), live values
 * are written to their canonical slots for the taken edge and their register
 * copies stay valid, marked clean, for the fallthrough edge. */
static void cache_flush_below(EmitCtx *g, size_t boundary,
                              const unsigned char *row, int to_cs) {
  if (to_cs) {
    cache_preserve_below_to_cs(g, boundary, row);
    return;
  }
  const unsigned char *saved = g->live_row;
  g->live_row = row;
  if (g->remat_valid != NULL) {
    for (size_t s = 0; s < boundary && s < g->remat_cap; s++) {
      if (g->remat_valid[s] == 0u) {
        continue;
      }
      if (slot_must_store(g, s)) {
        emit_const_store_slot(g, s, g->remat_val[s]);
      } else {
        g->fd->stats.slot_stores_elided++;
      }
      g->remat_valid[s] = 0u;
    }
    remat_clear_from(g, boundary);
  }
  for (size_t i = 0; i < FD_CS_REGS; i++) {
    if (g->cs_valid[i] && g->cs_slot[i] < boundary &&
        branch_retain_slot(g, g->cs_slot[i], &g->cs_valid[i])) {
      g->fd->stats.callee_register_spills++;
      fd_disp(g->fd, cs_store_tpl(i), fn_slot_off(g, g->cs_slot[i]));
    }
  }
  if (g->r9_valid && g->r9_slot < boundary &&
      branch_retain_slot(g, g->r9_slot, &g->r9_valid)) {
    g->fd->stats.extra_register_spills++;
    fd_disp(g->fd, TPL_MOV_R9_TO_RBP, fn_slot_off(g, g->r9_slot));
  }
  if (g->r8_valid && g->r8_slot < boundary &&
      branch_retain_slot(g, g->r8_slot, &g->r8_valid)) {
    g->fd->stats.extra_register_spills++;
    fd_disp(g->fd, TPL_MOV_R8_TO_RBP, fn_slot_off(g, g->r8_slot));
  }
  if (g->rdx_valid && g->rdx_slot < boundary &&
      branch_retain_slot(g, g->rdx_slot, &g->rdx_valid)) {
    fd_disp(g->fd, TPL_MOV_RDX_TO_RBP, fn_slot_off(g, g->rdx_slot));
  }
  if (g->rax_valid && g->rax_slot < boundary) {
    if (branch_retain_slot(g, g->rax_slot, &g->rax_valid)) {
      fd_disp(g->fd, TPL_MOV_RAX_TO_RBP, fn_slot_off(g, g->rax_slot));
    }
    if (!g->rax_valid) {
      g->rax_const_valid = 0;
    }
  }
  if (g->vconst_valid && g->vconst_slot < boundary) {
    if (slot_must_store(g, g->vconst_slot)) {
      emit_const_store_slot(g, g->vconst_slot, g->vconst);
    } else {
      g->fd->stats.slot_stores_elided++;
    }
    g->vconst_valid = 0;
  }
  g->live_row = saved;
}

/* Flush all cached values using the live-in row of instruction `pos` (used
 * before instructions that reload canonical operands from stack slots). */
#define VIEW_FLAG_MUT 1u
#define VIEW_KIND_SHIFT 1u
#define VIEW_KIND_MASK 3u
#define VIEW_KIND_LOCAL 1u
#define VIEW_KIND_BOX 2u
#define VIEW_KIND_INHERIT 3u
#define VIEW_DESC_BYTES 32u
#define BOX_HEADER_BYTES 16u
#define BOX_CELL_MAGIC UINT64_C(0x4C4F5245424F5831)

static void fd_cmp_rax_imm_branch(Fd *fd, uint32_t imm, int je,
                                  size_t label) {
  FastTpl tpl = je ? TPL_CMP_RAX_IMM32_JE_REL32
                   : TPL_CMP_RAX_IMM32_JNE_REL32;
  uint64_t imms[4] = {(uint64_t)imm, 0, 0, 0};
  size_t start = fd_emit_raw4(fd, tpl, imms);
  fd_add_fixup(fd, FIX_LABEL,
               start + (size_t)k_templates[(size_t)tpl].patch_off[1],
               label, 0);
}

static void fd_view_validate(EmitCtx *g, size_t hslot, int require_mut) {
  Fd *fd = g->fd;
  size_t done = fd_label_new(fd);
  size_t local_chk = fd_label_new(fd);
  size_t box_chk = fd_label_new(fd);
  fd_disp(fd, TPL_MOV_RBP_TO_R8, fn_slot_off(g, hslot));
  fd_plain(fd, TPL_MOV_RAX_R8);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
  fd_plain(fd, TPL_MOV_R8_DISP8_16_TO_RCX);
  if (require_mut) {
    fd_plain(fd, TPL_MOV_RAX_RCX);
    fd_imm32(fd, TPL_AND_RAX_IMM32, 1u);
    fd_plain(fd, TPL_TEST_RAX_RAX);
    fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_readonly_view);
  }
  fd_plain(fd, TPL_MOV_R8_MEM_TO_RCX);
  fd_plain(fd, TPL_MOV_RAX_RCX);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
  fd_plain(fd, TPL_MOV_R9_RAX);
  fd_plain(fd, TPL_MOV_R8_DISP8_16_TO_RCX);
  fd_plain(fd, TPL_MOV_RAX_RCX);
  fd_imm8(fd, TPL_SHR_RAX_IMM8, 1u);
  fd_imm32(fd, TPL_AND_RAX_IMM32, VIEW_KIND_MASK);
  fd_cmp_rax_imm_branch(fd, VIEW_KIND_LOCAL, 1, local_chk);
  fd_cmp_rax_imm_branch(fd, VIEW_KIND_BOX, 1, box_chk);
  fd_emit_label(fd, TPL_JMP_REL32, done);
  fd_label_def(fd, local_chk);
  fd_plain(fd, TPL_MOV_R8_DISP8_24_TO_RCX);
  fd_plain(fd, TPL_MOV_RAX_RCX);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
  fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
  fd_plain(fd, TPL_MOV_R8_DISP8_24_TO_RCX);
  fd_plain(fd, TPL_MOV_RAX_RCX);
  fd_plain(fd, TPL_MOV_RDX_RSP);
  fd_emit_label(fd, TPL_CMP_RAX_RDX_JB_REL32, fd->lbl_trap_dangling_view);
  fd_emit_label(fd, TPL_JMP_REL32, done);
  fd_label_def(fd, box_chk);
  fd_plain(fd, TPL_MOV_R8_DISP8_24_TO_RCX);
  fd_plain(fd, TPL_MOV_RAX_RCX);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
  fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
  fd_imm64(fd, TPL_MOV_IMM64_RDX, BOX_CELL_MAGIC);
  fd_emit_label(fd, TPL_CMP_RAX_RDX_JNE_REL32, fd->lbl_trap_dangling_view);
  fd_label_def(fd, done);
}

static void preflush_canonical(EmitCtx *g, size_t pos) {
  const unsigned char *saved = g->live_row;
  g->live_row = live_row_for(&g->an, g->an.live_in, pos);
  cache_flush(g);
  g->live_row = saved;
}

/* Flush live cached slots below `base` using `row`, drop every remaining
 * cached representation and leave RAX/RDX/vconst empty. */
static void fused_cache_reset(EmitCtx *g, size_t base,
                              const unsigned char *row) {
  cache_flush_below(g, base, row, 1);
  cache_drop_caller_keep_cs(g, base);
}

/* Same for a fused stub that branches to a user label: the taken edge expects
 * canonical frame slots, so live lower slots are stored.  The compare/branch
 * stubs clobber only RAX; other register copies survive on the fallthrough. */
static void fused_branch_cache_reset(EmitCtx *g, size_t base,
                                     const unsigned char *row) {
  cache_flush_below(g, base, row, 0);
  g->rax_valid = 0;
  g->rax_const_valid = 0;
  cache_drop_from(g, base);
}

static int fd_int_cmp_type(uint32_t type, int *is64) {
  if (type == LIR_T_I32 || type == LIR_T_U32) {
    *is64 = 0;
    return 1;
  }
  if (type == LIR_T_I64 || type == LIR_T_U64) {
    *is64 = 1;
    return 1;
  }
  return 0;
}

/* Try fusing a straight-line sequence that starts at a LOAD_LOCAL into one
 * pre-encoded template copy (memory-operand compare/branch, local immediate
 * op, local tag/field deref or local compare+setcc).  Returns 1 when the
 * instruction range pos..*last_out was emitted and should be skipped. */
static int try_fused_local_start(EmitCtx *g, size_t pos, size_t n_in,
                                 const unsigned char *is_target,
                                 const unsigned char *skip, size_t d,
                                 size_t *last_out) {
  Fd *fd = g->fd;
  const LangIrFunction *fn = g->fn;
  if (pos + 1u >= n_in) {
    return 0;
  }
  const LangIrInstr *ld = &fn->instrs[pos];
  if (ld->op != LIR_LOAD_LOCAL || ld->a >= fn->n_locals ||
      fn_local_is_pinned(g, ld->a)) {
    return 0;
  }
  if (is_target[pos + 1u] != 0u || skip[pos + 1u] != 0u ||
      g->an.depth[pos + 1u] != d + 1u) {
    return 0;
  }
  const LangIrInstr *op1 = &fn->instrs[pos + 1u];
  int32_t d_lhs = fn_local_off(g, ld->a);

  /* Sequence A: LOAD_LOCAL; ENUM_TAG; PUSH const; CMP; JZ/JNZ. */
  if (op1->op == LIR_ENUM_TAG && pos + 4u < n_in &&
      lang_ir_enum_packing(g->mod, op1->type) == LANG_IR_ENUM_PACK_NONE &&
      is_target[pos + 2u] == 0u && is_target[pos + 3u] == 0u &&
      is_target[pos + 4u] == 0u && skip[pos + 2u] == 0u &&
      skip[pos + 3u] == 0u && skip[pos + 4u] == 0u &&
      g->an.depth[pos + 2u] == d + 1u &&
      g->an.depth[pos + 3u] == d + 2u &&
      g->an.depth[pos + 4u] == d + 1u) {
    const LangIrInstr *pc = &fn->instrs[pos + 2u];
    const LangIrInstr *cmp = &fn->instrs[pos + 3u];
    const LangIrInstr *br = &fn->instrs[pos + 4u];
    uint64_t v = 0;
    int is64 = 0;
    if (ld->type == op1->type && fd_int_cmp_type(cmp->type, &is64) &&
        !is64 && pc->type == cmp->type && fd_push_const_value(pc, &v) &&
        fd_is_compare_op(cmp->op) &&
        (br->op == LIR_JZ || br->op == LIR_JNZ) &&
        br->a < fn->n_labels && u_has_label(g, br->a) &&
        !live_row_has(&g->an, g->an.live_out, pos + 4u, d)) {
      int cc = fd_compare_cc(g->mod, cmp, br->op == LIR_JZ);
      FastTpl tpl = fused_enum_tag_cmp_tpl(cc);
      if (tpl != TPL_COUNT) {
        fused_branch_cache_reset(
            g, d, live_row_for(&g->an, g->an.live_out, pos + 4u));
        uint64_t imms[4] = {(uint64_t)(uint32_t)d_lhs,
                            (uint32_t)v & 0xffffffffu, 0, 0};
        size_t start = fd_emit_raw4(fd, tpl, imms);
        fd_add_fixup(fd, FIX_LABEL,
                     start + (size_t)k_templates[(size_t)tpl].patch_off[2],
                     g->ulabels[br->a], 0);
        fd->stats.fused_compare_branches++;
        fd->stats.fused_mem_compare_branches++;
        fd->stats.peephole_immediates++;
        *last_out = pos + 4u;
        return 1;
      }
    }
  }

  /* Sequence B: LOAD_LOCAL; (PUSH const|LOAD_LOCAL); CMP; JZ/JNZ. */
  if (pos + 3u < n_in && is_target[pos + 2u] == 0u &&
      is_target[pos + 3u] == 0u && skip[pos + 2u] == 0u &&
      skip[pos + 3u] == 0u && g->an.depth[pos + 2u] == d + 2u &&
      g->an.depth[pos + 3u] == d + 1u) {
    const LangIrInstr *cmp = &fn->instrs[pos + 2u];
    const LangIrInstr *br = &fn->instrs[pos + 3u];
    uint64_t v = 0;
    int is64 = 0;
    if (ld->type == cmp->type && fd_int_cmp_type(cmp->type, &is64) &&
        fd_is_compare_op(cmp->op) &&
        (br->op == LIR_JZ || br->op == LIR_JNZ) &&
        br->a < fn->n_labels && u_has_label(g, br->a) &&
        !live_row_has(&g->an, g->an.live_out, pos + 3u, d)) {
      int cc = fd_compare_cc(g->mod, cmp, br->op == LIR_JZ);
      FastTpl tpl = TPL_COUNT;
      uint64_t imms[4] = {(uint64_t)(uint32_t)d_lhs, 0, 0, 0};
      int fused_kind = 0;
      if (op1->op == LIR_LOAD_LOCAL && op1->a < fn->n_locals &&
          !fn_local_is_pinned(g, op1->a) && op1->type == cmp->type) {
        tpl = fused_cmp_mem_mem_tpl(is64, cc);
        imms[1] = (uint64_t)(uint32_t)fn_local_off(g, op1->a);
        fused_kind = 1;
      } else if (op1->type == cmp->type &&
                 fd_push_const_value(op1, &v) &&
                 (!is64 || fd_const_fits_simm32(v))) {
        tpl = fused_cmp_mem_imm_tpl(is64, cc);
        imms[1] = (uint32_t)v & 0xffffffffu;
        fused_kind = 2;
      }
      if (tpl != TPL_COUNT) {
        fused_branch_cache_reset(
            g, d, live_row_for(&g->an, g->an.live_out, pos + 3u));
        size_t start = fd_emit_raw4(fd, tpl, imms);
        fd_add_fixup(fd, FIX_LABEL,
                     start + (size_t)k_templates[(size_t)tpl].patch_off[2],
                     g->ulabels[br->a], 0);
        fd->stats.fused_compare_branches++;
        fd->stats.fused_mem_compare_branches++;
        if (fused_kind == 2) {
          fd->stats.peephole_immediates++;
        }
        *last_out = pos + 3u;
        return 1;
      }
    }
  }

  /* Sequence F: LOAD_LOCAL; (PUSH const|LOAD_LOCAL); CMP -> bool in RAX. */
  if (pos + 2u < n_in && is_target[pos + 2u] == 0u &&
      skip[pos + 2u] == 0u && g->an.depth[pos + 2u] == d + 2u) {
    const LangIrInstr *cmp = &fn->instrs[pos + 2u];
    uint64_t v = 0;
    int is64 = 0;
    if (ld->type == cmp->type && fd_int_cmp_type(cmp->type, &is64) &&
        fd_is_compare_op(cmp->op)) {
      int cc = fd_compare_cc(g->mod, cmp, 0);
      FastTpl tpl = TPL_COUNT;
      uint64_t imms[4] = {(uint64_t)(uint32_t)d_lhs, 0, 0, 0};
      int fused_kind = 0;
      if (op1->op == LIR_LOAD_LOCAL && op1->a < fn->n_locals &&
          !fn_local_is_pinned(g, op1->a) && op1->type == cmp->type) {
        tpl = fused_cmp_loc_mem_set_tpl(is64, cc);
        imms[1] = (uint64_t)(uint32_t)fn_local_off(g, op1->a);
        fused_kind = 1;
      } else if (op1->type == cmp->type &&
                 fd_push_const_value(op1, &v) &&
                 (!is64 || fd_const_fits_simm32(v))) {
        tpl = fused_cmp_loc_imm_set_tpl(is64, cc);
        imms[1] = (uint32_t)v & 0xffffffffu;
        fused_kind = 2;
      }
      if (tpl != TPL_COUNT) {
        fused_cache_reset(g, d,
                          live_row_for(&g->an, g->an.live_out, pos + 2u));
        (void)fd_emit_raw4(fd, tpl, imms);
        cache_set_result(g, d);
        fd->stats.fused_compare_sets++;
        if (fused_kind == 2) {
          fd->stats.peephole_immediates++;
        }
        *last_out = pos + 2u;
        return 1;
      }
    }
  }

  /* Sequence E: LOAD_LOCAL; PUSH const; integer immediate op. */
  if (op1->type == ld->type && op1->op != LIR_LOAD_LOCAL &&
      op1->op != LIR_ENUM_TAG && pos + 2u < n_in &&
      is_target[pos + 2u] == 0u && skip[pos + 2u] == 0u &&
      g->an.depth[pos + 2u] == d + 2u) {
    const LangIrInstr *op = &fn->instrs[pos + 2u];
    uint64_t v = 0;
    int is64 = op->type == LIR_T_I64 || op->type == LIR_T_U64;
    int is_shift = op->op == LIR_SHL || op->op == LIR_SHR;
    FastTpl tpl = TPL_COUNT;
    if (ld->type == op->type && op->type == op1->type &&
        fd_push_const_value(op1, &v) &&
        (!is64 || is_shift || fd_const_fits_simm32(v))) {
      tpl = fused_local_imm_tpl(op->type, op->op);
    }
    if (tpl != TPL_COUNT) {
      uint64_t imm = is_shift
                         ? (uint64_t)(v & (is64 ? 63u : 31u))
                         : ((uint32_t)v & 0xffffffffu);
      fused_cache_reset(g, d,
                        live_row_for(&g->an, g->an.live_out, pos + 2u));
      uint64_t imms[4] = {(uint64_t)(uint32_t)d_lhs, imm, 0, 0};
      size_t start = fd_emit_raw4(fd, tpl, imms);
      if (k_templates[(size_t)tpl].npatch >= 3u &&
          k_templates[(size_t)tpl].patch[2] == PATCH_REL32) {
        fd_add_fixup(fd, FIX_LABEL,
                     start + (size_t)k_templates[(size_t)tpl].patch_off[2],
                     fd->lbl_trap_r0002, 0);
      }
      cache_set_result(g, d);
      fd->stats.fused_local_ops++;
      fd->stats.peephole_immediates++;
      *last_out = pos + 2u;
      return 1;
    }
  }

  /* Sequence D: LOAD_LOCAL; STRUCT_GET / ENUM_PAYLOAD. */
  if (op1->op == LIR_STRUCT_GET ||
      (op1->op == LIR_ENUM_PAYLOAD &&
       lang_ir_enum_packing(g->mod, op1->type) == LANG_IR_ENUM_PACK_NONE)) {
    int64_t fld = 0;
    int fuse = 1;
    if (op1->op == LIR_STRUCT_GET) {
      LangIrNativeSlot slot = lang_ir_native_field(g->mod, op1->type, op1->a);
      if (slot.width != 8u) {
        fuse = 0;
      } else {
        fld = (int64_t)slot.offset;
      }
    } else {
      uint32_t prefix = enum_variant_prefix(g->mod, op1->type, op1->a);
      fld = 8 * (int64_t)(1u + prefix + op1->b);
    }
    if (fuse && fld >= INT32_MIN && fld <= INT32_MAX) {
      fused_cache_reset(g, d,
                        live_row_for(&g->an, g->an.live_out, pos + 1u));
      uint64_t imms[4] = {(uint64_t)(uint32_t)d_lhs,
                          (uint64_t)(uint32_t)(int32_t)fld, 0, 0};
      (void)fd_emit_raw4(fd, TPL_LOAD_LOCAL_LOAD_DISP, imms);
      cache_set_result(g, d);
      fd->stats.fused_local_loads++;
      *last_out = pos + 1u;
      return 1;
    }
  }

  /* Sequence C: LOAD_LOCAL; ENUM_TAG. */
  if (op1->op == LIR_ENUM_TAG && ld->type == op1->type &&
      lang_ir_enum_packing(g->mod, op1->type) == LANG_IR_ENUM_PACK_NONE) {
    fused_cache_reset(g, d,
                      live_row_for(&g->an, g->an.live_out, pos + 1u));
    uint64_t imms[4] = {(uint64_t)(uint32_t)d_lhs, 0, 0, 0};
    (void)fd_emit_raw4(fd, TPL_LOAD_LOCAL_ENUM_TAG, imms);
    cache_set_result(g, d);
    fd->stats.fused_local_loads++;
    *last_out = pos + 1u;
    return 1;
  }
  return 0;
}

static int local_live_bit(const unsigned char *base, const FnAnalysis *an,
                          size_t pos, size_t local) {
  if (base == NULL || an->local_words == 0u || pos >= an->n_instrs ||
      local >= an->local_words * 8u) {
    return 0;
  }
  const unsigned char *row = base + pos * an->local_words;
  return (int)(((unsigned)row[local >> 3] >> (unsigned)(local & 7u)) & 1u);
}

typedef struct LocalCand {
  uint64_t score;
  uint32_t idx;
} LocalCand;

typedef struct LocalStat {
  uint64_t loads;
  uint64_t writes;
  uint64_t score;
  unsigned char cross_block;
  unsigned char loop_ref;
  unsigned char addr_taken; /* LADDR_LOCAL needs the canonical frame slot */
} LocalStat;

static int local_uf_find(int *parent, int x) {
  int r = x;
  while (parent[r] != r) {
    parent[r] = parent[parent[r]];
    r = parent[r];
  }
  return r;
}

/* Per-function cross-block local-variable register allocator using
 * interference-graph coloring over local live ranges.
 *
 * The backward local liveness bitsets yield an interference graph over the
 * eligible scalar locals (simultaneous liveness at every program point plus
 * store-definition against live-out, entry parameter clique, and clobber
 * constraints).  Copy-related non-interfering locals are coalesced with a
 * deterministic union-find pass.  The merged graph is simplified with the
 * Chaitin-Briggs degree rule (K = 2 callee-saved + 2 caller-saved colors;
 * one callee-saved register stays reserved for the operand cache), spilling
 * the lowest-hotness group when every remaining node has degree >= K, then
 * selected in reverse stack order.  Cross-clobber groups prefer callee-saved
 * colors first and fall back to caller-saved R10/R11 with the existing
 * spill-before/reload-after clobber sequence.  Non-clobber groups prefer
 * caller-saved colors so callee-saved homes stay available for hot
 * cross-call values.  Colors may be reused by disjoint live ranges, so more
 * than four locals can be pinned per function.  Every local still has one
 * stable home across all blocks, so joins need no phi moves and early returns
 * restore dirty callee-saved registers through the shared epilogue. */
static int allocate_local_registers(EmitCtx *g, const size_t *label_pos) {
  const LangIrFunction *fn = g->fn;
  const FnAnalysis *an = &g->an;
  size_t n = fn->n_instrs;
  size_t nl = fn->n_locals;
  if (nl == 0u || n == 0u || an->local_words == 0u) {
    return 0;
  }
  int *diff = (int *)FD_CALLOC(n + 1u, sizeof(int));
  LocalStat *stat = (LocalStat *)FD_CALLOC(nl, sizeof(LocalStat));
  LocalCand *cand = (LocalCand *)FD_MALLOC(nl * sizeof(LocalCand));
  unsigned char *pin = (unsigned char *)FD_CALLOC(nl, 1u);
  int *lmap = (int *)FD_MALLOC(nl * sizeof(int));
  if (diff == NULL || stat == NULL || cand == NULL || pin == NULL ||
      lmap == NULL) {
    free(diff);
    free(stat);
    free(cand);
    free(pin);
    free(lmap);
    fd_fail(g->fd, "out of memory allocating local registers");
    return 1;
  }
  for (size_t a = 0; a < nl; a++) {
    lmap[a] = -1;
  }
  /* Loop weight: every backward branch marks [target, branch] with +1. */
  for (size_t i = 0; i < n; i++) {
    if (an->depth[i] == SIZE_MAX) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[i];
    if ((in->op == LIR_JMP || in->op == LIR_JZ || in->op == LIR_JNZ) &&
        label_pos != NULL && in->a < fn->n_labels) {
      size_t target = label_pos[in->a];
      if (target != SIZE_MAX && target < i) {
        diff[target]++;
        diff[i + 1u]--;
      }
    }
  }
  int loopw = 0;
  for (size_t i = 0; i < n; i++) {
    loopw += diff[i];
    if (an->depth[i] == SIZE_MAX) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[i];
    uint64_t w = (uint64_t)(1 + 4 * loopw);
    if (in->op == LIR_LOAD_LOCAL && in->a < nl) {
      stat[in->a].loads++;
      stat[in->a].score += w;
      if (loopw > 0) {
        stat[in->a].loop_ref = 1u;
      }
    } else if (in->op == LIR_STORE_LOCAL && in->a < nl) {
      stat[in->a].writes++;
      stat[in->a].score += w;
      if (loopw > 0) {
        stat[in->a].loop_ref = 1u;
      }
    } else if (in->op == LIR_LADDR_LOCAL && in->a < nl) {
      stat[in->a].addr_taken = 1u;
    } else if (in->op == LIR_LABEL) {
      const unsigned char *row =
          an->local_live_in + i * an->local_words;
      for (size_t wd = 0; wd < an->local_words; wd++) {
        unsigned v = (unsigned)row[wd];
        for (unsigned b = 0; b < 8u; b++) {
          if ((v & (1u << b)) == 0u) {
            continue;
          }
          size_t li = wd * 8u + b;
          if (li < nl) {
            stat[li].cross_block = 1u;
          }
        }
      }
    }
  }
  size_t ncand = 0;
  for (size_t a = 0; a < nl; a++) {
    if (stat[a].loads == 0u || stat[a].writes == 0u ||
        stat[a].addr_taken != 0u ||
        (stat[a].cross_block == 0u && stat[a].loop_ref == 0u) ||
        (stat[a].loop_ref == 0u && stat[a].score < 8u)) {
      continue;
    }
    size_t pos = ncand++;
    while (pos > 0u &&
           (cand[pos - 1u].score < stat[a].score ||
            (cand[pos - 1u].score == stat[a].score &&
             cand[pos - 1u].idx > (uint32_t)a))) {
      cand[pos] = cand[pos - 1u];
      pos--;
    }
    cand[pos].score = stat[a].score;
    cand[pos].idx = (uint32_t)a;
  }
  if (ncand == 0u) {
    g->local_pin = pin;
    free(diff);
    free(stat);
    free(cand);
    free(lmap);
    return 0;
  }
  for (size_t c = 0; c < ncand; c++) {
    lmap[cand[c].idx] = (int)c;
  }
  size_t cwords = (ncand + 63u) / 64u;
  if (ncand > SIZE_MAX / cwords) {
    free(diff);
    free(stat);
    free(cand);
    free(pin);
    free(lmap);
    fd_fail(g->fd, "out of memory allocating local interference graph");
    return 1;
  }
  uint64_t *adj = (uint64_t *)FD_CALLOC(ncand * cwords, sizeof(uint64_t));
  unsigned char *cross = (unsigned char *)FD_CALLOC(ncand, 1u);
  size_t *live_ids = (size_t *)FD_MALLOC(ncand * sizeof(size_t));
  int *parent = (int *)FD_MALLOC(ncand * sizeof(int));
  size_t *stack = (size_t *)FD_MALLOC(ncand * sizeof(size_t));
  unsigned char *removed = (unsigned char *)FD_CALLOC(ncand, 1u);
  unsigned char *gcolor = (unsigned char *)FD_MALLOC(ncand);
  if (adj == NULL || cross == NULL || live_ids == NULL || parent == NULL ||
      stack == NULL || removed == NULL || gcolor == NULL) {
    free(diff);
    free(stat);
    free(cand);
    free(pin);
    free(lmap);
    free(adj);
    free(cross);
    free(live_ids);
    free(parent);
    free(stack);
    free(removed);
    free(gcolor);
    fd_fail(g->fd, "out of memory allocating local interference graph");
    return 1;
  }
  size_t n_edges = 0;
#define FD_LOCAL_ADD_EDGE(x, y)                                               \
  do {                                                                        \
    size_t ex_ = (x);                                                         \
    size_t ey_ = (y);                                                         \
    if (ex_ != ey_) {                                                         \
      if ((adj[ex_ * cwords + (ey_ >> 6)] &                                 \
           (UINT64_C(1) << (ey_ & 63u))) == 0u) {                             \
        adj[ex_ * cwords + (ey_ >> 6)] |= UINT64_C(1) << (ey_ & 63u);         \
        adj[ey_ * cwords + (ex_ >> 6)] |= UINT64_C(1) << (ex_ & 63u);         \
        n_edges++;                                                            \
      }                                                                       \
    }                                                                         \
  } while (0)
  /* Clique every simultaneously live candidate set (excluding self). */
  for (size_t pos = 0; pos < n; pos++) {
    if (an->depth[pos] == SIZE_MAX) {
      continue;
    }
    for (int which = 0; which < 2; which++) {
      const unsigned char *row =
          (which == 0 ? an->local_live_in : an->local_live_out) +
          pos * an->local_words;
      size_t cnt = 0;
      for (size_t wd = 0; wd < an->local_words; wd++) {
        unsigned v = (unsigned)row[wd];
        while (v != 0u) {
          unsigned b = (unsigned)__builtin_ctz(v);
          size_t li = wd * 8u + b;
          if (li < nl && lmap[li] >= 0) {
            live_ids[cnt++] = (size_t)lmap[li];
          }
          v &= v - 1u;
        }
      }
      for (size_t i = 0; i < cnt; i++) {
        for (size_t j = i + 1u; j < cnt; j++) {
          FD_LOCAL_ADD_EDGE(live_ids[i], live_ids[j]);
        }
      }
    }
    const LangIrInstr *in = &fn->instrs[pos];
    if (in->op == LIR_STORE_LOCAL && in->a < nl && lmap[in->a] >= 0) {
      size_t dc = (size_t)lmap[in->a];
      const unsigned char *row =
          an->local_live_out + pos * an->local_words;
      for (size_t wd = 0; wd < an->local_words; wd++) {
        unsigned v = (unsigned)row[wd];
        while (v != 0u) {
          unsigned b = (unsigned)__builtin_ctz(v);
          size_t li = wd * 8u + b;
          if (li < nl && lmap[li] >= 0) {
            FD_LOCAL_ADD_EDGE(dc, (size_t)lmap[li]);
          }
          v &= v - 1u;
        }
      }
    }
  }
  /* Parameters are written in prologue order before the body, so every
   * parameter interferes with every other parameter and with locals live at
   * entry. */
  for (size_t a = 0; a < fn->n_params && a < nl; a++) {
    if (lmap[a] < 0) {
      continue;
    }
    for (size_t b = a + 1u; b < fn->n_params && b < nl; b++) {
      if (lmap[b] >= 0) {
        FD_LOCAL_ADD_EDGE((size_t)lmap[a], (size_t)lmap[b]);
      }
    }
    for (size_t pos = 0; pos < n; pos++) {
      if (an->depth[pos] == SIZE_MAX) {
        continue;
      }
      size_t li = 0;
      for (; li < nl; li++) {
        if ((an->local_live_in[pos * an->local_words + (li >> 3)] &
             (1u << (li & 7u))) != 0u && lmap[li] >= 0) {
          FD_LOCAL_ADD_EDGE((size_t)lmap[a], (size_t)lmap[li]);
        }
      }
      break;
    }
  }
  /* Clobber constraint: mark locals live across a clobbering instruction so
   * selection prefers callee-saved colors for them. */
  for (size_t c = 0; c < ncand; c++) {
    uint32_t a = cand[c].idx;
    for (size_t i = 0; i < n; i++) {
      if (an->depth[i] == SIZE_MAX) {
        continue;
      }
      if (instr_clobbers_pins(&fn->instrs[i]) &&
          local_live_bit(an->local_live_out, an, i, a)) {
        cross[c] = 1u;
        break;
      }
    }
  }
  /* Coalesce copy-related non-interfering candidates (union-find). */
  for (size_t i = 0; i < ncand; i++) {
    parent[i] = (int)i;
  }
  size_t n_coalesced = 0;
  for (size_t i = 0; i + 1u < n; i++) {
    if (an->depth[i] == SIZE_MAX) {
      continue;
    }
    const LangIrInstr *ld = &fn->instrs[i];
    if (ld->op != LIR_LOAD_LOCAL || ld->a >= nl || lmap[ld->a] < 0) {
      continue;
    }
    const LangIrInstr *st = NULL;
    if (fn->instrs[i + 1u].op == LIR_STORE_LOCAL &&
        fn->instrs[i + 1u].a < nl) {
      st = &fn->instrs[i + 1u];
    } else if (i + 3u < n && fn->instrs[i + 1u].op == LIR_DUP &&
               fn->instrs[i + 2u].op == LIR_STORE_LOCAL &&
               fn->instrs[i + 2u].a < nl &&
               fn->instrs[i + 3u].op == LIR_POP) {
      st = &fn->instrs[i + 2u];
    }
    if (st == NULL || st->a >= nl || lmap[st->a] < 0 ||
        lmap[ld->a] == lmap[st->a]) {
      continue;
    }
    int ra = local_uf_find(parent, lmap[ld->a]);
    int rb = local_uf_find(parent, lmap[st->a]);
    if (ra == rb) {
      continue;
    }
    int conflict = 0;
    for (size_t x = 0; x < ncand && !conflict; x++) {
      if (local_uf_find(parent, (int)x) != ra) {
        continue;
      }
      for (size_t y = 0; y < ncand; y++) {
        if (local_uf_find(parent, (int)y) != rb) {
          continue;
        }
        if (x == y || (adj[x * cwords + (y >> 6)] &
                       (UINT64_C(1) << (y & 63u))) != 0u) {
          conflict = 1;
          break;
        }
      }
    }
    if (!conflict) {
      parent[rb] = ra;
      n_coalesced++;
    }
  }
  /* Build merged group graph. */
  int *gid = (int *)FD_MALLOC(ncand * sizeof(int));
  if (gid == NULL) {
    free(diff);
    free(stat);
    free(cand);
    free(pin);
    free(lmap);
    free(adj);
    free(cross);
    free(live_ids);
    free(parent);
    free(stack);
    free(removed);
    free(gcolor);
    fd_fail(g->fd, "out of memory allocating local interference graph");
    return 1;
  }
  for (size_t i = 0; i < ncand; i++) {
    gid[i] = -1;
  }
  size_t ngrp = 0;
  int *gid_of_root = (int *)FD_MALLOC(ncand * sizeof(int));
  if (gid_of_root == NULL) {
    free(diff);
    free(stat);
    free(cand);
    free(pin);
    free(lmap);
    free(adj);
    free(cross);
    free(live_ids);
    free(parent);
    free(stack);
    free(removed);
    free(gcolor);
    free(gid);
    fd_fail(g->fd, "out of memory allocating local interference graph");
    return 1;
  }
  for (size_t i = 0; i < ncand; i++) {
    gid_of_root[i] = -1;
  }
  for (size_t i = 0; i < ncand; i++) {
    int r = (int)i;
    while (parent[r] != r) {
      parent[r] = parent[parent[r]];
      r = parent[r];
    }
    if (gid_of_root[r] < 0) {
      gid_of_root[r] = (int)ngrp++;
    }
    gid[i] = gid_of_root[r];
  }
  uint64_t *gadj = (uint64_t *)FD_CALLOC(ngrp * cwords, sizeof(uint64_t));
  uint64_t *gcost = (uint64_t *)FD_CALLOC(ngrp, sizeof(uint64_t));
  unsigned char *gcross = (unsigned char *)FD_CALLOC(ngrp, 1u);
  unsigned char *gparam = (unsigned char *)FD_CALLOC(ngrp, 1u);
  if (gadj == NULL || gcost == NULL || gcross == NULL || gparam == NULL) {
    free(diff);
    free(stat);
    free(cand);
    free(pin);
    free(lmap);
    free(adj);
    free(cross);
    free(live_ids);
    free(parent);
    free(stack);
    free(removed);
    free(gcolor);
    free(gid);
    free(gid_of_root);
    free(gadj);
    free(gcost);
    free(gcross);
    free(gparam);
    fd_fail(g->fd, "out of memory allocating local interference graph");
    return 1;
  }
  for (size_t i = 0; i < ncand; i++) {
    size_t gi = (size_t)gid[i];
    gcost[gi] += cand[i].score;
    if (cross[i]) {
      gcross[gi] = 1u;
    }
    if (cand[i].idx < fn->n_params) {
      gparam[gi] = 1u;
    }
    for (size_t wd = 0; wd < cwords; wd++) {
      uint64_t bits = adj[i * cwords + wd];
      while (bits != 0u) {
        unsigned b = (unsigned)__builtin_ctzll(bits);
        size_t j = wd * 64u + b;
        if (j < ncand && gid[j] != gid[i]) {
          size_t gj = (size_t)gid[j];
          gadj[gi * cwords + (gj >> 6)] |= UINT64_C(1) << (gj & 63u);
        }
        bits &= bits - 1u;
      }
    }
  }
  /* Chaitin-Briggs simplify: degree < K nodes first, otherwise spill the
   * lowest-hotness group.  K = 4 physical local colors. */
  const size_t K = 4u;
  size_t nstack = 0;
  for (size_t done = 0; done < ngrp; done++) {
    size_t pick = SIZE_MAX;
    size_t pick_deg = 0;
    for (size_t gi = 0; gi < ngrp; gi++) {
      if (removed[gi]) {
        continue;
      }
      size_t deg = 0;
      for (size_t wd = 0; wd < cwords; wd++) {
        uint64_t bits = gadj[gi * cwords + wd];
        while (bits != 0u) {
          unsigned b = (unsigned)__builtin_ctzll(bits);
          size_t gj = wd * 64u + b;
          if (gj < ngrp && !removed[gj]) {
            deg++;
          }
          bits &= bits - 1u;
        }
      }
      if (deg < K) {
        pick = gi;
        pick_deg = deg;
        break;
      }
      if (pick == SIZE_MAX || gcost[gi] < gcost[pick] ||
          (gcost[gi] == gcost[pick] && deg > pick_deg)) {
        pick = gi;
        pick_deg = deg;
      }
    }
    if (pick == SIZE_MAX) {
      break;
    }
    removed[pick] = 1u;
    stack[nstack++] = pick;
  }
  /* Select colors in reverse simplify order. */
  for (size_t i = 0; i < ngrp; i++) {
    gcolor[i] = 0xffu;
  }
  static const unsigned char k_pref_cross[4] = {0u, 1u, 2u, 3u};
  static const unsigned char k_pref_plain[4] = {2u, 3u, 0u, 1u};
  size_t n_spilled = 0;
  for (size_t si = nstack; si-- > 0;) {
    size_t gi = stack[si];
    unsigned used = 0u;
    for (size_t wd = 0; wd < cwords; wd++) {
      uint64_t bits = gadj[gi * cwords + wd];
      while (bits != 0u) {
        unsigned b = (unsigned)__builtin_ctzll(bits);
        size_t gj = wd * 64u + b;
        if (gj < ngrp && gcolor[gj] != 0xffu) {
          used |= 1u << gcolor[gj];
        }
        bits &= bits - 1u;
      }
    }
    const unsigned char *pref =
        gcross[gi] ? k_pref_cross : k_pref_plain;
    for (size_t k = 0; k < K; k++) {
      unsigned col = pref[k];
      /* Incoming parameters are homed before the automatic frame-push call;
       * caller-saved homes (R10/R11) would be clobbered by that call. */
      if (gparam[gi] && col >= 2u) {
        continue;
      }
      if ((used & (1u << col)) == 0u) {
        gcolor[gi] = (unsigned char)col;
        break;
      }
    }
    if (gcolor[gi] == 0xffu) {
      n_spilled++;
    }
  }
  /* Map colors to stable pin codes: 0/1 -> RBX/R12 (callee-saved, leaving
   * R13 for the operand cache), 2/3 -> R10/R11 (caller-saved). */
  static const unsigned char k_color_pin[4] = {1u, 2u, FD_PIN_R10,
                                              FD_PIN_R11};
  for (size_t i = 0; i < ncand; i++) {
    unsigned char col = gcolor[(size_t)gid[i]];
    if (col >= 4u) {
      continue;
    }
    unsigned char pc = k_color_pin[col];
    pin[cand[i].idx] = pc;
    if (pin_is_cs(pc)) {
      g->cs_reserved[pin_cs_index(pc)] = 1;
    }
    g->fd->stats.local_register_pins++;
  }
  g->fd->stats.local_register_graph_nodes += ncand;
  g->fd->stats.local_register_graph_edges += n_edges;
  g->fd->stats.local_register_coalesces += n_coalesced;
  g->fd->stats.local_register_spill_candidates += n_spilled;
  g->local_pin = pin;
  free(diff);
  free(stat);
  free(cand);
  free(lmap);
  free(adj);
  free(cross);
  free(live_ids);
  free(parent);
  free(stack);
  free(removed);
  free(gcolor);
  free(gid);
  free(gid_of_root);
  free(gadj);
  free(gcost);
  free(gcross);
  free(gparam);
  return 0;
#undef FD_LOCAL_ADD_EDGE
}

/* Allocate the pinned-constant table and seed it with locals whose every
 * reachable store writes the same integer constant.  Such a local holds that
 * constant wherever it is live, unless it is a parameter or may be read
 * before its first store.  Returns 0 on success. */
static int pin_const_init(EmitCtx *g) {
  const LangIrFunction *fn = g->fn;
  size_t nl = g->n_locals;
  if (g->local_pin == NULL || nl == 0u) {
    return 0;
  }
  g->pin_const_state = (unsigned char *)FD_CALLOC(nl, 1u);
  g->pin_const_val = (uint64_t *)FD_CALLOC(nl, sizeof(uint64_t));
  if (g->pin_const_state == NULL || g->pin_const_val == NULL) {
    fd_fail(g->fd, "out of memory tracking pinned constants");
    return 1;
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (g->an.depth[i] == SIZE_MAX || in->op != LIR_STORE_LOCAL ||
        in->a >= nl) {
      continue;
    }
    /* `PUSH c; STORE` or `PUSH c; DUP; STORE`; only LABELs are branch
     * targets, so adjacent instructions are always straight-line. */
    uint64_t v = 0;
    int known = 0;
    if (i >= 1u && fd_push_const_value(&fn->instrs[i - 1u], &v)) {
      known = 1;
    } else if (i >= 2u && fn->instrs[i - 1u].op == LIR_DUP &&
               fd_push_const_value(&fn->instrs[i - 2u], &v)) {
      known = 1;
    }
    unsigned char *state = &g->pin_const_state[in->a];
    if (!known || (*state != FD_PCONST_NONE && g->pin_const_val[in->a] != v)) {
      *state = FD_PCONST_VARIED;
    } else if (*state == FD_PCONST_NONE) {
      *state = FD_PCONST_FIXED;
      g->pin_const_val[in->a] = v;
    }
  }
  for (size_t a = 0; a < nl; a++) {
    if (g->pin_const_state[a] != FD_PCONST_FIXED || a < fn->n_params ||
        !fn_local_is_pinned(g, (uint32_t)a) ||
        local_live_bit(g->an.local_live_in, &g->an, 0u, a)) {
      g->pin_const_state[a] = FD_PCONST_NONE;
    }
  }
  return 0;
}

/* Spill caller-saved pinned locals that are live across a clobbering
 * instruction to their canonical local slots before lowering it; reload
 * them right after.  Pins holding a known constant skip the spill and are
 * rematerialised from an immediate instead.  Returns 1 when any pin needs
 * restoring. */
static int spill_caller_pins_before(EmitCtx *g, size_t pos,
                                    const LangIrInstr *in) {
  if (!instr_clobbers_pins(in) || g->local_pin == NULL) {
    return 0;
  }
  int any = 0;
  for (size_t a = 0; a < g->n_locals; a++) {
    unsigned char pin = g->local_pin[a];
    if (!pin_is_caller(pin)) {
      continue;
    }
    if (!local_live_bit(g->an.local_live_out, &g->an, pos, a)) {
      continue;
    }
    any = 1;
    uint64_t known = 0;
    if (pin_const_lookup(g, a, &known)) {
      continue;
    }
    fd_disp(g->fd, pin_store_mem_tpl(pin), fn_local_off(g, (uint32_t)a));
    g->fd->stats.local_register_spills++;
  }
  return any;
}

static void reload_caller_pins_after(EmitCtx *g, size_t pos,
                                     const LangIrInstr *in) {
  if (!instr_clobbers_pins(in) || g->local_pin == NULL) {
    return;
  }
  for (size_t a = 0; a < g->n_locals; a++) {
    unsigned char pin = g->local_pin[a];
    if (!pin_is_caller(pin)) {
      continue;
    }
    if (!local_live_bit(g->an.local_live_out, &g->an, pos, a)) {
      continue;
    }
    uint64_t known = 0;
    if (pin_const_lookup(g, a, &known)) {
      fd_imm64(g->fd, pin_imm_tpl(pin), known);
      g->fd->stats.rematerialized_local_pins++;
      continue;
    }
    fd_disp(g->fd, pin_load_mem_tpl(pin), fn_local_off(g, (uint32_t)a));
    g->fd->stats.local_register_reloads++;
  }
}

static void emit_frame_push(Fd *fd, size_t fi) {
  if (fd->failed || fd->frame_desc == NULL || fd->frame_desc[fi] == 0u) {
    return;
  }
  fd_emit_rip(fd, TPL_LEA_RIP_RDI, fd->frame_desc[fi]);
  fd_emit_call(fd, fd->shared_runtime ? "lang_rt_frame_push"
                                      : "__lang_frame_push");
}

static void emit_frame_pop(Fd *fd) {
  if (fd->failed) {
    return;
  }
  fd_emit_call(fd, fd->shared_runtime ? "lang_rt_frame_pop"
                                      : "__lang_frame_pop");
}

/* Native tail-position direct call lowering: flush cached slot values to the
 * frame, pop the shadow frame, reload arguments into ABI registers, restore
 * any dirty callee-saved registers and tail-jump to the callee.  Only
 * register-only scalar signatures are routed here by tailcall.h. */
static void emit_tail_user_call(EmitCtx *g, const LangIrInstr *in, size_t d) {
  Fd *fd = g->fd;
  const LangIrFunction *callee = &g->mod->funcs[in->a];
  size_t n = callee->n_params;
  size_t base = d - n;
  cache_flush(g);
  emit_frame_pop(fd);
  size_t gi = 0u;
  size_t xi = 0u;
  for (size_t k = 0u; k < n; k++) {
    uint32_t pt = callee->param_types[k];
    int32_t disp = fn_slot_off(g, base + k);
    if (pt == LIR_T_F64) {
      fd_disp(fd, TPL_MOV_RBP_TO_RAX, disp);
      fd_plain(fd, k_fp_arg_set[xi]);
      xi++;
    } else {
      fd_disp(fd, k_arg_load[gi], disp);
      gi++;
    }
  }
  for (size_t i = 0u; i < FD_CS_REGS; i++) {
    if (g->cs_dirty[i]) {
      fd_disp(fd, cs_load_tpl(i), fn_cs_save_off(g, i));
    }
  }
  char name[160];
  fn_symbol_name(g->mod, in->a, name, sizeof(name));
  fd_plain(fd, TPL_MOV_RSP_RBP);
  fd_plain(fd, TPL_POP_RBP);
  fd_emit_jmp_code(fd, name);
  fd->stats.tail_calls_native++;
}

static void emit_function(Fd *fd, const LangIrModule *mod, size_t fi) {
  const LangIrFunction *fn = &mod->funcs[fi];
  EmitCtx g;
  memset(&g, 0, sizeof(g));
  g.fd = fd;
  g.mod = mod;
  g.fn = fn;
  (void)lang_ir_range_proof_compute(mod, fn, &g.proof);
  g.n_locals = fn->n_locals;
  const char *saved_fn = fd->cur_fn;
  fd->cur_fn = fn->name;
  size_t start_off = fd->code.len;
  uint32_t decl_line = fn_decl_line(fn);
  size_t *label_pos = NULL;
  unsigned char *is_target = NULL;
  unsigned char *skip = NULL;
  size_t *local_low = NULL;
  size_t *local_high = NULL;
  size_t *inst_start = NULL;
  size_t *inst_end = NULL;
  unsigned char *clobber_spilled = NULL;
  if (analyze_function(fd, mod, fn, &g.an) != 0) {
    goto cleanup;
  }
  g.live_words = g.an.live_words;
  g.live_max_depth = g.an.max_depth;
  g.remat_cap = g.an.max_depth + 2u;
  g.remat_valid = (unsigned char *)FD_CALLOC(g.remat_cap, 1u);
  g.remat_val = (uint64_t *)FD_CALLOC(g.remat_cap, sizeof(uint64_t));
  g.slot_clean = (unsigned char *)FD_CALLOC(g.remat_cap, 1u);
  if (g.remat_valid == NULL || g.remat_val == NULL || g.slot_clean == NULL) {
    fd_fail(fd, "out of memory");
    goto cleanup;
  }
  size_t n_in = fn->n_instrs;
  size_t nl_lbl = fn->n_labels == 0 ? 1u : (size_t)fn->n_labels;
  size_t lwords = (fn->n_locals + 7u) / 8u;
  if (fn->n_locals > 0u) {
    local_low = (size_t *)FD_MALLOC(fn->n_locals * sizeof(size_t));
    local_high = (size_t *)FD_CALLOC(fn->n_locals, sizeof(size_t));
    if (local_low == NULL || local_high == NULL) {
      fd_fail(fd, "out of memory tracking local debug ranges");
      goto cleanup;
    }
    for (size_t i = 0u; i < fn->n_locals; i++) {
      local_low[i] = SIZE_MAX;
    }
  }
  if (n_in > 0u) {
    inst_start = (size_t *)FD_MALLOC(n_in * sizeof(size_t));
    inst_end = (size_t *)FD_MALLOC(n_in * sizeof(size_t));
    if (inst_start == NULL || inst_end == NULL) {
      fd_fail(fd, "out of memory tracking instruction debug ranges");
      goto cleanup;
    }
    for (size_t i = 0u; i < n_in; i++) {
      inst_start[i] = SIZE_MAX;
      inst_end[i] = SIZE_MAX;
    }
    if (lwords > 0u && n_in <= SIZE_MAX / lwords) {
      clobber_spilled = (unsigned char *)FD_CALLOC(n_in * lwords, 1u);
      if (clobber_spilled == NULL) {
        fd_fail(fd, "out of memory tracking caller-saved debug spills");
        goto cleanup;
      }
    }
  }
  if (n_in > 0) {
    label_pos = (size_t *)FD_MALLOC(nl_lbl * sizeof(size_t));
    is_target = (unsigned char *)FD_CALLOC(n_in, 1u);
    skip = (unsigned char *)FD_CALLOC(n_in, 1u);
    if (label_pos == NULL || is_target == NULL || skip == NULL) {
      fd_fail(fd, "out of memory");
      goto cleanup;
    }
    for (size_t l = 0; l < nl_lbl; l++) {
      label_pos[l] = SIZE_MAX;
    }
    for (size_t i = 0; i < n_in; i++) {
      if (fn->instrs[i].op == LIR_LABEL && fn->instrs[i].a < nl_lbl) {
        label_pos[fn->instrs[i].a] = i;
      }
    }
    for (size_t i = 0; i < n_in; i++) {
      LangIrOp op = fn->instrs[i].op;
      if (op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ) {
        if (fn->instrs[i].a < nl_lbl &&
            label_pos[fn->instrs[i].a] != SIZE_MAX) {
          is_target[label_pos[fn->instrs[i].a]] = 1u;
        }
      }
    }
  }
  if (allocate_local_registers(&g, label_pos) != 0 ||
      pin_const_init(&g) != 0) {
    goto cleanup;
  }
  if (fn->n_locals > SIZE_MAX - g.an.max_depth ||
      fn->n_locals + g.an.max_depth > SIZE_MAX - FD_CS_REGS ||
      fn->n_locals + g.an.max_depth + FD_CS_REGS > SIZE_MAX / 8u ||
      g.an.max_spill > SIZE_MAX / 8u) {
    fd_fail(fd, "frame size overflow");
    goto cleanup;
  }
  size_t region = 8u * (fn->n_locals + g.an.max_depth + FD_CS_REGS);
  size_t outsz = 8u * g.an.max_spill;
  if (region > SIZE_MAX - outsz) {
    fd_fail(fd, "frame size overflow");
    goto cleanup;
  }
  size_t total = 0;
  if (align_up_checked(region + outsz, 16u, &total) != 0 ||
      total > (size_t)INT32_MAX) {
    fd_fail(fd, "frame size overflow");
    goto cleanup;
  }
  g.framesize = (int32_t)total;
  g.epi_label = fd_label_new(fd);
  g.ulabels = (size_t *)FD_CALLOC(nl_lbl, sizeof(size_t));
  g.ulabel_def = (unsigned char *)FD_CALLOC(nl_lbl, 1u);
  if (g.ulabels == NULL || g.ulabel_def == NULL) {
    fd_fail(fd, "out of memory");
    goto cleanup;
  }
  for (uint32_t l = 0; l < fn->n_labels; l++) {
    g.ulabels[l] = fd_label_new(fd);
  }
  char sym[160];
  fn_symbol_name(mod, fi, sym, sizeof(sym));
  (void)fd_begin_code_ex(fd, sym, 1, 1);
  fd_plain(fd, TPL_PUSH_RBP);
  fd_plain(fd, TPL_MOV_RBP_RSP);
  if (g.framesize > 0) {
    fd_imm32(fd, TPL_SUB_RSP_IMM32, (uint32_t)g.framesize);
  }
  /* Prologue insertion point for callee-saved register saves.  Saves for
   * registers dirtied anywhere in the function are spliced in here after
   * lowering (see fd_apply_inserts) so early returns restore correctly and
   * functions that never touch RBX/R12/R13 pay zero code bytes. */
  size_t cs_insert_off = fd->code.len;
  /* Spill incoming arguments into local slots, or directly into the pinned
   * register home when the parameter local was allocated one. */
  size_t gi = 0;
  size_t xi = 0;
  size_t spill = 0;
  for (size_t k = 0; k < fn->n_params; k++) {
    int32_t ldisp = fn_local_off(&g, (uint32_t)k);
    unsigned char kp = fn_local_pin_code(&g, (uint32_t)k);
    if (fn->param_types[k] == LIR_T_F64) {
      if (xi < 8u) {
        fd_plain(fd, k_fp_param_load[xi]);
        xi++;
      } else {
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, (int32_t)(16u + 8u * spill));
        spill++;
      }
      if (kp != FD_PIN_NONE) {
        fd_plain(fd, pin_from_rax_tpl(kp));
        pin_note_write(&g, kp);
        fd->stats.local_register_stores++;
      } else {
        fd_disp(fd, TPL_MOV_RAX_TO_RBP, ldisp);
      }
    } else {
      if (gi < 6u) {
        if (kp != FD_PIN_NONE) {
          fd_plain(fd, pin_from_arg_tpl(kp, gi));
          pin_note_write(&g, kp);
          fd->stats.local_register_stores++;
        } else {
          fd_disp(fd, k_arg_store[gi], ldisp);
        }
        gi++;
      } else {
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, (int32_t)(16u + 8u * spill));
        spill++;
        if (kp != FD_PIN_NONE) {
          fd_plain(fd, pin_from_rax_tpl(kp));
          pin_note_write(&g, kp);
          fd->stats.local_register_stores++;
        } else {
          fd_disp(fd, TPL_MOV_RAX_TO_RBP, ldisp);
        }
      }
    }
  }
  emit_frame_push(fd, fi);
  for (size_t pos = 0; pos < n_in && !fd->failed; pos++) {
    size_t d = g.an.depth[pos];
    if (d == SIZE_MAX) {
      continue;
    }
    if (skip[pos] != 0u) {
      continue;
    }
    const LangIrInstr *in = &fn->instrs[pos];
    g.live_row = live_row_for(&g.an, g.an.live_out, pos);
    size_t line_off = fd->code.len;
    if (inst_start != NULL) {
      inst_start[pos] = line_off;
    }
    int clobber_spills = spill_caller_pins_before(&g, pos, in);
    if (clobber_spilled != NULL && g.local_pin != NULL &&
        instr_clobbers_pins(in)) {
      for (size_t a = 0u; a < fn->n_locals; a++) {
        unsigned char pin = g.local_pin[a];
        if (!pin_is_caller(pin) ||
            !local_live_bit(g.an.local_live_out, &g.an, pos, a)) {
          continue;
        }
        uint64_t known = 0u;
        if (pin_const_lookup(&g, a, &known)) {
          continue;
        }
        clobber_spilled[pos * lwords + (a >> 3)] |=
            (unsigned char)(1u << (a & 7u));
      }
    }

    /* Coalesced move elimination: a copy between two locals that share one
     * pinned register emits no code.  Cached operands below `d` stay valid;
     * stale entries for the slots the sequence would have written do not. */
    size_t copy_last = 0;
    if (match_pinned_self_copy(&g, pos, n_in, is_target, skip, d,
                               &copy_last)) {
      cache_discard_slot(&g, d);
      cache_discard_slot(&g, d + 1u);
      /* The destination local inherits the source's known constant. */
      size_t copy_st = copy_last == pos + 1u ? pos + 1u : pos + 2u;
      uint64_t copy_val = 0;
      int copy_known = pin_const_lookup(&g, in->a, &copy_val);
      pin_const_note(&g, fn->instrs[copy_st].a, copy_known, copy_val);
      for (size_t k = pos + 1u; k <= copy_last; k++) {
        skip[k] = 1u;
      }
      if (inst_end != NULL) {
        inst_end[pos] = fd->code.len;
      }
      if (local_low != NULL && in->a < fn->n_locals) {
        if (line_off < local_low[in->a]) local_low[in->a] = line_off;
        if (fd->code.len > local_high[in->a]) {
          local_high[in->a] = fd->code.len;
        }
      }
      fd->stats.local_register_moves_elided++;
      continue;
    }

    /* Pattern 0: plain local-to-local copy (or assignment expression
     * statement), emitted as a single copy-local template. */
    if (in->op == LIR_LOAD_LOCAL && in->a < fn->n_locals &&
        !fn_local_is_pinned(&g, in->a)) {
      const LangIrInstr *st = NULL;
      size_t last = 0;
      if (pos + 1u < n_in && !is_target[pos + 1u] && !skip[pos + 1u] &&
          g.an.depth[pos + 1u] == d + 1u &&
          fn->instrs[pos + 1u].op == LIR_STORE_LOCAL &&
          fn->instrs[pos + 1u].a < fn->n_locals &&
          !fn_local_is_pinned(&g, fn->instrs[pos + 1u].a)) {
        st = &fn->instrs[pos + 1u];
        last = pos + 1u;
      } else if (pos + 3u < n_in && !is_target[pos + 1u] &&
                 !is_target[pos + 2u] && !is_target[pos + 3u] &&
                 !skip[pos + 1u] && !skip[pos + 2u] && !skip[pos + 3u] &&
                 g.an.depth[pos + 1u] == d + 1u &&
                 g.an.depth[pos + 2u] == d + 2u &&
                 g.an.depth[pos + 3u] == d + 1u &&
                 fn->instrs[pos + 1u].op == LIR_DUP &&
                 fn->instrs[pos + 2u].op == LIR_STORE_LOCAL &&
                 fn->instrs[pos + 2u].a < fn->n_locals &&
                 !fn_local_is_pinned(&g, fn->instrs[pos + 2u].a) &&
                 fn->instrs[pos + 3u].op == LIR_POP) {
        st = &fn->instrs[pos + 2u];
        last = pos + 3u;
      }
      if (st != NULL) {
        (void)emit_fused_local_copy(
            &g, in, st, d, live_row_for(&g.an, g.an.live_out, last));
        for (size_t k = pos + 1u; k <= last; k++) {
          skip[k] = 1u;
        }
        if (!fd->failed && fd->code.len > line_off) {
          fd_record_line(fd, line_off, in->line, in->col);
        }
        if (inst_end != NULL) inst_end[pos] = fd->code.len;
        continue;
      }
    }

    /* Pattern 1 family: load-local source expression plus an assignment
     * store, either directly (`... STORE_LOCAL`) or as an expression
     * statement (`... DUP; STORE_LOCAL; POP`). */
    if (in->op == LIR_LOAD_LOCAL && in->a < fn->n_locals &&
        !fn_local_is_pinned(&g, in->a)) {
      const LangIrInstr *st = NULL;
      size_t last = 0;
      if (pos + 3u < n_in && !is_target[pos + 3u] &&
          !skip[pos + 3u] && g.an.depth[pos + 3u] == d + 1u &&
          fn->instrs[pos + 3u].op == LIR_STORE_LOCAL &&
          fn->instrs[pos + 3u].a < fn->n_locals &&
          !fn_local_is_pinned(&g, fn->instrs[pos + 3u].a)) {
        st = &fn->instrs[pos + 3u];
        last = pos + 3u;
      } else if (pos + 5u < n_in && !is_target[pos + 3u] &&
                 !is_target[pos + 4u] && !is_target[pos + 5u] &&
                 !skip[pos + 3u] && !skip[pos + 4u] && !skip[pos + 5u] &&
                 g.an.depth[pos + 3u] == d + 1u &&
                 g.an.depth[pos + 4u] == d + 2u &&
                 g.an.depth[pos + 5u] == d + 1u &&
                 fn->instrs[pos + 3u].op == LIR_DUP &&
                 fn->instrs[pos + 4u].op == LIR_STORE_LOCAL &&
                 fn->instrs[pos + 4u].a < fn->n_locals &&
                 !fn_local_is_pinned(&g, fn->instrs[pos + 4u].a) &&
                 fn->instrs[pos + 5u].op == LIR_POP) {
        st = &fn->instrs[pos + 4u];
        last = pos + 5u;
      }
      if (st != NULL && pos + 2u < last && !is_target[pos + 1u] &&
          !is_target[pos + 2u] && !skip[pos + 1u] && !skip[pos + 2u] &&
          g.an.depth[pos + 1u] == d + 1u &&
          g.an.depth[pos + 2u] == d + 2u) {
        const unsigned char *after_live =
            live_row_for(&g.an, g.an.live_out, last);
        int fused = 0;
        if (fn->instrs[pos + 1u].op == LIR_PUSH_I32 ||
            fn->instrs[pos + 1u].op == LIR_PUSH_I64 ||
            fn->instrs[pos + 1u].op == LIR_PUSH_U32 ||
            fn->instrs[pos + 1u].op == LIR_PUSH_U64) {
          fused = emit_fused_load_op_store(&g, in, &fn->instrs[pos + 1u],
                                           &fn->instrs[pos + 2u], st, d,
                                           after_live);
        } else if (fn->instrs[pos + 1u].op == LIR_LOAD_LOCAL &&
                   fn->instrs[pos + 1u].a < fn->n_locals &&
                   !fn_local_is_pinned(&g, fn->instrs[pos + 1u].a)) {
          fused = emit_fused_llos(&g, in, &fn->instrs[pos + 1u],
                                  &fn->instrs[pos + 2u], st, d, after_live);
        }
        if (fused) {
          for (size_t k = pos + 1u; k <= last; k++) {
            skip[k] = 1u;
          }
          if (!fd->failed && fd->code.len > line_off) {
            fd_record_line(fd, line_off, in->line, in->col);
          }
          if (inst_end != NULL) inst_end[pos] = fd->code.len;
          continue;
        }
      }
    }

    /* Pattern 1b: straight-line sequences starting at LOAD_LOCAL fused
     * into single memory-operand/compare/op/deref templates. */
    if (in->op == LIR_LOAD_LOCAL && !fn_local_is_pinned(&g, in->a)) {
      size_t last = pos;
      if (try_fused_local_start(&g, pos, n_in, is_target, skip, d, &last)) {
        for (size_t k = pos + 1u; k <= last; k++) {
          skip[k] = 1u;
        }
        if (!fd->failed && fd->code.len > line_off) {
          fd_record_line(fd, line_off, in->line, in->col);
        }
        if (inst_end != NULL) inst_end[pos] = fd->code.len;
        continue;
      }
    }

    /* Pattern 2: comparison feeding JZ/JNZ directly. */
    if (fd_is_compare_op(in->op) && pos + 1u < n_in &&
        !is_target[pos + 1u] && !skip[pos + 1u] &&
        g.an.depth[pos + 1u] == d - 1u && d >= 2u &&
        (fn->instrs[pos + 1u].op == LIR_JZ ||
         fn->instrs[pos + 1u].op == LIR_JNZ) &&
        fn->instrs[pos + 1u].a < fn->n_labels &&
        u_has_label(&g, fn->instrs[pos + 1u].a) &&
        !live_row_has(&g.an, g.an.live_out, pos + 1u, d - 2u)) {
      const LangIrInstr *br = &fn->instrs[pos + 1u];
      if (emit_compare_branch(&g, in, br, d, g.ulabels[br->a],
                              live_row_for(&g.an, g.an.live_out, pos + 1u))) {
        skip[pos + 1u] = 1u;
        if (!fd->failed && fd->code.len > line_off) {
          fd_record_line(fd, line_off, in->line, in->col);
        }
        if (inst_end != NULL) inst_end[pos] = fd->code.len;
        continue;
      }
    }

    switch (in->op) {
      case LIR_NOP:
        break;
      case LIR_LABEL:
        /* A label no branch targets is reached only by fallthrough, so the
         * cached state stays valid and needs no canonicalisation. */
        if (is_target[pos] != 0u) {
          cache_flush(&g);
          pin_const_join(&g);
        }
        if (in->a < fn->n_labels && g.ulabel_def[in->a] == 0u) {
          g.ulabel_def[in->a] = 1u;
          fd_label_def(fd, g.ulabels[in->a]);
        }
        break;
      case LIR_PUSH_I32: {
        int64_t v = (int64_t)(int32_t)in->i64;
        set_vconst(&g, d, (uint64_t)v);
        break;
      }
      case LIR_PUSH_I64:
        set_vconst(&g, d, (uint64_t)in->i64);
        break;
      case LIR_PUSH_U32:
        set_vconst(&g, d, (uint64_t)(uint32_t)in->u64);
        break;
      case LIR_PUSH_U64:
        set_vconst(&g, d, (uint64_t)in->u64);
        break;
      case LIR_PUSH_BOOL:
        set_vconst(&g, d, in->u64 != 0u ? 1u : 0u);
        break;
      case LIR_PUSH_F64: {
        uint64_t bits = 0;
        memcpy(&bits, &in->f64, sizeof(bits));
        set_vconst(&g, d, bits);
        break;
      }
      case LIR_PUSH_STR:
        if (in->a >= mod->n_strings) {
          fd_fail(fd, "string index out of range");
          break;
        }
        cache_discard_slot(&g, d);
        if (g.rax_valid && g.rax_slot != d && !g.rdx_valid &&
            !g.vconst_valid && slot_must_store(&g, g.rax_slot) &&
            fd_next_prefers_rdx(fn, &g.an, pos)) {
          fd_emit_rip(fd, TPL_LEA_RIP_RDX, fd->str_desc[in->a]);
          g.rdx_valid = 1;
          g.rdx_slot = d;
          fd->stats.accumulator_writes++;
        } else {
          make_rax_free(&g);
          fd_emit_rip(fd, TPL_LEA_RIP_RAX, fd->str_desc[in->a]);
          g.rax_valid = 1;
          g.rax_slot = d;
          g.rax_const_valid = 0;
          fd->stats.accumulator_writes++;
        }
        break;
      case LIR_FN_ADDR: {
        if (in->a >= mod->n_funcs) {
          fd_fail(fd, "function index out of range");
          break;
        }
        char fname[160];
        fn_symbol_name(mod, in->a, fname, sizeof(fname));
        cache_discard_slot(&g, d);
        evict_rax(&g);
        fd_emit_csym_rip(fd, TPL_LEA_RIP_RAX, fname);
        g.rax_valid = 1;
        g.rax_slot = d;
        g.rax_const_valid = 0;
        fd->stats.accumulator_writes++;
        break;
      }
      case LIR_LOAD_LOCAL:
        if (in->a >= fn->n_locals) {
          fd_fail(fd, "local index out of range");
          break;
        }
        if (fn_local_is_pinned(&g, in->a)) {
          unsigned char pin = g.local_pin[in->a];
          /* A RAX copy of a known constant is tagged as such, so calls and
           * fused stubs rematerialise it instead of preserving it. */
          uint64_t known_val = 0;
          int known = pin_const_lookup(&g, in->a, &known_val);
          cache_discard_slot(&g, d);
          if (g.rax_valid && g.rax_slot != d &&
              slot_must_store(&g, g.rax_slot)) {
            if (!g.rdx_valid) {
              fd_plain(fd, pin_to_dest_tpl(pin, TPL_MOV_RBP_TO_RDX));
              g.rdx_valid = 1;
              g.rdx_slot = d;
            } else if (!g.r8_valid) {
              fd_plain(fd, pin_to_dest_tpl(pin, TPL_MOV_RBP_TO_R8));
              g.r8_valid = 1;
              g.r8_slot = d;
              fd->stats.extra_register_writes++;
            } else if (!g.r9_valid) {
              fd_plain(fd, pin_to_dest_tpl(pin, TPL_MOV_RBP_TO_R9));
              g.r9_valid = 1;
              g.r9_slot = d;
              fd->stats.extra_register_writes++;
            } else {
              evict_rax(&g);
              fd_plain(fd, pin_to_dest_tpl(pin, TPL_MOV_RBP_TO_RAX));
              g.rax_valid = 1;
              g.rax_slot = d;
              g.rax_const_valid = known;
              g.rax_const = known_val;
            }
          } else {
            evict_rax(&g);
            fd_plain(fd, pin_to_dest_tpl(pin, TPL_MOV_RBP_TO_RAX));
            g.rax_valid = 1;
            g.rax_slot = d;
            g.rax_const_valid = known;
            g.rax_const = known_val;
          }
          fd->stats.local_register_loads++;
          if (pin_is_cs(pin)) {
            fd->stats.callee_register_reads++;
          }
          fd->stats.accumulator_writes++;
          break;
        }
        cache_discard_slot(&g, d);
        if (g.rax_valid && g.rax_slot != d &&
            slot_must_store(&g, g.rax_slot)) {
          if (!g.rdx_valid) {
            fd_disp(fd, TPL_MOV_RBP_TO_RDX, fn_local_off(&g, in->a));
            g.rdx_valid = 1;
            g.rdx_slot = d;
          } else if (!g.r8_valid) {
            fd_disp(fd, TPL_MOV_RBP_TO_R8, fn_local_off(&g, in->a));
            g.r8_valid = 1;
            g.r8_slot = d;
            fd->stats.extra_register_writes++;
          } else if (!g.r9_valid) {
            fd_disp(fd, TPL_MOV_RBP_TO_R9, fn_local_off(&g, in->a));
            g.r9_valid = 1;
            g.r9_slot = d;
            fd->stats.extra_register_writes++;
          } else {
            int ci = cs_find_free(&g);
            if (ci >= 0) {
              fd_disp(fd, cs_load_tpl((size_t)ci), fn_local_off(&g, in->a));
              cache_assign_cs(&g, (size_t)ci, d);
            } else {
              evict_rax(&g);
              fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_local_off(&g, in->a));
              g.rax_valid = 1;
              g.rax_slot = d;
              g.rax_const_valid = 0;
            }
          }
          fd->stats.accumulator_writes++;
        } else {
          evict_rax(&g);
          fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_local_off(&g, in->a));
          g.rax_valid = 1;
          g.rax_slot = d;
          g.rax_const_valid = 0;
          fd->stats.accumulator_writes++;
        }
        break;
      case LIR_STORE_LOCAL: {
        if (in->a >= fn->n_locals) {
          fd_fail(fd, "local index out of range");
          break;
        }
        size_t src = d - 1u;
        if (fn_local_is_pinned(&g, in->a)) {
          unsigned char pin = g.local_pin[in->a];
          int known = 0;
          uint64_t known_val = 0;
          if (g.vconst_valid && g.vconst_slot == src) {
            uint64_t v = g.vconst;
            known = 1;
            known_val = v;
            g.vconst_valid = 0;
            fd_imm64(fd, pin_imm_tpl(pin), v);
            fd->stats.accumulator_reads++;
          } else if (g.rdx_valid && g.rdx_slot == src) {
            g.rdx_valid = 0;
            fd_plain(fd, pin_from_rdx_tpl(pin));
            fd->stats.accumulator_reads++;
          } else if (g.r8_valid && g.r8_slot == src) {
            g.r8_valid = 0;
            fd_plain(fd, pin_from_r8_tpl(pin));
            fd->stats.accumulator_reads++;
            fd->stats.extra_register_reads++;
          } else if (g.r9_valid && g.r9_slot == src) {
            g.r9_valid = 0;
            fd_plain(fd, pin_from_r9_tpl(pin));
            fd->stats.accumulator_reads++;
            fd->stats.extra_register_reads++;
          } else if (g.rax_valid && g.rax_slot == src) {
            known = g.rax_const_valid;
            known_val = g.rax_const;
            g.rax_valid = 0;
            g.rax_const_valid = 0;
            fd_plain(fd, pin_from_rax_tpl(pin));
            fd->stats.accumulator_reads++;
          } else if (remat_lookup(&g, src, &known_val)) {
            /* The frame slot was never written for a remat record. */
            known = 1;
            g.remat_valid[src] = 0u;
            fd_imm64(fd, pin_imm_tpl(pin), known_val);
            fd->stats.accumulator_reads++;
            fd->stats.rematerialized_reads++;
          } else {
            int ci = cs_find_slot(&g, src);
            if (ci >= 0) {
              /* Move callee-saved cache value into the pin register without
               * clobbering a live cached RAX value. */
              fd_plain(fd, TPL_PUSH_RAX);
              fd_plain(fd, cs_to_dest((size_t)ci, TPL_MOV_RBP_TO_RAX));
              fd_plain(fd, pin_from_rax_tpl(pin));
              fd_plain(fd, TPL_POP_RAX);
              g.cs_valid[ci] = 0;
              fd->stats.accumulator_reads++;
              fd->stats.callee_register_reads++;
            } else {
              fd_disp(fd, pin_load_mem_tpl(pin), fn_slot_off(&g, src));
              fd->stats.slot_loads++;
            }
          }
          cache_discard_slot(&g, src);
          pin_const_note(&g, in->a, known, known_val);
          pin_note_write(&g, pin);
          fd->stats.local_register_stores++;
          break;
        }
        int32_t ldisp = fn_local_off(&g, in->a);
        if (g.vconst_valid && g.vconst_slot == src) {
          uint64_t v = g.vconst;
          g.vconst_valid = 0;
          g.fd->stats.accumulator_reads++;
          if (fd_const_fits_simm32(v)) {
            uint64_t imms[4] = {(uint64_t)(uint32_t)ldisp,
                                (uint32_t)v & 0xffffffffu, 0, 0};
            (void)fd_emit_raw4(fd, TPL_MOV_IMM32_TO_RBP, imms);
            fd->stats.slot_stores++;
          } else {
            evict_rax(&g);
            emit_imm_rax(&g, v);
            fd_disp(fd, TPL_MOV_RAX_TO_RBP, ldisp);
            fd->stats.slot_stores++;
          }
        } else if (g.rdx_valid && g.rdx_slot == src) {
          g.rdx_valid = 0;
          g.fd->stats.accumulator_reads++;
          fd_disp(fd, TPL_MOV_RDX_TO_RBP, ldisp);
          fd->stats.slot_stores++;
        } else {
          int ci = cs_find_slot(&g, src);
          if (ci >= 0) {
            g.cs_valid[ci] = 0;
            g.fd->stats.accumulator_reads++;
            g.fd->stats.callee_register_reads++;
            fd_disp(fd, cs_store_tpl((size_t)ci), ldisp);
            fd->stats.slot_stores++;
          } else {
            emit_load_slot_rax(&g, src);
            g.rax_valid = 0;
            g.rax_const_valid = 0;
            if (g.vconst_valid && g.vconst_slot == src) {
              g.vconst_valid = 0;
            }
            if (g.rdx_valid && g.rdx_slot == src) {
              g.rdx_valid = 0;
            }
            fd_disp(fd, TPL_MOV_RAX_TO_RBP, ldisp);
            fd->stats.slot_stores++;
          }
        }
        cache_drop_cs_slot(&g, src);
        break;
      }
      case LIR_LOAD_GLOBAL:
        if (in->a >= mod->n_globals) {
          fd_fail(fd, "global index out of range");
          break;
        }
        cache_discard_slot(&g, d);
        if (g.rax_valid && g.rax_slot != d && !g.rdx_valid &&
            !g.vconst_valid && slot_must_store(&g, g.rax_slot) &&
            fd_next_prefers_rdx(fn, &g.an, pos)) {
          if (pos > 0u && g.rax_slot + 1u == d &&
              fn->instrs[pos - 1u].op == LIR_LOAD_GLOBAL &&
              fn->instrs[pos - 1u].a == in->a) {
            /* `g op g`: RAX already holds this global's value. */
            fd_plain(fd, TPL_MOV_RDX_RAX);
            fd->stats.global_loads_forwarded++;
          } else {
            fd_emit_rip(fd, TPL_MOV_RIP_TO_RDX, fd->global_off[in->a]);
          }
          g.rdx_valid = 1;
          g.rdx_slot = d;
          fd->stats.accumulator_writes++;
        } else {
          make_rax_free(&g);
          fd_emit_rip(fd, TPL_MOV_RIP_TO_RAX, fd->global_off[in->a]);
          g.rax_valid = 1;
          g.rax_slot = d;
          g.rax_const_valid = 0;
          fd->stats.accumulator_writes++;
        }
        break;
      case LIR_STORE_GLOBAL: {
        if (in->a >= mod->n_globals) {
          fd_fail(fd, "global index out of range");
          break;
        }
        size_t src = d - 1u;
        /* Where the stored value still lives after the store. */
        int stored_in_rdx = 0;
        int stored_known = 0;
        uint64_t stored_val = 0;
        if (g.vconst_valid && g.vconst_slot == src) {
          uint64_t v = g.vconst;
          stored_known = 1;
          stored_val = v;
          g.vconst_valid = 0;
          g.fd->stats.accumulator_reads++;
          if (fd_const_fits_simm32(v)) {
            fd_emit_rip_imm32(fd, TPL_MOV_IMM32_TO_RIP,
                              fd->global_off[in->a],
                              (uint32_t)v & 0xffffffffu);
            fd->stats.slot_stores++;
          } else {
            evict_rax(&g);
            emit_imm_rax(&g, v);
            fd_emit_rip(fd, TPL_MOV_RAX_TO_RIP, fd->global_off[in->a]);
            fd->stats.slot_stores++;
          }
        } else if (g.rdx_valid && g.rdx_slot == src) {
          g.rdx_valid = 0;
          stored_in_rdx = 1;
          g.fd->stats.accumulator_reads++;
          fd_emit_rip(fd, TPL_MOV_RDX_TO_RIP, fd->global_off[in->a]);
          fd->stats.slot_stores++;
        } else {
          emit_load_slot_rax(&g, src);
          g.rax_valid = 0;
          g.rax_const_valid = 0;
          if (g.vconst_valid && g.vconst_slot == src) {
            g.vconst_valid = 0;
          }
          if (g.rdx_valid && g.rdx_slot == src) {
            g.rdx_valid = 0;
          }
          fd_emit_rip(fd, TPL_MOV_RAX_TO_RIP, fd->global_off[in->a]);
          fd->stats.slot_stores++;
        }
        cache_drop_cs_slot(&g, src);
        /* Store-to-load forwarding: `STORE g; [POP;] LOAD g` reuses the value
         * just stored.  No label can sit between the matched instructions. */
        size_t ld = pos + 1u;
        if (ld < n_in && fn->instrs[ld].op == LIR_POP) {
          ld++;
        }
        if (ld < n_in && fn->instrs[ld].op == LIR_LOAD_GLOBAL &&
            fn->instrs[ld].a == in->a && g.an.depth[ld] != SIZE_MAX &&
            skip[pos + 1u] == 0u && skip[ld] == 0u) {
          size_t dst = g.an.depth[ld];
          cache_drop_from(&g, dst);
          if (stored_known) {
            set_vconst(&g, dst, stored_val);
          } else {
            if (stored_in_rdx) {
              g.rdx_valid = 1;
              g.rdx_slot = dst;
            } else {
              g.rax_valid = 1;
              g.rax_slot = dst;
              g.rax_const_valid = 0;
            }
            fd->stats.accumulator_writes++;
          }
          for (size_t k = pos + 1u; k <= ld; k++) {
            skip[k] = 1u;
          }
          fd->stats.global_loads_forwarded++;
        }
        break;
      }
      case LIR_ARRAY_NEW: {
        preflush_canonical(&g, pos);
        uint32_t count = in->a;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        uint64_t words = lang_ir_native_array_words(mod, in->type, count);
        uint64_t bytes = 8u * (words == 0u ? 1u : words);
        fd_imm64(fd, TPL_MOV_IMM64_RDI, bytes);
        fd_emit_alloc_call(fd);
        fd_plain(fd, TPL_MOV_R8_RAX);
        for (uint32_t k = 0; k < count; k++) {
          emit_load_slot(&g, d - (size_t)count + (size_t)k,
                         TPL_MOV_RBP_TO_RAX);
          fd_store_r8_cell(fd, 0, elem,
                           (int32_t)((uint64_t)k * (uint64_t)elem.width));
        }
        fd_disp(fd, TPL_MOV_R8_TO_RBP, fn_slot_off(&g, d - (size_t)count));
        break;
      }
      case LIR_ARRAY_GET: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RCX);
        emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RAX);
        if (!fd_proof_elide(&g, in, LANG_IR_PROOF_INDEX_BOUNDS)) {
          emit_bounds_check_imm(&g, len);
        }
        if (elem.shift > 0u) {
          fd_imm8(fd, TPL_SHL_RAX_IMM8, elem.shift);
        }
        fd_plain(fd, TPL_ADD_RAX_RCX);
        fd_load_cell_ptr(fd, elem);
        cache_set_result(&g, d - 2u);
        break;
      }
      case LIR_ARRAY_SET: {
        preflush_canonical(&g, pos);
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        uint64_t words = lang_ir_native_array_words(mod, in->type, len);
        emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RAX);
        if (!fd_proof_elide(&g, in, LANG_IR_PROOF_INDEX_BOUNDS)) {
          emit_bounds_check_imm(&g, len);
        }
        uint64_t bytes = 8u * (words == 0u ? 1u : words);
        fd_imm64(fd, TPL_MOV_IMM64_RDI, bytes);
        fd_emit_alloc_call(fd);
        fd_plain(fd, TPL_MOV_R8_RAX);
        emit_load_slot(&g, d - 3u, TPL_MOV_RBP_TO_RCX);
        for (uint64_t k = 0; k < words; k++) {
          fd_disp(fd, TPL_MOV_RCX_DISP_TO_RAX, (int32_t)(8u * (size_t)k));
          fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, (int32_t)(8u * (size_t)k));
        }
        emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RAX);
        if (elem.shift > 0u) {
          fd_imm8(fd, TPL_SHL_RAX_IMM8, elem.shift);
        }
        fd_plain(fd, TPL_ADD_RAX_R8);
        emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RDX);
        fd_store_rax_mem_cell(fd, elem);
        fd_disp(fd, TPL_MOV_R8_TO_RBP, fn_slot_off(&g, d - 3u));
        break;
      }
      case LIR_STRUCT_NEW: {
        preflush_canonical(&g, pos);
        uint32_t count = in->a;
        uint64_t words = lang_ir_native_struct_words(mod, in->type);
        uint64_t bytes = 8u * (words == 0u ? 1u : words);
        fd_imm64(fd, TPL_MOV_IMM64_RDI, bytes);
        fd_emit_alloc_call(fd);
        fd_plain(fd, TPL_MOV_R8_RAX);
        for (uint32_t k = 0; k < count; k++) {
          emit_load_slot(&g, d - (size_t)count + (size_t)k,
                         TPL_MOV_RBP_TO_RAX);
          LangIrNativeSlot slot = lang_ir_native_field(mod, in->type, k);
          fd_store_r8_cell(fd, 0, slot, (int32_t)slot.offset);
        }
        fd_disp(fd, TPL_MOV_R8_TO_RBP, fn_slot_off(&g, d - (size_t)count));
        break;
      }
      case LIR_STRUCT_GET: {
        LangIrNativeSlot slot = lang_ir_native_field(mod, in->type, in->a);
        emit_load_slot_rax(&g, d - 1u);
        fd_load_cell_disp(fd, slot, (int32_t)slot.offset);
        cache_set_result(&g, d - 1u);
        break;
      }
      case LIR_STRUCT_SET: {
        preflush_canonical(&g, pos);
        uint64_t words = lang_ir_native_struct_words(mod, in->type);
        uint64_t bytes = 8u * (words == 0u ? 1u : words);
        fd_imm64(fd, TPL_MOV_IMM64_RDI, bytes);
        fd_emit_alloc_call(fd);
        fd_plain(fd, TPL_MOV_R8_RAX);
        emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RCX);
        for (uint64_t k = 0; k < words; k++) {
          fd_disp(fd, TPL_MOV_RCX_DISP_TO_RAX, (int32_t)(8u * (size_t)k));
          fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, (int32_t)(8u * (size_t)k));
        }
        emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RDX);
        LangIrNativeSlot slot = lang_ir_native_field(mod, in->type, in->a);
        fd_store_r8_cell(fd, 1, slot, (int32_t)slot.offset);
        fd_disp(fd, TPL_MOV_R8_TO_RBP, fn_slot_off(&g, d - 2u));
        break;
      }
      case LIR_BOX_NEW: {
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_imm64(fd, TPL_MOV_IMM64_RDI, BOX_HEADER_BYTES + 8u);
        fd_emit_alloc_call(fd);
        fd_plain(fd, TPL_MOV_R8_RAX);
        fd_imm64(fd, TPL_MOV_IMM64_RAX, BOX_CELL_MAGIC);
        fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 0);
        emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RAX);
        fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, (int32_t)BOX_HEADER_BYTES);
        fd_imm32(fd, TPL_ADD_R8_IMM32, BOX_HEADER_BYTES);
        fd_plain(fd, TPL_MOV_RAX_R8);
        cache_set_result(&g, d - 1u);
        break;
      }
      case LIR_BOX_GET:
        emit_load_slot_rax(&g, d - 1u);
        fd_disp(fd, TPL_MOV_RAX_DISP_TO_RAX, 0);
        cache_set_result(&g, d - 1u);
        break;
      case LIR_BOX_SET:
        preflush_canonical(&g, pos);
        emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RCX);
        emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RAX);
        fd_plain(fd, TPL_MOV_RAX_TO_RCX_MEM);
        emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RAX);
        cache_set_result(&g, d - 2u);
        break;
      case LIR_BOX_FREE:
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, d - 1u));
        fd_plain(fd, TPL_TEST_RAX_RAX);
        fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
        fd_imm32(fd, TPL_SUB_RAX_IMM32, BOX_HEADER_BYTES);
        fd_plain(fd, TPL_XOR_EDX_EDX);
        fd_plain(fd, TPL_MOV_RDX_TO_RAX_MEM);
        if (fd->shared_runtime) {
          fd_plain(fd, TPL_MOV_RDI_RAX);
          fd_emit_call(fd, "lang_rt_free");
        }
        break;
      case LIR_LADDR_LOCAL:
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_disp(fd, TPL_LEA_RAX_RBP_DISP, fn_local_off(&g, in->a));
        cache_set_result(&g, d);
        break;
      case LIR_LADDR_GLOBAL:
        if (in->a >= mod->n_globals) {
          fd_fail(fd, "global index out of range");
          break;
        }
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_emit_rip(fd, TPL_LEA_RIP_RAX, fd->global_off[in->a]);
        cache_set_result(&g, d);
        break;
      case LIR_LFIELD_ADDR: {
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, d - 1u));
        fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
        uint64_t foff = lang_ir_native_field(mod, in->type, in->a).offset;
        if (foff != 0u) {
          fd_imm32(fd, TPL_ADD_RAX_IMM32, (uint32_t)foff);
        }
        cache_set_result(&g, d - 1u);
        break;
      }
      case LIR_LARRAY_ADDR: {
        const LangIrType *t = &mod->types[in->type];
        uint64_t len = t->len < 0 ? 0u : (uint64_t)t->len;
        LangIrNativeSlot elem = lang_ir_native_elem(mod, in->type);
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_disp(fd, TPL_MOV_RBP_TO_RCX, fn_slot_off(&g, d - 2u));
        fd_plain(fd, TPL_MOV_RCX_PTR_TO_RCX);
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, d - 1u));
        if (!fd_proof_elide(&g, in, LANG_IR_PROOF_INDEX_BOUNDS)) {
          fd_imm64(fd, TPL_MOV_IMM64_RDX, len);
          fd_plain(fd, TPL_CMP_RAX_RDX);
          fd_emit_label(fd, TPL_JAE_REL32, fd->lbl_trap_r0001);
        }
        if (elem.shift > 0u) {
          fd_imm8(fd, TPL_SHL_RAX_IMM8, elem.shift);
        }
        fd_plain(fd, TPL_ADD_RAX_RCX);
        cache_set_result(&g, d - 2u);
        break;
      }
      case LIR_PTR_LOAD:
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, d - 1u));
        fd_plain(fd, TPL_TEST_RAX_RAX);
        fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_null);
        fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
        cache_set_result(&g, d - 1u);
        break;
      case LIR_PTR_STORE:
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, d - 2u));
        fd_plain(fd, TPL_TEST_RAX_RAX);
        fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_null);
        fd_disp(fd, TPL_MOV_RBP_TO_RDX, fn_slot_off(&g, d - 1u));
        fd_plain(fd, TPL_MOV_RDX_TO_RAX_MEM);
        fd_plain(fd, TPL_MOV_RAX_RDX);
        cache_set_result(&g, d - 2u);
        break;
      case LIR_VIEW_NEW: {
        uint64_t kind = in->u64;
        size_t rslot = d - 2u;
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_imm64(fd, TPL_MOV_IMM64_RDI, VIEW_DESC_BYTES);
        fd_emit_alloc_call(fd);
        fd_plain(fd, TPL_MOV_R8_RAX);
        emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RAX);
        fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 0);
        fd_imm64(fd, TPL_MOV_IMM64_RAX, (uint64_t)in->a);
        fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 8);
        if (kind == VIEW_KIND_INHERIT) {
          fd_disp(fd, TPL_MOV_RBP_TO_RDX, fn_slot_off(&g, d - 2u));
          fd_plain(fd, TPL_TEST_RDX_RDX);
          fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
          fd_plain(fd, TPL_MOV_RDX_DISP8_16_TO_RCX);
          fd_plain(fd, TPL_MOV_RAX_RCX);
          fd_imm32(fd, TPL_AND_RAX_IMM32,
                   (uint32_t)(int32_t)~(int32_t)VIEW_FLAG_MUT);
          if (in->b != 0u) {
            fd_imm32(fd, TPL_OR_RAX_IMM32, VIEW_FLAG_MUT);
          }
          fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 16);
          fd_plain(fd, TPL_MOV_RDX_DISP8_24_TO_RCX);
          fd_plain(fd, TPL_MOV_RAX_RCX);
          fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 24);
        } else {
          uint64_t flags = (kind << VIEW_KIND_SHIFT) |
                           (in->b != 0u ? VIEW_FLAG_MUT : 0u);
          fd_imm64(fd, TPL_MOV_IMM64_RAX, flags);
          fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 16);
          if (kind == VIEW_KIND_BOX) {
            emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RAX);
            fd_plain(fd, TPL_TEST_RAX_RAX);
            fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
            fd_imm32(fd, TPL_SUB_RAX_IMM32, BOX_HEADER_BYTES);
            fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 24);
          } else if (kind == VIEW_KIND_LOCAL) {
            emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RAX);
            fd_plain(fd, TPL_TEST_RAX_RAX);
            fd_emit_label(fd, TPL_JE_REL32, fd->lbl_trap_dangling_view);
            fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 24);
          } else {
            fd_plain(fd, TPL_XOR_EAX_EAX);
            fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32, 24);
          }
        }
        fd_plain(fd, TPL_MOV_RAX_R8);
        cache_set_result(&g, rslot);
        break;
      }
      case LIR_VIEW_GET:
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_view_validate(&g, d - 1u, 0);
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, d - 1u));
        fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
        fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
        cache_set_result(&g, d - 1u);
        break;
      case LIR_VIEW_SET:
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_view_validate(&g, d - 2u, 1);
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, d - 1u));
        fd_disp(fd, TPL_MOV_RBP_TO_RCX, fn_slot_off(&g, d - 2u));
        fd_plain(fd, TPL_MOV_RCX_PTR_TO_RCX);
        fd_plain(fd, TPL_MOV_RAX_TO_RCX_MEM);
        cache_set_result(&g, d - 2u);
        break;
      case LIR_VIEW_TARGET:
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_view_validate(&g, d - 1u, in->a != 0u);
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, d - 1u));
        fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
        cache_set_result(&g, d - 1u);
        break;
      case LIR_VIEW_INDEX_ADDR:
      case LIR_VIEW_INDEX_GET:
      case LIR_VIEW_INDEX_SET: {
        size_t hslot = d - 2u;
        size_t islot = d - 1u;
        if (in->op == LIR_VIEW_INDEX_SET) {
          hslot = d - 3u;
          islot = d - 2u;
        }
        int require_mut = in->op == LIR_VIEW_INDEX_SET ||
                          (in->op == LIR_VIEW_INDEX_ADDR && in->a != 0u);
        preflush_canonical(&g, pos);
        cache_drop(&g);
        fd_view_validate(&g, hslot, require_mut);
        fd_disp(fd, TPL_MOV_RBP_TO_R8, fn_slot_off(&g, hslot));
        fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, islot));
        fd_plain(fd, TPL_MOV_R8_DISP8_8_TO_RCX);
        fd_plain(fd, TPL_CMP_RAX_RCX);
        fd_emit_label(fd, TPL_JAE_REL32, fd->lbl_trap_r0001);
        fd_plain(fd, TPL_MOV_R8_MEM_TO_RCX);
        fd_plain(fd, TPL_MOV_RCX_PTR_TO_RCX);
        fd_imm8(fd, TPL_SHL_RAX_IMM8, 3u);
        fd_plain(fd, TPL_ADD_RAX_RCX);
        if (in->op == LIR_VIEW_INDEX_ADDR) {
          cache_set_result(&g, hslot);
        } else if (in->op == LIR_VIEW_INDEX_GET) {
          fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
          cache_set_result(&g, hslot);
        } else {
          fd_disp(fd, TPL_MOV_RBP_TO_RDX, fn_slot_off(&g, d - 1u));
          fd_plain(fd, TPL_MOV_RDX_TO_RAX_MEM);
          fd_plain(fd, TPL_MOV_RAX_RDX);
          cache_set_result(&g, hslot);
        }
        break;
      }
      case LIR_ENUM_NEW: {
        preflush_canonical(&g, pos);
        uint32_t variant = in->a;
        uint32_t payload = in->b;
        int packing = lang_ir_enum_packing(mod, in->type);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          cache_drop(&g);
          int pv = lang_ir_enum_niche_payload(mod, in->type);
          if ((int)variant == pv && payload == 1u) {
            emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RAX);
          } else {
            fd_imm64(fd, TPL_MOV_IMM64_RAX, 0u);
          }
          fd_disp(fd, TPL_MOV_RAX_TO_RBP, fn_slot_off(&g, d - (size_t)payload));
          break;
        }
        if (packing != LANG_IR_ENUM_PACK_NONE) {
          cache_drop(&g);
          unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
          uint64_t base = tshift >= 64u ? 0u
                          : ((uint64_t)variant << tshift);
          fd_imm64(fd, TPL_MOV_IMM64_RAX, base);
          for (uint32_t k = 0; k < payload; k++) {
            unsigned pwidth = lang_ir_enum_payload_width(
                mod, in->type, variant, k);
            if (pwidth == 0u) {
              pwidth = 32u;
            }
            unsigned pshift = lang_ir_enum_payload_shift(mod, in->type,
                                                         variant, k);
            emit_load_slot(&g, d - (size_t)payload + (size_t)k,
                           TPL_MOV_RBP_TO_RCX);
            fd_enum_mask_rcx(fd, pwidth);
            if (pshift > 0u && pshift < 64u) {
              fd_imm8(fd, TPL_SHL_RCX_IMM8, (uint8_t)pshift);
            }
            fd_plain(fd, TPL_OR_RAX_RCX);
          }
          fd_disp(fd, TPL_MOV_RAX_TO_RBP, fn_slot_off(&g, d - (size_t)payload));
          break;
        }
        uint32_t total_p = enum_total_payloads(mod, in->type);
        uint32_t prefix = enum_variant_prefix(mod, in->type, variant);
        uint64_t bytes = 8u * (uint64_t)(1u + total_p);
        fd_imm64(fd, TPL_MOV_IMM64_RDI, bytes);
        fd_emit_alloc_call(fd);
        fd_plain(fd, TPL_MOV_R8_RAX);
        fd_imm64(fd, TPL_MOV_IMM64_RAX, (uint64_t)variant);
        fd_plain(fd, TPL_MOV_RAX_TO_R8_MEM);
        for (uint32_t k = 0; k < payload; k++) {
          emit_load_slot(&g, d - (size_t)payload + (size_t)k,
                         TPL_MOV_RBP_TO_RAX);
          fd_disp(fd, TPL_MOV_RAX_TO_R8_DISP32,
                  (int32_t)(8u * (size_t)(1u + prefix + k)));
        }
        fd_disp(fd, TPL_MOV_R8_TO_RBP, fn_slot_off(&g, d - (size_t)payload));
        break;
      }
      case LIR_ENUM_TAG: {
        int packing = lang_ir_enum_packing(mod, in->type);
        emit_load_slot_rax(&g, d - 1u);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          fd_enum_niche_tag(fd, mod, in->type);
        } else if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned tshift = lang_ir_enum_tag_shift(mod, in->type);
          if (tshift >= 64u) {
            fd_imm64(fd, TPL_MOV_IMM64_RAX, 0u);
          } else if (tshift > 0u) {
            fd_imm8(fd, TPL_SHR_RAX_IMM8, (uint8_t)tshift);
          }
        } else {
          fd_plain(fd, TPL_MOV_RAX_PTR_TO_RAX);
          fd_plain(fd, TPL_MOVSXD_RAX_EAX);
        }
        cache_set_result(&g, d - 1u);
        break;
      }
      case LIR_ENUM_PAYLOAD: {
        int packing = lang_ir_enum_packing(mod, in->type);
        emit_load_slot_rax(&g, d - 1u);
        if (packing == LANG_IR_ENUM_PACK_NICHE64) {
          cache_set_result(&g, d - 1u);
          break;
        }
        if (packing != LANG_IR_ENUM_PACK_NONE) {
          unsigned pshift = lang_ir_enum_payload_shift(mod, in->type,
                                                       in->a, in->b);
          if (pshift >= 64u) {
            fd_imm64(fd, TPL_MOV_IMM64_RAX, 0u);
          } else if (pshift > 0u) {
            fd_imm8(fd, TPL_SHR_RAX_IMM8, (uint8_t)pshift);
          }
          fd_enum_decode_payload(fd, mod, in->type, in->a, in->b);
          cache_set_result(&g, d - 1u);
          break;
        }
        uint32_t prefix = enum_variant_prefix(mod, in->type, in->a);
        fd_disp(fd, TPL_MOV_RAX_DISP_TO_RAX,
                (int32_t)(8u * (size_t)(1u + prefix + in->b)));
        cache_set_result(&g, d - 1u);
        break;
      }
      case LIR_STR_LEN:
        if (fd->shared_runtime) {
          emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RDI);
          cache_prepare_call(&g, d - 1u);
          fd_plain(fd, TPL_MOV_RDI_MEM_TO_R8);
          fd_plain(fd, TPL_MOV_RDI_DISP8_8_TO_RAX);
          fd_plain(fd, TPL_MOV_RSI_RAX);
          fd_plain(fd, TPL_MOV_RDI_R8);
          fd_emit_call(fd, "lang_rt_str_len");
          fd_plain(fd, TPL_MOV_EAX_EAX);
        } else {
          emit_load_slot_rax(&g, d - 1u);
          fd_plain(fd, TPL_MOV_RAX_DISP8_8_TO_RAX);
          fd_plain(fd, TPL_MOV_EAX_EAX);
        }
        cache_set_result(&g, d - 1u);
        break;
      case LIR_STR_GET:
        emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RCX);
        emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RAX);
        if (!fd_proof_elide(&g, in, LANG_IR_PROOF_STR_BOUNDS)) {
          evict_rdx(&g);
          fd_plain(fd, TPL_MOV_RCX_DISP8_8_TO_RDX);
          fd_plain(fd, TPL_CMP_RAX_RDX);
          fd_emit_label(fd, TPL_JAE_REL32, fd->lbl_trap_r0001);
        }
        fd_plain(fd, TPL_MOV_RCX_PTR_TO_RCX);
        fd_plain(fd, TPL_ADD_RAX_RCX);
        fd_plain(fd, TPL_MOVZX_EAX_RAX_PTR);
        cache_set_result(&g, d - 2u);
        break;
      case LIR_CAST: {
        uint32_t src_type = g.an.top[pos];
        emit_load_slot_rax(&g, d - 1u);
        evict_rdx(&g);
        emit_cast_value(&g, in, src_type);
        cache_set_result(&g, d - 1u);
        break;
      }
      case LIR_NEG:
        emit_load_slot_rax(&g, d - 1u);
        if (in->type == LIR_T_F64) {
          fd_imm64(fd, TPL_MOV_IMM64_RCX, 0x8000000000000000ULL);
          fd_plain(fd, TPL_XOR_RAX_RCX);
        } else {
          uint32_t ty = in->type;
          int is64 = ty == LIR_T_I64 || ty == LIR_T_U64;
          int is_signed = lang_ir_type_is_signed(mod, ty);
          if (fd->shared_runtime && is_signed) {
            emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RDI);
            cache_prepare_call(&g, d - 1u);
            fd_emit_call(fd, is64 ? "lang_rt_neg_i64" : "lang_rt_neg_i32");
          } else {
            fd_plain(fd, is64 ? TPL_NEG_RAX : TPL_NEG_EAX);
            if (is_signed) {
              fd_emit_label(fd, TPL_JO_REL32, fd->lbl_trap_r0002);
            }
            if (!is64 && is_signed) {
              fd_plain(fd, TPL_MOVSXD_RAX_EAX);
            }
          }
        }
        cache_set_result(&g, d - 1u);
        break;
      case LIR_NOT:
        emit_load_slot_rax(&g, d - 1u);
        fd_imm32(fd, TPL_XOR_EAX_IMM32, 1u);
        cache_set_result(&g, d - 1u);
        break;
      case LIR_BITNOT: {
        uint32_t ty = in->type;
        int is64 = ty == LIR_T_I64 || ty == LIR_T_U64;
        int is_signed = lang_ir_type_is_signed(mod, ty);
        emit_load_slot_rax(&g, d - 1u);
        fd_plain(fd, is64 ? TPL_NOT_RAX : TPL_NOT_EAX);
        if (!is64 && is_signed) {
          fd_plain(fd, TPL_MOVSXD_RAX_EAX);
        }
        cache_set_result(&g, d - 1u);
        break;
      }
      case LIR_ADD:
        if (in->type == LIR_T_STR) {
          emit_load_slot(&g, d - 2u, TPL_MOV_RBP_TO_RDI);
          emit_load_slot(&g, d - 1u, TPL_MOV_RBP_TO_RSI);
          cache_prepare_call(&g, d - 2u);
          fd_emit_call(fd, "__lang_rt_str_concat");
        } else if (in->type == LIR_T_F64) {
          emit_load_binop_operands(&g, d - 2u, d - 1u);
          emit_f64_binop(&g, LIR_ADD);
        } else {
          emit_int_binop_operands(&g, in, d - 2u, d - 1u);
        }
        cache_set_result(&g, d - 2u);
        break;
      case LIR_SUB:
      case LIR_MUL:
      case LIR_DIV:
        if (in->type == LIR_T_F64) {
          emit_load_binop_operands(&g, d - 2u, d - 1u);
          emit_f64_binop(&g, in->op);
        } else {
          emit_int_binop_operands(&g, in, d - 2u, d - 1u);
        }
        cache_set_result(&g, d - 2u);
        break;
      case LIR_MOD:
      case LIR_BITAND:
      case LIR_BITOR:
      case LIR_BITXOR:
      case LIR_SHL:
      case LIR_SHR:
        emit_int_binop_operands(&g, in, d - 2u, d - 1u);
        cache_set_result(&g, d - 2u);
        break;
      case LIR_EQ:
      case LIR_NE:
      case LIR_LT:
      case LIR_LE:
      case LIR_GT:
      case LIR_GE:
        emit_compare(&g, in, d - 2u, d - 1u);
        cache_set_result(&g, d - 2u);
        break;
      case LIR_DUP: {
        size_t s = d - 1u;
        size_t dst = d;
        uint64_t dup_val = 0;
        cache_discard_slot(&g, dst);
        if (g.vconst_valid && g.vconst_slot == s) {
          uint64_t val = g.vconst;
          if (slot_must_store(&g, s)) {
            emit_const_store_slot(&g, s, val);
          } else {
            fd->stats.slot_stores_elided++;
          }
          if (g.vconst_valid && g.vconst_slot == dst) {
            g.vconst_valid = 0;
          }
          g.vconst_valid = 1;
          g.vconst_slot = dst;
          g.vconst = val;
          fd->stats.accumulator_writes++;
        } else if (g.rdx_valid && g.rdx_slot == s) {
          if (slot_must_store(&g, s)) {
            fd_disp(fd, TPL_MOV_RDX_TO_RBP, fn_slot_off(&g, s));
            fd->stats.slot_stores++;
          } else {
            fd->stats.slot_stores_elided++;
          }
          if (g.vconst_valid && g.vconst_slot == dst) {
            g.vconst_valid = 0;
          }
          if (g.rax_valid && g.rax_slot == dst) {
            g.rax_valid = 0;
            g.rax_const_valid = 0;
          }
          g.rdx_valid = 1;
          g.rdx_slot = dst;
          fd->stats.accumulator_writes++;
        } else if (g.rax_valid && g.rax_slot == s) {
          int was_const = g.rax_const_valid;
          uint64_t cval = g.rax_const;
          if (!g.rdx_valid && slot_must_store(&g, s) &&
              fd_dup_prefers_registers(fn, pos)) {
            /* Keep both copies in registers instead of storing one. */
            fd_plain(fd, TPL_MOV_RDX_RAX);
            g.rdx_valid = 1;
            g.rdx_slot = dst;
            fd->stats.accumulator_writes++;
            break;
          }
          if (slot_must_store(&g, s)) {
            emit_store_slot_rax(&g, s);
          } else {
            fd->stats.slot_stores_elided++;
          }
          if (g.vconst_valid && g.vconst_slot == dst) {
            g.vconst_valid = 0;
          }
          if (g.rdx_valid && g.rdx_slot == dst) {
            g.rdx_valid = 0;
          }
          g.rax_valid = 1;
          g.rax_slot = dst;
          g.rax_const_valid = was_const;
          g.rax_const = cval;
          fd->stats.accumulator_writes++;
        } else if (g.r8_valid && g.r8_slot == s) {
          if (slot_must_store(&g, s)) {
            fd_disp(fd, TPL_MOV_R8_TO_RBP, fn_slot_off(&g, s));
            fd->stats.slot_stores++;
            fd->stats.extra_register_spills++;
          } else {
            fd->stats.slot_stores_elided++;
          }
          g.r8_valid = 1;
          g.r8_slot = dst;
          fd->stats.accumulator_writes++;
          fd->stats.extra_register_reads++;
        } else if (g.r9_valid && g.r9_slot == s) {
          if (slot_must_store(&g, s)) {
            fd_disp(fd, TPL_MOV_R9_TO_RBP, fn_slot_off(&g, s));
            fd->stats.slot_stores++;
            fd->stats.extra_register_spills++;
          } else {
            fd->stats.slot_stores_elided++;
          }
          g.r9_valid = 1;
          g.r9_slot = dst;
          fd->stats.accumulator_writes++;
          fd->stats.extra_register_reads++;
        } else if (cs_find_slot(&g, s) >= 0) {
          int ci = cs_find_slot(&g, s);
          if (slot_must_store(&g, s)) {
            fd_disp(fd, cs_store_tpl((size_t)ci), fn_slot_off(&g, s));
            fd->stats.slot_stores++;
            fd->stats.callee_register_spills++;
          } else {
            fd->stats.slot_stores_elided++;
          }
          if (g.vconst_valid && g.vconst_slot == dst) {
            g.vconst_valid = 0;
          }
          if (g.rdx_valid && g.rdx_slot == dst) {
            g.rdx_valid = 0;
          }
          if (g.rax_valid && g.rax_slot == dst) {
            g.rax_valid = 0;
            g.rax_const_valid = 0;
          }
          g.cs_valid[ci] = 1;
          g.cs_slot[ci] = dst;
          fd->stats.accumulator_writes++;
          fd->stats.callee_register_reads++;
        } else if (remat_lookup(&g, s, &dup_val)) {
          /* `s` has no frame copy; its record stays valid for later uses. */
          set_vconst(&g, dst, dup_val);
        } else {
          evict_rax(&g);
          if (g.vconst_valid && g.vconst_slot == dst) {
            g.vconst_valid = 0;
          }
          if (g.rdx_valid && g.rdx_slot == dst) {
            g.rdx_valid = 0;
          }
          fd_disp(fd, TPL_MOV_RBP_TO_RAX, fn_slot_off(&g, s));
          fd->stats.slot_loads++;
          g.rax_valid = 1;
          g.rax_slot = dst;
          g.rax_const_valid = 0;
          fd->stats.accumulator_writes++;
        }
        break;
      }
      case LIR_POP:
        cache_discard_slot(&g, d - 1u);
        break;
      case LIR_JMP:
        if (in->a >= fn->n_labels) {
          fd_fail(fd, "jump label out of range");
          break;
        }
        cache_flush(&g);
        fd_emit_label(fd, TPL_JMP_REL32, g.ulabels[in->a]);
        break;
      case LIR_JZ:
      case LIR_JNZ: {
        if (in->a >= fn->n_labels) {
          fd_fail(fd, "branch label out of range");
          break;
        }
        size_t cond = d - 1u;
        if (g.rdx_valid && g.rdx_slot == cond) {
          /* Condition already in RDX (straight-line second register). */
          cache_flush_below(&g, cond, g.live_row, 0);
          g.rdx_valid = 0;
          emit_test_branch(&g, 1, in->op == LIR_JZ, g.ulabels[in->a]);
          cache_drop_from(&g, cond);
          break;
        }
        emit_load_slot_rax(&g, cond);
        /* Canonicalise any cached lower slots before the branch; the
         * condition is consumed directly from RAX. */
        cache_flush_below(&g, cond, g.live_row, 0);
        g.rax_valid = 0;
        g.rax_const_valid = 0;
        emit_test_branch(&g, 0, in->op == LIR_JZ, g.ulabels[in->a]);
        cache_drop_from(&g, cond);
        break;
      }
      case LIR_CALL: {
        if (in->a >= mod->n_funcs) {
          fd_fail(fd, "call target out of range");
          break;
        }
        const unsigned char *out_row = g.live_row;
        g.live_row = live_row_for(&g.an, g.an.live_in, pos);
        if (lang_ir_tail_call_eligible(mod, fn, pos,
                                       LANG_IR_TAIL_X64) &&
            !x64_ext_call_needs_marshal_fast(mod, &mod->funcs[in->a])) {
          emit_tail_user_call(&g, in, d);
          g.live_row = out_row;
          cache_drop(&g);
          break;
        }
        emit_user_call(&g, in, d);
        g.live_row = out_row;
        if (mod->funcs[in->a].ret_type != LIR_T_VOID) {
          cache_set_result(&g, d - mod->funcs[in->a].n_params);
        }
        break;
      }
      case LIR_CALL_INDIRECT: {
        if (in->a >= mod->n_types || mod->types[in->a].kind != LIR_T_FN) {
          fd_fail(fd, "call.indirect requires a function type");
          break;
        }
        const LangIrType *ft = &mod->types[in->a];
        const unsigned char *out_row = g.live_row;
        g.live_row = live_row_for(&g.an, g.an.live_in, pos);
        emit_indirect_call(&g, in, d);
        g.live_row = out_row;
        if (ft->fn_ret != LIR_T_VOID) {
          cache_set_result(&g, d - ((size_t)in->b + 1u));
        } else {
          cache_drop_from(&g, d - ((size_t)in->b + 1u));
        }
        break;
      }
      case LIR_CALL_BUILTIN: {
        if (in->a >= (uint32_t)LIR_B_COUNT) {
          fd_fail(fd, "builtin id out of range");
          break;
        }
        emit_builtin_call(&g, in, d);
        if (lang_ir_builtin_ret_type(in->a) != LIR_T_VOID) {
          cache_set_result(&g, d - (size_t)in->b);
        } else {
          /* Only the arguments are consumed; lower slots preserved by
           * cache_prepare_call have no frame copy and must stay cached. */
          cache_drop_from(&g, d - (size_t)in->b);
        }
        break;
      }
      case LIR_RET:
        emit_frame_pop(fd);
        if (in->type != LIR_T_VOID) {
          emit_load_slot_rax(&g, d - 1u);
          if (in->type == LIR_T_F64) {
            fd_plain(fd, TPL_MOVQ_XMM0_RAX);
          }
        }
        cache_drop(&g);
        fd_emit_label(fd, TPL_JMP_REL32, g.epi_label);
        break;
      default:
        fd_fail(fd, "unsupported instruction in fast dev x64 backend");
        break;
    }
    if (!fd->failed && clobber_spills) {
      reload_caller_pins_after(&g, pos, in);
    }
    if (inst_end != NULL) {
      inst_end[pos] = fd->code.len;
    }
    if (!fd->failed && local_low != NULL &&
        (in->op == LIR_LOAD_LOCAL || in->op == LIR_STORE_LOCAL) &&
        in->a < fn->n_locals) {
      if (line_off < local_low[in->a]) local_low[in->a] = line_off;
      if (fd->code.len > local_high[in->a]) {
        local_high[in->a] = fd->code.len;
      }
    }
    if (!fd->failed && fd->code.len > line_off) {
      fd_record_line(fd, line_off, in->line, in->col);
    }
    if (fd->failed) {
      break;
    }
  }
  if (!fd->failed) {
    FdInsert ins;
    memset(&ins, 0, sizeof(ins));
    ins.off = cs_insert_off;
    for (size_t i = 0; i < FD_CS_REGS; i++) {
      if (!g.cs_dirty[i]) {
        continue;
      }
      FastTpl t = cs_store_tpl(i);
      const FastTemplate *tpl = &k_templates[(size_t)t];
      if (ins.len + tpl->len > sizeof(ins.bytes)) {
        fd_fail(fd, "internal callee-save insertion overflow");
        break;
      }
      memcpy(ins.bytes + ins.len, tpl->bytes, tpl->len);
      uint32_t disp = (uint32_t)fn_cs_save_off(&g, i);
      memcpy(ins.bytes + ins.len + (size_t)tpl->patch_off[0], &disp,
             sizeof(disp));
      ins.len += tpl->len;
      fd->stats.template_copies++;
      fd->stats.patched_sites++;
    }
    if (!fd->failed && ins.len > 0u) {
      if (fd->n_inserts == fd->cap_inserts) {
        size_t ncap = fd->cap_inserts == 0u ? 8u : fd->cap_inserts * 2u;
        FdInsert *grown =
            (FdInsert *)FD_REALLOC(fd->inserts, ncap * sizeof(FdInsert));
        if (grown == NULL) {
          fd_fail(fd, "out of memory");
        } else {
          fd->inserts = grown;
          fd->cap_inserts = ncap;
        }
      }
      if (!fd->failed) {
        fd->inserts[fd->n_inserts++] = ins;
      }
    }
  }
  if (!fd->failed) {
    cache_drop(&g);
    int end_reachable = 0;
    if (n_in > 0 && g.an.depth[n_in - 1u] != SIZE_MAX) {
      LangIrOp last = fn->instrs[n_in - 1u].op;
      if (last != LIR_RET && last != LIR_JMP) {
        end_reachable = 1;
      }
    }
    if (end_reachable) {
      emit_frame_pop(fd);
      if (fn->ret_type == LIR_T_F64) {
        fd_plain(fd, TPL_XOR_EAX_EAX);
        fd_plain(fd, TPL_MOVQ_XMM0_RAX);
      } else if (fn->ret_type != LIR_T_VOID) {
        fd_plain(fd, TPL_XOR_EAX_EAX);
      }
    }
    fd_label_def(fd, g.epi_label);
    for (size_t i = 0; i < FD_CS_REGS; i++) {
      if (g.cs_dirty[i]) {
        fd_disp(fd, cs_load_tpl(i), fn_cs_save_off(&g, i));
      }
    }
    fd_plain(fd, TPL_MOV_RSP_RBP);
    fd_plain(fd, TPL_POP_RBP);
    fd_plain(fd, TPL_RET);
    DwarfVarInfo *params = NULL;
    DwarfVarInfo *locals = NULL;
    size_t n_params = 0u, n_locals = 0u;
    fd_build_vars(fd, mod, fn, g.local_pin, decl_line, &params, &n_params,
                  &locals, &n_locals);
    if (!fd->failed && g.local_pin != NULL && inst_start != NULL &&
        inst_end != NULL) {
      for (size_t a = 0u; a < fn->n_locals; a++) {
        unsigned char pin = g.local_pin[a];
        if (!pin_is_caller(pin)) {
          continue;
        }
        DwarfLocRange *ranges = NULL;
        size_t nr = 0u, cap = 0u;
        unsigned char rpin = pin;
        for (size_t pos = 0u; pos < n_in; pos++) {
          if (inst_start[pos] == SIZE_MAX || inst_end[pos] == SIZE_MAX ||
              inst_end[pos] <= inst_start[pos]) {
            continue;
          }
          int live_in =
              local_live_bit(g.an.local_live_in, &g.an, pos, a);
          int live_out =
              local_live_bit(g.an.local_live_out, &g.an, pos, a);
          if (!live_in && !live_out) {
            continue;
          }
          const LangIrInstr *ii = &fn->instrs[pos];
          DwarfLoc loc;
          memset(&loc, 0, sizeof(loc));
          if (instr_clobbers_pins(ii)) {
            if (!live_out || clobber_spilled == NULL ||
                (clobber_spilled[pos * lwords + (a >> 3)] &
                 (unsigned char)(1u << (a & 7u))) == 0u) {
              continue; /* caller-saved pin is unavailable here */
            }
            loc.kind = DWARF_LOC_FBREG;
            loc.offset = -(int64_t)(8u * (a + 1u)) - (int64_t)16u;
          } else {
            loc.kind = DWARF_LOC_REG;
            loc.reg = fd_pin_dwarf_reg(rpin);
          }
          uint64_t low = (uint64_t)inst_start[pos];
          uint64_t high = (uint64_t)inst_end[pos];
          if (nr > 0u &&
              ranges[nr - 1u].high_pc == low &&
              ranges[nr - 1u].loc.kind == loc.kind &&
              ranges[nr - 1u].loc.reg == loc.reg &&
              ranges[nr - 1u].loc.offset == loc.offset) {
            ranges[nr - 1u].high_pc = high;
            continue;
          }
          if (nr == cap) {
            size_t ncap = cap == 0u ? 4u : cap * 2u;
            DwarfLocRange *grown = (DwarfLocRange *)realloc(
                ranges, ncap * sizeof(DwarfLocRange));
            if (grown == NULL) {
              free(ranges);
              fd_fail(fd, "out of memory recording DWARF location lists");
              break;
            }
            ranges = grown;
            cap = ncap;
          }
          ranges[nr].low_pc = low;
          ranges[nr].high_pc = high;
          ranges[nr].loc = loc;
          nr++;
        }
        if (fd->failed) {
          free(ranges);
          break;
        }
        DwarfVarInfo *var = NULL;
        if (a < n_params) {
          var = &params[a];
        } else if (a >= fn->n_params &&
                   a - fn->n_params < n_locals) {
          var = &locals[a - fn->n_params];
        }
        if (var == NULL) {
          free(ranges);
          continue;
        }
        if (nr == 0u) {
          free(ranges);
          var->loc.kind = DWARF_LOC_NONE;
          var->loc_ranges = NULL;
          var->n_loc_ranges = 0u;
          continue;
        }
        var->loc_ranges = ranges;
        var->n_loc_ranges = nr;
      }
    }
    DwarfLexBlock *blocks = NULL;
    size_t n_blocks = 0u;
    if (!fd->failed &&
        fd_build_lex_blocks(fn, locals, n_locals, start_off, fd->code.len,
                            local_low, local_high, &blocks,
                            &n_blocks) != 0) {
      fd_fail(fd, "out of memory recording debug lexical blocks");
    }
    uint32_t saved_regs[FD_CS_REGS];
    uint64_t saved_factored[FD_CS_REGS];
    size_t n_saved = 0u;
    if (!fd->failed) {
      for (size_t i = 0u; i < FD_CS_REGS; i++) {
        if (!g.cs_dirty[i]) {
          continue;
        }
        uint32_t reg = 3u;
        if (i == 1u) reg = 12u;
        else if (i == 2u) reg = 13u;
        saved_regs[n_saved] = reg;
        saved_factored[n_saved] =
            (uint64_t)fn->n_locals + (uint64_t)g.an.max_depth +
            (uint64_t)i + 3u;
        n_saved++;
      }
    }
    if (!fd->failed) {
      fd_add_dfunc(fd, fn->name, start_off, fd->code.len, decl_line,
                   cs_insert_off,
                   fd_dwarf_type_for_ir(fd, mod, fn->ret_type),
                   params, n_params, locals, n_locals, blocks, n_blocks,
                   saved_regs, saved_factored, n_saved);
    }
    fd_free_vars(params, n_params);
    fd_free_vars(locals, n_locals);
    fd_free_lex_blocks(blocks, n_blocks);
    fd_end_debug_sequence(fd);
  }
cleanup:
  lang_ir_range_proof_free(&g.proof);
  free(label_pos);
  free(is_target);
  free(skip);
  free(local_low);
  free(local_high);
  free(inst_start);
  free(inst_end);
  free(clobber_spilled);
  free(g.local_pin);
  free(g.remat_valid);
  free(g.remat_val);
  free(g.slot_clean);
  free(g.pin_const_state);
  free(g.pin_const_val);
  free(g.ulabels);
  free(g.ulabel_def);
  analysis_free(&g.an);
  fd->cur_fn = saved_fn;
}

/* ---------------------------------------------------------------------- */
/* Runtime helpers emitted from templates                                */
/* ---------------------------------------------------------------------- */

static void emit_rt_alloc(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_alloc");
  size_t lbl_slow = fd_label_new(fd);
  size_t lbl_mmap = fd_label_new(fd);
  /* Reject sizes whose +7/-8 rounding would wrap: aligned < raw. */
  fd_plain(fd, TPL_MOV_RAX_RDI);
  fd_plain(fd, TPL_MOV_RDX_RAX);
  fd_imm32(fd, TPL_ADD_RAX_IMM32, 7u);
  fd_imm32(fd, TPL_AND_RAX_IMM32, (uint32_t)(int32_t)-8);
  fd_plain(fd, TPL_CMP_RAX_RDX);
  fd_emit_label(fd, TPL_JB_REL32, fd->lbl_trap_oom);
  fd_emit_rip(fd, TPL_LEA_RIP_RCX, fd->off_heap_cur);
  fd_plain(fd, TPL_MOV_RCX_PTR_TO_RDX);
  fd_plain(fd, TPL_TEST_RDX_RDX);
  fd_emit_label(fd, TPL_JE_REL32, lbl_slow);
  fd_plain(fd, TPL_MOV_RSI_RDX);
  fd_plain(fd, TPL_ADD_RSI_RAX);
  /* Detect heap_cur + size wrap before the range check. */
  fd_plain(fd, TPL_CMP_RSI_RDX);
  fd_emit_label(fd, TPL_JB_REL32, fd->lbl_trap_oom);
  fd_emit_rip(fd, TPL_LEA_RIP_R8, fd->off_heap_end);
  fd_plain(fd, TPL_MOV_R8_MEM_TO_R9);
  fd_plain(fd, TPL_CMP_RSI_R9);
  fd_emit_label(fd, TPL_JA_REL32, lbl_slow);
  fd_plain(fd, TPL_MOV_RSI_TO_RCX_MEM);
  fd_plain(fd, TPL_MOV_RAX_RDX);
  fd_plain(fd, TPL_RET);
  fd_label_def(fd, lbl_slow);
  fd_plain(fd, TPL_MOV_RSI_RAX);
  fd_imm32(fd, TPL_CMP_RSI_IMM32, 0x100000u);
  fd_emit_label(fd, TPL_JAE_REL32, lbl_mmap);
  fd_imm64(fd, TPL_MOV_IMM64_RSI, 0x100000u);
  fd_label_def(fd, lbl_mmap);
  fd_plain(fd, TPL_PUSH_RAX);
  fd_plain(fd, TPL_PUSH_RSI);
  fd_plain(fd, TPL_XOR_EDI_EDI);
  fd_imm64(fd, TPL_MOV_IMM64_RDX, 3u);
  fd_imm64(fd, TPL_MOV_IMM64_R10, 0x22u);
  fd_imm64(fd, TPL_MOV_IMM64_R8, 0xffffffffffffffffULL);
  fd_imm64(fd, TPL_MOV_IMM64_R9, 0u);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 9u);
  fd_plain(fd, TPL_SYSCALL);
  fd_imm32(fd, TPL_CMP_RAX_IMM32, (uint32_t)(int32_t)-4095);
  fd_emit_label(fd, TPL_JAE_REL32, fd->lbl_trap_oom);
  fd_plain(fd, TPL_POP_RCX);
  fd_plain(fd, TPL_POP_RDX);
  fd_plain(fd, TPL_MOV_RSI_RAX);
  fd_plain(fd, TPL_ADD_RSI_RDX);
  fd_emit_rip(fd, TPL_LEA_RIP_RDX, fd->off_heap_cur);
  fd_plain(fd, TPL_MOV_RSI_TO_RDX_MEM);
  fd_plain(fd, TPL_MOV_RSI_RAX);
  fd_plain(fd, TPL_ADD_RSI_RCX);
  fd_emit_rip(fd, TPL_LEA_RIP_RDX, fd->off_heap_end);
  fd_plain(fd, TPL_MOV_RSI_TO_RDX_MEM);
  fd_plain(fd, TPL_RET);
}

static void emit_rt_print_u64(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_print_u64");
  size_t loop = fd_label_new(fd);
  fd_imm32(fd, TPL_SUB_RSP_IMM32, 40u);
  fd_plain(fd, TPL_MOV_RAX_RDI);
  fd_plain(fd, TPL_LEA_RSP40_RSI);
  fd_imm64(fd, TPL_MOV_IMM64_RCX, 10u);
  fd_label_def(fd, loop);
  fd_plain(fd, TPL_XOR_EDX_EDX);
  fd_plain(fd, TPL_DIV_RCX);
  fd_imm32(fd, TPL_ADD_RDX_IMM32, 48u);
  fd_imm32(fd, TPL_SUB_RSI_IMM32, 1u);
  fd_plain(fd, TPL_MOV_DL_TO_RSI_MEM);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JNE_REL32, loop);
  fd_plain(fd, TPL_LEA_RSP40_RDX);
  fd_plain(fd, TPL_SUB_RDX_RSI);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, 1u);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
  fd_imm32(fd, TPL_ADD_RSP_IMM32, 40u);
  fd_plain(fd, TPL_RET);
}

static void emit_rt_print_i64(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_print_i64");
  size_t pos = fd_label_new(fd);
  fd_plain(fd, TPL_TEST_RDI_RDI);
  fd_emit_label(fd, TPL_JNS_REL32, pos);
  fd_plain(fd, TPL_PUSH_RDI);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_minus);
  fd_imm64(fd, TPL_MOV_IMM64_RDX, 1u);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, 1u);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
  fd_plain(fd, TPL_POP_RDI);
  fd_plain(fd, TPL_NEG_RDI);
  /* Tail-jump preserves SysV entry alignment for the callee. */
  fd_emit_jmp_code(fd, "__lang_rt_print_u64");
  fd_label_def(fd, pos);
  fd_emit_jmp_code(fd, "__lang_rt_print_u64");
}

static void emit_rt_print_u32(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_print_u32");
  fd_plain(fd, TPL_MOV_EDI_EDI);
  fd_emit_call(fd, "__lang_rt_print_u64");
  fd_plain(fd, TPL_RET);
}

static void emit_rt_print_i32(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_print_i32");
  fd_plain(fd, TPL_MOVSXD_RDI_EDI);
  fd_emit_jmp_code(fd, "__lang_rt_print_i64");
}

static void emit_rt_print_bool(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_print_bool");
  size_t is_false = fd_label_new(fd);
  size_t do_write = fd_label_new(fd);
  fd_plain(fd, TPL_TEST_RDI_RDI);
  fd_emit_label(fd, TPL_JE_REL32, is_false);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_true);
  fd_imm64(fd, TPL_MOV_IMM64_RDX, (uint64_t)fd->len_true);
  fd_emit_label(fd, TPL_JMP_REL32, do_write);
  fd_label_def(fd, is_false);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_false);
  fd_imm64(fd, TPL_MOV_IMM64_RDX, (uint64_t)fd->len_false);
  fd_label_def(fd, do_write);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, 1u);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
  fd_plain(fd, TPL_RET);
}

static void emit_rt_str_eq(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_str_eq");
  size_t ret0 = fd_label_new(fd);
  size_t ret1 = fd_label_new(fd);
  size_t loop = fd_label_new(fd);
  fd_plain(fd, TPL_MOV_RDI_DISP8_8_TO_RCX);
  fd_plain(fd, TPL_MOV_RSI_DISP8_8_TO_RAX);
  fd_plain(fd, TPL_CMP_RCX_RAX);
  fd_emit_label(fd, TPL_JNE_REL32, ret0);
  fd_plain(fd, TPL_MOV_RDI_MEM_TO_R8);
  fd_plain(fd, TPL_MOV_RSI_MEM_TO_R9);
  fd_plain(fd, TPL_TEST_RCX_RCX);
  fd_emit_label(fd, TPL_JE_REL32, ret1);
  fd_label_def(fd, loop);
  fd_plain(fd, TPL_MOVZX_EAX_R8_PTR);
  fd_plain(fd, TPL_MOVZX_EDX_R9_PTR);
  fd_plain(fd, TPL_CMP_EAX_EDX);
  fd_emit_label(fd, TPL_JNE_REL32, ret0);
  fd_imm32(fd, TPL_ADD_R8_IMM32, 1u);
  fd_imm32(fd, TPL_ADD_R9_IMM32, 1u);
  fd_imm32(fd, TPL_SUB_RCX_IMM32, 1u);
  fd_emit_label(fd, TPL_JNE_REL32, loop);
  fd_label_def(fd, ret1);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_RET);
  fd_label_def(fd, ret0);
  fd_plain(fd, TPL_XOR_EAX_EAX);
  fd_plain(fd, TPL_RET);
}

static void emit_rt_str_cmp(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_str_cmp");
  size_t min_ok = fd_label_new(fd);
  size_t loop = fd_label_new(fd);
  size_t tail = fd_label_new(fd);
  size_t less = fd_label_new(fd);
  size_t greater = fd_label_new(fd);
  size_t done = fd_label_new(fd);
  fd_plain(fd, TPL_MOV_RDI_DISP8_8_TO_R10);
  fd_plain(fd, TPL_MOV_RSI_DISP8_8_TO_R11);
  fd_plain(fd, TPL_MOV_RCX_R10);
  fd_plain(fd, TPL_CMP_RCX_R11);
  fd_emit_label(fd, TPL_JBE_REL32, min_ok);
  fd_plain(fd, TPL_MOV_RCX_R11);
  fd_label_def(fd, min_ok);
  fd_plain(fd, TPL_MOV_RDI_MEM_TO_R8);
  fd_plain(fd, TPL_MOV_RSI_MEM_TO_R9);
  fd_plain(fd, TPL_TEST_RCX_RCX);
  fd_emit_label(fd, TPL_JE_REL32, tail);
  fd_label_def(fd, loop);
  fd_plain(fd, TPL_MOVZX_EAX_R8_PTR);
  fd_plain(fd, TPL_MOVZX_EDX_R9_PTR);
  fd_plain(fd, TPL_CMP_EAX_EDX);
  fd_emit_label(fd, TPL_JB_REL32, less);
  fd_emit_label(fd, TPL_JA_REL32, greater);
  fd_imm32(fd, TPL_ADD_R8_IMM32, 1u);
  fd_imm32(fd, TPL_ADD_R9_IMM32, 1u);
  fd_imm32(fd, TPL_SUB_RCX_IMM32, 1u);
  fd_emit_label(fd, TPL_JNE_REL32, loop);
  fd_label_def(fd, tail);
  fd_plain(fd, TPL_CMP_R10_R11);
  fd_emit_label(fd, TPL_JB_REL32, less);
  fd_emit_label(fd, TPL_JA_REL32, greater);
  fd_plain(fd, TPL_XOR_EAX_EAX);
  fd_emit_label(fd, TPL_JMP_REL32, done);
  fd_label_def(fd, less);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 0xffffffffffffffffULL);
  fd_emit_label(fd, TPL_JMP_REL32, done);
  fd_label_def(fd, greater);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_label_def(fd, done);
  fd_plain(fd, TPL_RET);
}

static void emit_rt_str_concat(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_rt_str_concat");
  fd_plain(fd, TPL_PUSH_RBP);
  fd_plain(fd, TPL_MOV_RBP_RSP);
  fd_imm32(fd, TPL_SUB_RSP_IMM32, 32u);
  fd_disp(fd, TPL_MOV_RDI_TO_RBP, -8);
  fd_disp(fd, TPL_MOV_RSI_TO_RBP, -16);
  fd_plain(fd, TPL_MOV_RDI_DISP8_8_TO_RAX);
  fd_plain(fd, TPL_MOV_RSI_DISP8_8_TO_RCX);
  fd_plain(fd, TPL_MOV_RDX_RAX);
  fd_plain(fd, TPL_ADD_RDX_RCX);
  fd_disp(fd, TPL_MOV_RDX_TO_RBP, -24);
  fd_disp(fd, TPL_MOV_RBP_TO_RDI, -24);
  fd_imm32(fd, TPL_ADD_RDI_IMM32, 7u);
  fd_imm32(fd, TPL_AND_RDI_IMM32, (uint32_t)(int32_t)-8);
  fd_imm32(fd, TPL_ADD_RDI_IMM32, 16u);
  fd_emit_call(fd, "__lang_rt_alloc");
  fd_disp(fd, TPL_MOV_RAX_TO_RBP, -32);
  fd_plain(fd, TPL_MOV_RCX_RAX);
  fd_imm32(fd, TPL_ADD_RCX_IMM32, 16u);
  fd_plain(fd, TPL_MOV_RCX_TO_RAX_MEM);
  fd_disp(fd, TPL_MOV_RBP_TO_RDX, -24);
  fd_plain(fd, TPL_MOV_RDX_TO_RAX_DISP8);
  fd_disp(fd, TPL_MOV_RBP_TO_RDI, -32);
  fd_imm32(fd, TPL_ADD_RDI_IMM32, 16u);
  fd_disp(fd, TPL_MOV_RBP_TO_R8, -8);
  fd_plain(fd, TPL_MOV_R8_MEM_TO_RSI);
  fd_plain(fd, TPL_MOV_R8_DISP8_8_TO_RCX);
  fd_plain(fd, TPL_REP_MOVSB);
  fd_disp(fd, TPL_MOV_RBP_TO_R8, -16);
  fd_plain(fd, TPL_MOV_R8_MEM_TO_RSI);
  fd_plain(fd, TPL_MOV_R8_DISP8_8_TO_RCX);
  fd_plain(fd, TPL_REP_MOVSB);
  fd_disp(fd, TPL_MOV_RBP_TO_RAX, -32);
  fd_plain(fd, TPL_MOV_RSP_RBP);
  fd_plain(fd, TPL_POP_RBP);
  fd_plain(fd, TPL_RET);
}

static void emit_inline_bt_cstr(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_bt_cstr");
  size_t ret = fd_label_new(fd);
  size_t loop = fd_label_new(fd);
  size_t have = fd_label_new(fd);
  fd_plain(fd, TPL_TEST_RSI_RSI);
  fd_emit_label(fd, TPL_JE_REL32, ret);
  fd_plain(fd, TPL_MOV_RDX_RSI);
  fd_label_def(fd, loop);
  fd_plain(fd, TPL_MOVZX_EAX_RDX_PTR);
  fd_plain(fd, TPL_TEST_EAX_EAX);
  fd_emit_label(fd, TPL_JE_REL32, have);
  fd_imm32(fd, TPL_ADD_RDX_IMM32, 1u);
  fd_emit_label(fd, TPL_JMP_REL32, loop);
  fd_label_def(fd, have);
  fd_plain(fd, TPL_SUB_RDX_RSI);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
  fd_label_def(fd, ret);
  fd_plain(fd, TPL_RET);
}

static void emit_inline_bt_dec(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_bt_dec");
  size_t loop = fd_label_new(fd);
  fd_plain(fd, TPL_MOV_R8_RDI);
  fd_plain(fd, TPL_MOV_RAX_RSI);
  fd_imm32(fd, TPL_SUB_RSP_IMM32, 40u);
  fd_plain(fd, TPL_LEA_RSP40_RSI);
  fd_imm64(fd, TPL_MOV_IMM64_RCX, 10u);
  fd_label_def(fd, loop);
  fd_plain(fd, TPL_XOR_EDX_EDX);
  fd_plain(fd, TPL_DIV_RCX);
  fd_imm32(fd, TPL_ADD_RDX_IMM32, 48u);
  fd_imm32(fd, TPL_SUB_RSI_IMM32, 1u);
  fd_plain(fd, TPL_MOV_DL_TO_RSI_MEM);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JNE_REL32, loop);
  fd_plain(fd, TPL_LEA_RSP40_RDX);
  fd_plain(fd, TPL_SUB_RDX_RSI);
  fd_plain(fd, TPL_MOV_RDI_R8);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
  fd_imm32(fd, TPL_ADD_RSP_IMM32, 40u);
  fd_plain(fd, TPL_RET);
}

static void emit_inline_frame_helpers(Fd *fd) {
  (void)fd_begin_code(fd, "__lang_frame_push");
  size_t push_ret = fd_label_new(fd);
  fd_plain(fd, TPL_TEST_RDI_RDI);
  fd_emit_label(fd, TPL_JE_REL32, push_ret);
  fd_emit_rip(fd, TPL_LEA_RIP_RCX, fd->off_shadow_count);
  fd_plain(fd, TPL_MOV_RCX_PTR_TO_RAX);
  fd_imm32(fd, TPL_CMP_RAX_IMM32, 2048u);
  fd_emit_label(fd, TPL_JAE_REL32, push_ret);
  fd_emit_rip(fd, TPL_LEA_RIP_RDX, fd->off_shadow_frames);
  fd_plain(fd, TPL_ADD_RDX_RAX);
  fd_plain(fd, TPL_MOV_RDI_TO_RDX_MEM);
  fd_imm32(fd, TPL_ADD_RAX_IMM32, 8u);
  fd_plain(fd, TPL_MOV_RAX_TO_RCX_MEM);
  fd_label_def(fd, push_ret);
  fd_plain(fd, TPL_RET);

  (void)fd_begin_code(fd, "__lang_frame_pop");
  size_t pop_ret = fd_label_new(fd);
  /* Preserve caller-saved registers: fast lowering may keep the return value
   * cached in RAX/RCX across the pop call. */
  fd_plain(fd, TPL_PUSH_RAX);
  fd_plain(fd, TPL_PUSH_RCX);
  fd_emit_rip(fd, TPL_LEA_RIP_RCX, fd->off_shadow_count);
  fd_plain(fd, TPL_MOV_RCX_PTR_TO_RAX);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JE_REL32, pop_ret);
  fd_imm32(fd, TPL_SUB_RAX_IMM32, 8u);
  fd_plain(fd, TPL_MOV_RAX_TO_RCX_MEM);
  fd_label_def(fd, pop_ret);
  fd_plain(fd, TPL_POP_RCX);
  fd_plain(fd, TPL_POP_RAX);
  fd_plain(fd, TPL_RET);

  emit_inline_bt_cstr(fd);
  emit_inline_bt_dec(fd);

  (void)fd_begin_code(fd, "__lang_bt_print");
  size_t loop = fd_label_new(fd);
  size_t done = fd_label_new(fd);
  size_t no_mod = fd_label_new(fd);
  size_t have_func = fd_label_new(fd);
  size_t have_file = fd_label_new(fd);
  fd_plain(fd, TPL_PUSH_RBP);
  fd_plain(fd, TPL_MOV_RBP_RSP);
  fd_plain(fd, TPL_PUSH_R12);
  fd_imm32(fd, TPL_SUB_RSP_IMM32, 24u);
  fd_plain(fd, TPL_MOV_R12_RDI);
  fd_emit_rip(fd, TPL_LEA_RIP_RCX, fd->off_shadow_count);
  fd_plain(fd, TPL_MOV_RCX_PTR_TO_RAX);
  fd_disp(fd, TPL_MOV_RAX_TO_RBP, -24);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JE_REL32, done);
  fd_emit_rip(fd, TPL_LEA_RIP_R9, fd->off_shadow_frames);
  fd_label_def(fd, loop);
  fd_disp(fd, TPL_MOV_RBP_TO_RAX, -24);
  fd_imm32(fd, TPL_SUB_RAX_IMM32, 8u);
  fd_disp(fd, TPL_MOV_RAX_TO_RBP, -24);
  fd_plain(fd, TPL_MOV_R8_R9);
  fd_plain(fd, TPL_ADD_R8_RAX);
  fd_plain(fd, TPL_MOV_R8_MEM_TO_RCX);
  fd_disp(fd, TPL_MOV_RCX_TO_RBP, -16);
  /* prefix */
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_bt_prefix);
  fd_emit_call(fd, "__lang_bt_cstr");
  /* module (optional) */
  fd_disp(fd, TPL_MOV_RBP_TO_R8, -16);
  fd_plain(fd, TPL_MOV_R8_DISP8_16_TO_RCX);
  fd_plain(fd, TPL_TEST_RCX_RCX);
  fd_emit_label(fd, TPL_JE_REL32, no_mod);
  fd_plain(fd, TPL_MOV_RAX_RCX);
  fd_plain(fd, TPL_MOVZX_EAX_RAX_PTR);
  fd_plain(fd, TPL_TEST_EAX_EAX);
  fd_emit_label(fd, TPL_JE_REL32, no_mod);
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_plain(fd, TPL_MOV_RSI_RCX);
  fd_emit_call(fd, "__lang_bt_cstr");
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_bt_modsep);
  fd_emit_call(fd, "__lang_bt_cstr");
  fd_label_def(fd, no_mod);
  /* func */
  fd_disp(fd, TPL_MOV_RBP_TO_R8, -16);
  fd_plain(fd, TPL_MOV_R8_MEM_TO_RCX);
  fd_plain(fd, TPL_TEST_RCX_RCX);
  fd_emit_label(fd, TPL_JNE_REL32, have_func);
  fd_emit_rip(fd, TPL_LEA_RIP_RCX, fd->off_bt_null);
  fd_label_def(fd, have_func);
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_plain(fd, TPL_MOV_RSI_RCX);
  fd_emit_call(fd, "__lang_bt_cstr");
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_bt_open);
  fd_emit_call(fd, "__lang_bt_cstr");
  /* file */
  fd_disp(fd, TPL_MOV_RBP_TO_R8, -16);
  fd_plain(fd, TPL_MOV_R8_DISP8_8_TO_RCX);
  fd_plain(fd, TPL_TEST_RCX_RCX);
  fd_emit_label(fd, TPL_JNE_REL32, have_file);
  fd_emit_rip(fd, TPL_LEA_RIP_RCX, fd->off_bt_null);
  fd_label_def(fd, have_file);
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_plain(fd, TPL_MOV_RSI_RCX);
  fd_emit_call(fd, "__lang_bt_cstr");
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_bt_colon);
  fd_emit_call(fd, "__lang_bt_cstr");
  /* line */
  fd_disp(fd, TPL_MOV_RBP_TO_R8, -16);
  fd_plain(fd, TPL_MOV_R8_DISP8_24_TO_RCX);
  fd_plain(fd, TPL_MOV_ECX_ECX);
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_plain(fd, TPL_MOV_RSI_RCX);
  fd_emit_call(fd, "__lang_bt_dec");
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_bt_colon);
  fd_emit_call(fd, "__lang_bt_cstr");
  /* column */
  fd_disp(fd, TPL_MOV_RBP_TO_R8, -16);
  fd_plain(fd, TPL_MOV_R8_DISP8_28_TO_RCX);
  fd_plain(fd, TPL_MOV_ECX_ECX);
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_plain(fd, TPL_MOV_RSI_RCX);
  fd_emit_call(fd, "__lang_bt_dec");
  fd_plain(fd, TPL_MOV_RDI_R12);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, fd->off_bt_close);
  fd_emit_call(fd, "__lang_bt_cstr");
  fd_disp(fd, TPL_MOV_RBP_TO_RAX, -24);
  fd_plain(fd, TPL_TEST_RAX_RAX);
  fd_emit_label(fd, TPL_JNE_REL32, loop);
  fd_label_def(fd, done);
  fd_imm32(fd, TPL_ADD_RSP_IMM32, 24u);
  fd_plain(fd, TPL_POP_R12);
  fd_plain(fd, TPL_POP_RBP);
  fd_plain(fd, TPL_RET);
}

static void emit_runtime_helpers(Fd *fd) {
  if (!fd->shared_runtime) {
    emit_inline_frame_helpers(fd);
    emit_rt_alloc(fd);
    emit_rt_print_u64(fd);
    emit_rt_print_i64(fd);
    emit_rt_print_u32(fd);
    emit_rt_print_i32(fd);
    emit_rt_print_bool(fd);
    emit_rt_str_concat(fd);
  }
  /* Shared mode routes string equality/ordering through the runtime ABI via
   * adapter wrappers; inline mode keeps the self-contained loops. */
  if (!fd->shared_runtime) {
    emit_rt_str_eq(fd);
    emit_rt_str_cmp(fd);
  }
}

static void emit_trap_block(Fd *fd, size_t label, size_t msg_off, size_t len,
                            int exit_code) {
  fd_label_def(fd, label);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, msg_off);
  fd_imm64(fd, TPL_MOV_IMM64_RDX, (uint64_t)len);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, 2u);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, 2u);
  fd_emit_call(fd, "__lang_bt_print");
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 231u);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, (uint64_t)(uint32_t)exit_code);
  fd_plain(fd, TPL_SYSCALL);
  fd->stats.trap_sites++;
}

static void emit_fatal_block(Fd *fd, size_t label, size_t msg_off,
                             size_t len, int exit_code) {
  fd_label_def(fd, label);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, msg_off);
  fd_imm64(fd, TPL_MOV_IMM64_RDX, (uint64_t)len);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, 2u);
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 1u);
  fd_plain(fd, TPL_SYSCALL);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, 2u);
  fd_emit_call(fd, "__lang_bt_print");
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 231u);
  fd_imm64(fd, TPL_MOV_IMM64_RDI, (uint64_t)(uint32_t)exit_code);
  fd_plain(fd, TPL_SYSCALL);
}

static void emit_shared_jump_trap(Fd *fd, size_t label,
                                  const char *symbol) {
  fd_label_def(fd, label);
  fd_emit_jmp_code(fd, symbol);
  fd->stats.trap_sites++;
}

static void emit_shared_fatal_block(Fd *fd, size_t label, size_t msg_off) {
  fd_label_def(fd, label);
  fd_emit_rip(fd, TPL_LEA_RIP_RDI, msg_off);
  fd_emit_jmp_code(fd, "lang_rt_fatal");
  fd->stats.trap_sites++;
}

static void emit_shared_generic_trap(Fd *fd, size_t label, size_t code_off,
                                     size_t msg_off) {
  fd_label_def(fd, label);
  fd_emit_rip(fd, TPL_LEA_RIP_RDI, code_off);
  fd_emit_rip(fd, TPL_LEA_RIP_RSI, msg_off);
  fd_emit_jmp_code(fd, "lang_rt_trap");
  fd->stats.trap_sites++;
}

static void emit_traps(Fd *fd) {
  if (fd->shared_runtime) {
    emit_shared_jump_trap(fd, fd->lbl_trap_r0001, "lang_rt_trap_bounds");
    emit_shared_jump_trap(fd, fd->lbl_trap_r0002, "lang_rt_trap_overflow");
    emit_shared_jump_trap(fd, fd->lbl_trap_r0003, "lang_rt_trap_divzero");
    emit_shared_fatal_block(fd, fd->lbl_trap_assert, fd->off_msg_assert);
    emit_shared_fatal_block(fd, fd->lbl_trap_oom, fd->off_msg_oom);
    emit_shared_generic_trap(fd, fd->lbl_trap_cast, fd->off_code_r0002,
                             fd->off_msg_cast_range);
    emit_shared_generic_trap(fd, fd->lbl_trap_contract, fd->off_code_r0004,
                             fd->off_msg_contract);
    emit_shared_generic_trap(fd, fd->lbl_trap_null, fd->off_code_r0005,
                             fd->off_msg_null);
    if (fd->emit_view_traps) {
      emit_shared_generic_trap(fd, fd->lbl_trap_dangling_view,
                               fd->off_code_r0006,
                               fd->off_msg_dangling_view);
      emit_shared_generic_trap(fd, fd->lbl_trap_readonly_view,
                               fd->off_code_r0007,
                               fd->off_msg_readonly_view);
    }
    return;
  }
  emit_trap_block(fd, fd->lbl_trap_r0001, fd->off_msg_r0001, fd->len_r0001,
                  101);
  emit_trap_block(fd, fd->lbl_trap_r0002, fd->off_msg_r0002, fd->len_r0002,
                  101);
  emit_trap_block(fd, fd->lbl_trap_cast, fd->off_msg_cast_range,
                  fd->len_cast_range, 101);
  emit_trap_block(fd, fd->lbl_trap_r0003, fd->off_msg_r0003, fd->len_r0003,
                  101);
  emit_trap_block(fd, fd->lbl_trap_assert, fd->off_msg_assert,
                  fd->len_assert, 1);
  emit_trap_block(fd, fd->lbl_trap_contract, fd->off_msg_contract,
                  fd->len_contract, 101);
  emit_fatal_block(fd, fd->lbl_trap_oom, fd->off_msg_oom, fd->len_oom, 1);
  emit_trap_block(fd, fd->lbl_trap_null, fd->off_msg_null, fd->len_null, 101);
  if (fd->emit_view_traps) {
    emit_trap_block(fd, fd->lbl_trap_dangling_view,
                    fd->off_msg_dangling_view, fd->len_dangling_view, 101);
    emit_trap_block(fd, fd->lbl_trap_readonly_view,
                    fd->off_msg_readonly_view, fd->len_readonly_view, 101);
  }
}

static void emit_start(Fd *fd, const LangIrModule *mod, size_t main_idx) {
  (void)fd_begin_code_ex(fd, "_start", 1, 1);
  fd_plain(fd, TPL_XOR_EBP_EBP);
  fd_imm32(fd, TPL_AND_RSP_IMM32, (uint32_t)(int32_t)-16);
  if (mod->has_init) {
    if (mod->init_func >= mod->n_funcs) {
      fd_fail(fd, "init function index out of range");
      return;
    }
    char init_name[160];
    fn_symbol_name(mod, mod->init_func, init_name, sizeof(init_name));
    fd_emit_call(fd, init_name);
  }
  char main_name[160];
  fn_symbol_name(mod, main_idx, main_name, sizeof(main_name));
  fd_emit_call(fd, main_name);
  if (mod->funcs[main_idx].ret_type == LIR_T_VOID) {
    fd_plain(fd, TPL_XOR_EDI_EDI);
  } else {
    fd_plain(fd, TPL_MOV_EDI_EAX);
  }
  fd_imm64(fd, TPL_MOV_IMM64_RAX, 231u);
  fd_plain(fd, TPL_SYSCALL);
}

/* ---------------------------------------------------------------------- */
/* Build and ELF64 writer                                                 */
/* ---------------------------------------------------------------------- */

static int fd_find_main(const LangIrModule *mod) {
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (!mod->funcs[i].is_extern && mod->funcs[i].name != NULL &&
        strcmp(mod->funcs[i].name, "main") == 0) {
      return (int)i;
    }
  }
  return -1;
}

static void fd_free(Fd *fd) {
  buf_free(&fd->code);
  buf_free(&fd->data);
  free(fd->fixups);
  free(fd->inserts);
  free(fd->drelocs);
  free(fd->label_off);
  for (size_t i = 0; i < fd->n_csyms; i++) {
    free(fd->csyms[i].name);
  }
  free(fd->csyms);
  for (size_t i = 0; i < fd->n_dsyms; i++) {
    free(fd->dsyms[i].name);
  }
  free(fd->dsyms);
  for (size_t i = 0; i < fd->n_dfuncs; i++) {
    free(fd->dfuncs[i].name);
    fd_free_vars(fd->dfuncs[i].params, fd->dfuncs[i].n_params);
    fd_free_vars(fd->dfuncs[i].locals, fd->dfuncs[i].n_locals);
    fd_free_lex_blocks(fd->dfuncs[i].blocks, fd->dfuncs[i].n_blocks);
  }
  free(fd->dfuncs);
  if (fd->type_pool != NULL && dwarf_type_pool_free != NULL) {
    dwarf_type_pool_free(fd->type_pool);
  }
  free(fd->type_map);
  free(fd->str_data);
  free(fd->str_desc);
  free(fd->frame_desc);
  free(fd->global_off);
  free(fd->dline_rows);
  free(fd->dline_ends);
  memset(fd, 0, sizeof(*fd));
}

/* Splice callee-saved save stubs into each function prologue, shifting every
 * recorded code offset (fixups, labels, code symbols, line rows, function
 * ranges) that follows the insertion point.  Applied high-to-low so earlier
 * insertion offsets remain valid. */
static int fd_apply_inserts(Fd *fd) {
  for (size_t k = fd->n_inserts; k-- > 0;) {
    const FdInsert *ins = &fd->inserts[k];
    size_t off = ins->off;
    size_t len = ins->len;
    if (off > fd->code.len) {
      fd_fail(fd, "internal callee-save insertion offset out of range");
      return 1;
    }
    if (buf_reserve(&fd->code, len) != 0) {
      fd_fail(fd, "out of memory");
      return 1;
    }
    memmove(fd->code.data + off + len, fd->code.data + off,
            fd->code.len - off);
    memcpy(fd->code.data + off, ins->bytes, len);
    fd->code.len += len;
    for (size_t i = 0; i < fd->n_fixups; i++) {
      if (fd->fixups[i].off >= off) {
        fd->fixups[i].off += len;
      }
    }
    for (size_t i = 0; i < fd->n_labels; i++) {
      if (fd->label_off[i] != SIZE_MAX && fd->label_off[i] >= off) {
        fd->label_off[i] += len;
      }
    }
    for (size_t i = 0; i < fd->n_csyms; i++) {
      if (fd->csyms[i].off >= off) {
        fd->csyms[i].off += len;
      }
    }
    for (size_t i = 0; i < fd->n_dline_rows; i++) {
      if (fd->dline_rows[i].off >= off) {
        fd->dline_rows[i].off += len;
      }
    }
    for (size_t i = 0; i < fd->n_dline_ends; i++) {
      if (fd->dline_ends[i] >= off) {
        fd->dline_ends[i] += len;
      }
    }
    for (size_t i = 0; i < fd->n_dfuncs; i++) {
      if (fd->dfuncs[i].low_off >= off) {
        fd->dfuncs[i].low_off += len;
      }
      if (fd->dfuncs[i].high_off >= off) {
        fd->dfuncs[i].high_off += len;
      }
      if (fd->dfuncs[i].body_off >= off) {
        fd->dfuncs[i].body_off += len;
      }
      fd_shift_ranges(fd->dfuncs[i].params, fd->dfuncs[i].n_params,
                      off, len);
      fd_shift_ranges(fd->dfuncs[i].locals, fd->dfuncs[i].n_locals,
                      off, len);
      fd_shift_lex_blocks(fd->dfuncs[i].blocks, fd->dfuncs[i].n_blocks,
                          off, len);
    }
  }
  return 0;
}

/* Append the runtime backtrace metadata table (`__lang_bt_meta`, full CFI
 * table) to the end of the data buffer.  Object/shared builds only: inline
 * cheap executables use shadow frames and keep read-only/writable .data
 * layout untouched. */
static void fd_build_bt_meta(Fd *fd) {
  if (fd->failed || !fd->object_mode) {
    return;
  }
  size_t nf = fd->n_dfuncs;
  if (nf == 0u) {
    return;
  }
  DwarfFuncInfo *fi =
      (DwarfFuncInfo *)FD_CALLOC(nf, sizeof(DwarfFuncInfo));
  if (fi == NULL) {
    fd_fail(fd, "out of memory building backtrace metadata");
    return;
  }
  for (size_t i = 0; i < nf; i++) {
    const FdFunc *df = &fd->dfuncs[i];
    const char *link_name = NULL;
    for (size_t c = 0; c < fd->n_csyms; c++) {
      const FdCodeSym *cs = &fd->csyms[c];
      if (cs->defined && cs->is_func && cs->off == df->low_off) {
        link_name = cs->name;
        break;
      }
    }
    fi[i].name = df->name;
    fi[i].link_name = link_name != NULL ? link_name : df->name;
    fi[i].low_pc = (uint64_t)df->low_off;
    fi[i].high_pc = (uint64_t)df->high_off;
    fi[i].decl_file = 1u;
    fi[i].decl_line = df->decl_line;
    fi[i].body_pc = (uint64_t)df->body_off;
    fi[i].frame_size = 0u;
    fi[i].saved_regs = df->n_saved > 0u ? df->saved_regs : NULL;
    fi[i].saved_factored =
        df->n_saved > 0u ? df->saved_factored : NULL;
    fi[i].n_saved = df->n_saved;
  }
  char rel_buf[512];
  const char *debug_file =
      fd_debug_file_name(fd->source_path, rel_buf, sizeof(rel_buf));
  DwarfInfoModule mod;
  memset(&mod, 0, sizeof(mod));
  mod.arch = DWARF_ARCH_X86_64;
  mod.source_name = debug_file;
  mod.comp_dir = ".";
  mod.text_low = 0u;
  mod.text_high = (uint64_t)fd->code.len;
  mod.funcs = fi;
  mod.n_funcs = nf;
  DwarfBtMeta meta;
  int rc = dwarf_bt_meta_build(&mod, &meta);
  free(fi);
  if (rc != 0 || meta.data == NULL) {
    if (rc == 0) {
      dwarf_bt_meta_free(&meta);
    }
    fd_fail(fd, "failed to build backtrace metadata");
    return;
  }
  /* Full CFI table: the runtime interprets the embedded CFI instructions
   * (including callee-saved spill-slot rules) during raw-frame unwinding. */
  fd_data_align(fd, 8u);
  if (!fd->failed) {
    size_t off = fd->data.len;
    (void)fd_data_append(fd, meta.data, meta.len);
    if (!fd->failed) {
      fd->bt_off = off;
      fd->bt_len = meta.len;
      fd_data_sym_add(fd, "__lang_bt_meta", off, meta.len);
      if (!fd->failed && fd->n_dsyms > 0u) {
        fd->dsyms[fd->n_dsyms - 1u].global = 1;
      }
      for (size_t i = 0; i < meta.count; i++) {
        size_t idx = meta.func_indices[i];
        if (idx >= nf) {
          continue;
        }
        const FdFunc *df = &fd->dfuncs[idx];
        size_t code_id = SIZE_MAX;
        for (size_t c = 0; c < fd->n_csyms; c++) {
          const FdCodeSym *cs = &fd->csyms[c];
          if (cs->defined && cs->is_func && cs->off == df->low_off) {
            code_id = c;
            break;
          }
        }
        if (code_id == SIZE_MAX) {
          continue;
        }
        fd_add_dreloc_code(fd, off + meta.reloc_offsets[i], code_id);
      }
    }
  }
  dwarf_bt_meta_free(&meta);
}

static int fd_build_ex(const LangIrModule *mod, LangIrIssueList *issues,
                       Fd *fd, int include_startup, int shared_runtime,
                       int object_mode) {
  memset(fd, 0, sizeof(*fd));
  fd->issues = issues;
  fd->shared_runtime = shared_runtime;
  fd->object_mode = object_mode;
  fd->source_path = mod->source_path;
  int main_idx = fd_find_main(mod);
  if (main_idx < 0) {
    fd_fail(fd, "missing main function");
    return 1;
  }
  if (fd_init_data(fd, mod) != 0) {
    return 1;
  }
  fd_init_type_pool(fd, mod);
  if (fd->failed) {
    return 1;
  }
  fd->lbl_trap_r0001 = fd_label_new(fd);
  fd->lbl_trap_r0002 = fd_label_new(fd);
  fd->lbl_trap_cast = fd_label_new(fd);
  fd->lbl_trap_r0003 = fd_label_new(fd);
  fd->lbl_trap_assert = fd_label_new(fd);
  fd->lbl_trap_contract = fd_label_new(fd);
  fd->lbl_trap_oom = fd_label_new(fd);
  fd->lbl_trap_null = fd_label_new(fd);
  fd->lbl_trap_dangling_view = fd_label_new(fd);
  fd->lbl_trap_readonly_view = fd_label_new(fd);
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (mod->funcs[i].is_extern) {
      continue;
    }
    emit_function(fd, mod, i);
    if (!fd->failed) {
      fd->stats.functions++;
    }
    if (fd->failed) {
      return 1;
    }
  }
  emit_runtime_helpers(fd);
  if (fd->failed) {
    return 1;
  }
  emit_traps(fd);
  if (include_startup) {
    emit_start(fd, mod, (size_t)main_idx);
  }
  if (fd->failed) {
    return 1;
  }
  if (fd_apply_inserts(fd) != 0) {
    return 1;
  }
  fd_build_bt_meta(fd);
  if (fd->failed) {
    return 1;
  }
  return 0;
}

static int fd_build(const LangIrModule *mod, LangIrIssueList *issues,
                    Fd *fd) {
  return fd_build_ex(mod, issues, fd, 1, 0, 0);
}

static int fd_resolve(Fd *fd, size_t code_off, size_t ro_off,
                      size_t rw_off) {
  if (fd->rodata_len > fd->data.len || fd->bss_start < fd->rodata_len ||
      fd->bss_start > fd->data.len) {
    fd_fail(fd, "invalid data section split");
    return 1;
  }
  for (size_t i = 0; i < fd->n_fixups; i++) {
    const FdFixup *f = &fd->fixups[i];
    int64_t target = 0;
    if (f->kind == FIX_LABEL) {
      if (f->id >= fd->n_labels || fd->label_off[f->id] == SIZE_MAX) {
        fd_fail(fd, "unresolved internal label");
        return 1;
      }
      target = (int64_t)fd->label_off[f->id];
    } else if (f->kind == FIX_CSYM) {
      if (f->id >= fd->n_csyms) {
        fd_fail(fd, "invalid code symbol fixup");
        return 1;
      }
      if (!fd->csyms[f->id].defined) {
        /* Precise fallback: a freestanding executable has no dynamic loader
         * or linker, so an extern "C" function cannot be resolved here.
         * Name the symbol and the supported workarounds instead of failing
         * with a generic message. */
        const char *sname = fd->csyms[f->id].name != NULL
                                ? fd->csyms[f->id].name
                                : "<unnamed>";
        char msg[384];
        (void)snprintf(msg, sizeof(msg),
                       "unresolved external function \"%s\" in freestanding "
                       "executable: extern \"C\" is link-time only (no "
                       "dynamic loader/CRT); emit `lang build --emit=obj "
                       "--backend=fast` and link with `lang link`",
                       sname);
        fd_fail(fd, msg);
        return 1;
      }
      target = (int64_t)fd->csyms[f->id].off;
    } else {
      if (f->id > fd->data.len) {
        fd_fail(fd, "invalid data fixup");
        return 1;
      }
      if (f->id < fd->rodata_len) {
        target = (int64_t)ro_off + (int64_t)f->id;
      } else {
        target = (int64_t)rw_off +
                 (int64_t)(f->id - fd->rodata_len);
      }
    }
    if (f->off > fd->code.len || fd->code.len - f->off < 4u) {
      fd_fail(fd, "fixup offset out of range");
      return 1;
    }
    int64_t base = f->kind == FIX_DATA_RIP ? (int64_t)code_off : 0;
    int64_t disp = target + f->addend - (base + (int64_t)f->off + 4);
    if (disp < INT32_MIN || disp > INT32_MAX) {
      fd_fail(fd, "relative displacement out of range");
      return 1;
    }
    buf_patch32(&fd->code, f->off, (uint32_t)(int32_t)disp);
  }
  for (size_t i = 0; i < fd->n_drelocs; i++) {
    const FdDataReloc *dr = &fd->drelocs[i];
    if (dr->at > fd->rodata_len || fd->rodata_len - dr->at < 8u ||
        dr->target >= fd->rodata_len) {
      fd_fail(fd, "data relocation out of range");
      return 1;
    }
    uint64_t addr = (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)ro_off +
                    (uint64_t)dr->target;
    buf_patch64(&fd->data, dr->at, addr);
  }
  if (fd->code.oom || fd->data.oom) {
    fd_fail(fd, "out of memory resolving fixups");
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* DWARF .debug_line and section metadata                                 */
/* ---------------------------------------------------------------------- */

enum {
  FD_SEC_NULL = 0,
  FD_SEC_TEXT,
  FD_SEC_RODATA,
  FD_SEC_DATA,
  FD_SEC_BSS,
  FD_SEC_SYMTAB,
  FD_SEC_STRTAB,
  FD_SEC_DEBUG_LINE,
  FD_SEC_DEBUG_INFO,
  FD_SEC_DEBUG_ABBREV,
  FD_SEC_DEBUG_STR,
  FD_SEC_DEBUG_LOC,
  FD_SEC_EH_FRAME,
  FD_SEC_EH_FRAME_HDR,
  FD_SEC_SHSTRTAB,
  FD_SEC_COUNT
};

typedef struct FdMetaLayout {
  size_t debug_off;
  size_t info_off;
  size_t abbrev_off;
  size_t dstr_off;
  size_t loc_off;
  size_t eh_off;
  size_t hdr_off;
  size_t sym_off;
  size_t str_off;
  size_t shstr_off;
  size_t shdr_off;
  size_t end;
} FdMetaLayout;

static const char *fd_debug_file_name(const char *source_path, char *buf,
                                      size_t cap) {
  const char *debug_file = "input.lore";
  if (source_path != NULL && source_path[0] != '\0' && buf != NULL &&
      cap > 0u) {
    const char *p = source_path;
    int absolute = (*p == '/' || *p == '\\') ? 1 : 0;
    if (!absolute && strlen(p) < cap &&
        dwarf_line_normalize_path(p, buf, cap) == DWARF_LINE_OK) {
      return buf;
    }
    /* Absolute paths must not leak host directories into reproducible
     * artifacts; keep the real leaf filename and drop the directory. */
    const char *leaf = p;
    for (const char *q = p; *q != '\0'; q++) {
      if (*q == '/' || *q == '\\') {
        leaf = q + 1;
      }
    }
    if (*leaf != '\0' && strlen(leaf) < cap &&
        dwarf_line_normalize_path(leaf, buf, cap) == DWARF_LINE_OK) {
      return buf;
    }
  }
  return debug_file;
}

static int fd_build_debug_line(Fd *fd, int for_exec, size_t code_off,
                               uint8_t **out_buf, size_t *out_len,
                               size_t *out_rows) {
  *out_buf = NULL;
  *out_len = 0u;
  *out_rows = 0u;
  DwarfLineOptions opts;
  memset(&opts, 0, sizeof(opts));
  opts.flags = DWARF_LINE_OPT_NORMALIZE_PATHS;
  DwarfLineBuilder *builder = NULL;
  int rc = dwarf_line_builder_new(&opts, &builder);
  if (rc != DWARF_LINE_OK) {
    if (rc == DWARF_LINE_ERR_NOMEM) {
      fd_fail(fd, "out of memory creating DWARF line builder");
    } else {
      fd_fail(fd, "failed to create DWARF line builder");
    }
    return 1;
  }
  char rel_buf[512];
  const char *debug_file =
      fd_debug_file_name(fd->source_path, rel_buf, sizeof(rel_buf));
  uint32_t file = 0u;
  rc = dwarf_line_add_file(builder, debug_file, &file);
  if (rc != DWARF_LINE_OK) {
    dwarf_line_builder_free(builder);
    if (rc == DWARF_LINE_ERR_NOMEM) {
      fd_fail(fd, "out of memory adding DWARF debug file");
    } else {
      fd_fail(fd, "failed to add DWARF debug file");
    }
    return 1;
  }
  uint64_t base = for_exec
                      ? (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)code_off
                      : 0u;
  uint64_t text_end = base + (uint64_t)fd->code.len;
  size_t ri = 0u;
  size_t added = 0u;
  const char *err = NULL;
  for (size_t seq = 0u; seq < fd->n_dline_ends; seq++) {
    size_t first = ri;
    while (ri < fd->n_dline_rows && fd->dline_rows[ri].seq == seq) {
      ri++;
    }
    if (ri == first) {
      continue;
    }
    uint64_t last_addr = 0u;
    int have_row = 0;
    for (size_t k = first; k < ri; k++) {
      const FdLineRow *row = &fd->dline_rows[k];
      if (row->off >= fd->code.len) {
        continue; /* clamp: never emit rows past the text end */
      }
      uint64_t addr = base + (uint64_t)row->off;
      if (have_row && addr <= last_addr) {
        continue; /* drop duplicate/backwards addresses */
      }
      rc = dwarf_line_add_row(builder, file, addr, row->line, row->col);
      if (rc != DWARF_LINE_OK) {
        err = "failed to record DWARF debug line row";
        goto debug_fail;
      }
      last_addr = addr;
      have_row = 1;
      added++;
    }
    if (!have_row) {
      continue;
    }
    uint64_t end_addr = base + (uint64_t)fd->dline_ends[seq];
    if (end_addr > text_end) {
      end_addr = text_end;
    }
    if (end_addr <= last_addr) {
      end_addr = last_addr + 1u;
      if (end_addr > text_end) {
        end_addr = text_end;
      }
    }
    if (end_addr <= last_addr) {
      continue; /* no valid end address inside .text; skip sequence */
    }
    rc = dwarf_line_end_sequence(builder, end_addr);
    if (rc != DWARF_LINE_OK) {
      err = "failed to close DWARF debug line sequence";
      goto debug_fail;
    }
  }
  /* Consume rows whose sequence was not closed (defensive; failures stop
   * lowering before metadata is built). */
  uint64_t leftover_last = 0u;
  int have_leftover = 0;
  while (ri < fd->n_dline_rows) {
    const FdLineRow *row = &fd->dline_rows[ri++];
    if (row->off >= fd->code.len) {
      continue;
    }
    uint64_t addr = base + (uint64_t)row->off;
    if (have_leftover && addr <= leftover_last) {
      continue;
    }
    rc = dwarf_line_add_row(builder, file, addr, row->line, row->col);
    if (rc != DWARF_LINE_OK) {
      err = "failed to record DWARF debug line row";
      goto debug_fail;
    }
    leftover_last = addr;
    have_leftover = 1;
    added++;
  }
  if (have_leftover && text_end > leftover_last) {
    rc = dwarf_line_end_sequence(builder, text_end);
    if (rc != DWARF_LINE_OK) {
      err = "failed to close DWARF debug line sequence";
      goto debug_fail;
    }
  }
  rc = dwarf_line_build(builder, out_buf, out_len);
  if (rc != DWARF_LINE_OK) {
    err = "failed to build DWARF .debug_line section";
    goto debug_fail;
  }
  *out_rows = added;
  dwarf_line_builder_free(builder);
  return 0;
debug_fail:
  dwarf_line_builder_free(builder);
  if (rc == DWARF_LINE_ERR_NOMEM) {
    fd_fail(fd, "out of memory building DWARF .debug_line");
  } else {
    fd_fail(fd, err != NULL ? err : "failed to build DWARF .debug_line");
  }
  return 1;
}

static uint32_t fd_strtab_add(Buf *str, const char *s) {
  if (str->oom || s == NULL) {
    return 0u;
  }
  size_t n = strlen(s) + 1u;
  if (str->len > (size_t)UINT32_MAX ||
      n > (size_t)UINT32_MAX - str->len) {
    str->oom = 1;
    return 0u;
  }
  uint32_t off = (uint32_t)str->len;
  (void)buf_append(str, s, n);
  return off;
}

static int fd_build_symbols(Fd *fd, size_t code_off, Buf *symtab,
                            Buf *strtab) {
  buf_u8(strtab, 0u);
  buf_zeros(symtab, 24u); /* null symbol */
  if (strtab->oom || symtab->oom) {
    fd_fail(fd, "out of memory building ELF symbol table");
    return 1;
  }
  for (size_t i = 0; i < fd->n_csyms; i++) {
    const FdCodeSym *cs = &fd->csyms[i];
    if (!cs->defined) {
      continue;
    }
    uint32_t name = fd_strtab_add(strtab, cs->name);
    if (strtab->oom) {
      fd_fail(fd, "out of memory building ELF symbol table");
      return 1;
    }
    uint64_t value = (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)code_off +
                     (uint64_t)cs->off;
    buf_u32(symtab, name);
    buf_u8(symtab, 0x12u); /* STB_GLOBAL | STT_FUNC */
    buf_u8(symtab, 0u);
    buf_u16(symtab, (uint16_t)FD_SEC_TEXT);
    buf_u64(symtab, value);
    buf_u64(symtab, 0u);
    if (symtab->oom) {
      fd_fail(fd, "out of memory building ELF symbol table");
      return 1;
    }
  }
  return 0;
}

static int fd_meta_advance(size_t *pos, size_t len) {
  if (len > SIZE_MAX - *pos) {
    return -1;
  }
  *pos += len;
  return 0;
}

static int fd_meta_layout(size_t base, size_t debug_len, size_t info_len,
                          size_t abbrev_len, size_t dstr_len, size_t loc_len,
                          size_t eh_len, size_t hdr_len, size_t sym_len,
                          size_t str_len, size_t shstr_len,
                          FdMetaLayout *out) {
  if (out == NULL) {
    return -1;
  }
  size_t pos = base;
  out->debug_off = pos;
  if (fd_meta_advance(&pos, debug_len) != 0) {
    return -1;
  }
  out->info_off = pos;
  if (fd_meta_advance(&pos, info_len) != 0) {
    return -1;
  }
  out->abbrev_off = pos;
  if (fd_meta_advance(&pos, abbrev_len) != 0) {
    return -1;
  }
  out->dstr_off = pos;
  if (fd_meta_advance(&pos, dstr_len) != 0) {
    return -1;
  }
  out->loc_off = pos;
  if (fd_meta_advance(&pos, loc_len) != 0) {
    return -1;
  }
  if (align_up_checked(pos, 8u, &pos) != 0) {
    return -1;
  }
  out->eh_off = pos;
  if (fd_meta_advance(&pos, eh_len) != 0) {
    return -1;
  }
  if (align_up_checked(pos, 8u, &pos) != 0) {
    return -1;
  }
  out->hdr_off = pos;
  if (fd_meta_advance(&pos, hdr_len) != 0) {
    return -1;
  }
  if (align_up_checked(pos, 8u, &pos) != 0) {
    return -1;
  }
  out->sym_off = pos;
  if (fd_meta_advance(&pos, sym_len) != 0) {
    return -1;
  }
  out->str_off = pos;
  if (fd_meta_advance(&pos, str_len) != 0) {
    return -1;
  }
  out->shstr_off = pos;
  if (fd_meta_advance(&pos, shstr_len) != 0) {
    return -1;
  }
  if (align_up_checked(pos, 8u, &pos) != 0) {
    return -1;
  }
  out->shdr_off = pos;
  size_t shdr_len = (size_t)FD_SEC_COUNT * 64u;
  if (fd_meta_advance(&pos, shdr_len) != 0) {
    return -1;
  }
  out->end = pos;
  return 0;
}

static void fd_write_shdr(Buf *out, size_t at, uint32_t name, uint32_t type,
                          uint64_t flags, uint64_t off, uint64_t size,
                          uint32_t link, uint32_t info, uint64_t align,
                          uint64_t entsize) {
  buf_patch32(out, at + 0u, name);
  buf_patch32(out, at + 4u, type);
  buf_patch64(out, at + 8u, flags);
  buf_patch64(out, at + 16u, 0u); /* sh_addr patched for allocated sections */
  buf_patch64(out, at + 24u, off);
  buf_patch64(out, at + 32u, size);
  buf_patch32(out, at + 40u, link);
  buf_patch32(out, at + 44u, info);
  buf_patch64(out, at + 48u, align);
  buf_patch64(out, at + 56u, entsize);
}

typedef struct FdoDwarf {
  uint8_t *info;
  size_t info_len;
  uint8_t *abbrev;
  size_t abbrev_len;
  uint8_t *str;
  size_t str_len;
  uint8_t *loc;
  size_t loc_len;
  uint8_t *eh_frame;
  size_t eh_frame_len;
  DwarfRelocList info_relocs;
  DwarfRelocList loc_relocs;
  DwarfRelocList eh_frame_relocs;
} FdoDwarf;

static void fdo_dwarf_free(FdoDwarf *d) {
  if (d->info != NULL) {
    dwarf_info_free_buffer(d->info);
  }
  if (d->abbrev != NULL) {
    dwarf_info_free_buffer(d->abbrev);
  }
  if (d->str != NULL) {
    dwarf_info_free_buffer(d->str);
  }
  if (d->loc != NULL) {
    dwarf_info_free_buffer(d->loc);
  }
  if (d->eh_frame != NULL) {
    dwarf_info_free_buffer(d->eh_frame);
  }
  free(d->info_relocs.v);
  free(d->loc_relocs.v);
  free(d->eh_frame_relocs.v);
  memset(d, 0, sizeof(*d));
}

/* Build deterministic .debug_info/.debug_abbrev/.debug_str/.eh_frame images.
 * Objects use .text-relative offsets; executables use final virtual
 * addresses (base + code_off + function offset), matching .debug_line. */
static int fd_build_dwarf(Fd *fd, int for_exec, size_t code_off,
                          FdoDwarf *out) {
  memset(out, 0, sizeof(*out));
  uint64_t base = for_exec
                      ? (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)code_off
                      : 0u;
  size_t nf = fd->n_dfuncs;
  DwarfFuncInfo *fi = NULL;
  DwarfLexBlock **tblocks = NULL;
  if (nf > 0u) {
    fi = (DwarfFuncInfo *)FD_CALLOC(nf, sizeof(DwarfFuncInfo));
    tblocks = (DwarfLexBlock **)FD_CALLOC(nf, sizeof(DwarfLexBlock *));
    if (fi == NULL || tblocks == NULL) {
      free(fi);
      free(tblocks);
      fd_fail(fd, "out of memory building DWARF info");
      return 1;
    }
    for (size_t i = 0; i < nf; i++) {
      const FdFunc *df = &fd->dfuncs[i];
      fi[i].name = df->name;
      fi[i].low_pc = base + (uint64_t)df->low_off;
      fi[i].high_pc = base + (uint64_t)df->high_off;
      fi[i].decl_file = 1u;
      fi[i].decl_line = df->decl_line;
      fi[i].body_pc = base + (uint64_t)df->body_off;
      fi[i].frame_size = 0u;
      fi[i].ret_type = df->ret_type;
      fi[i].params = df->params;
      fi[i].n_params = df->n_params;
      fi[i].locals = df->locals;
      fi[i].n_locals = df->n_locals;
      if (df->blocks != NULL && df->n_blocks > 0u) {
        if (fd_clone_lex_blocks(df->blocks, df->n_blocks, base,
                                &tblocks[i]) != 0) {
          for (size_t k = 0u; k < i; k++) {
            fd_free_lex_blocks(tblocks[k], fd->dfuncs[k].n_blocks);
          }
          free(tblocks);
          free(fi);
          fd_fail(fd, "out of memory translating DWARF lexical blocks");
          return 1;
        }
        fi[i].blocks = tblocks[i];
        fi[i].n_blocks = df->n_blocks;
      }
      fi[i].saved_regs = df->n_saved > 0u ? df->saved_regs : NULL;
      fi[i].saved_factored =
          df->n_saved > 0u ? df->saved_factored : NULL;
      fi[i].n_saved = df->n_saved;
    }
  }
  char rel_buf[512];
  const char *debug_file =
      fd_debug_file_name(fd->source_path, rel_buf, sizeof(rel_buf));
  DwarfInfoModule mod;
  memset(&mod, 0, sizeof(mod));
  mod.arch = DWARF_ARCH_X86_64;
  mod.source_name = debug_file;
  mod.comp_dir = ".";
  mod.text_low = base;
  mod.text_high = base + (uint64_t)fd->code.len;
  mod.funcs = fi;
  mod.n_funcs = nf;
  mod.type_pool = fd->type_pool;
  int rc = 0;
  DwarfInfoImages imgs;
  memset(&imgs, 0, sizeof(imgs));
  unsigned dw_flags = DWARF_INFO_LOC_LISTS |
                      (!for_exec ? (unsigned)DWARF_INFO_RELOCATABLE : 0u);
  rc = dwarf_info_build_ex(&mod, dw_flags, &imgs);
  if (rc == 0) {
    out->info = imgs.info;
    out->info_len = imgs.info_len;
    out->abbrev = imgs.abbrev;
    out->abbrev_len = imgs.abbrev_len;
    out->str = imgs.str;
    out->str_len = imgs.str_len;
    out->loc = imgs.loc;
    out->loc_len = imgs.loc_len;
    out->eh_frame = imgs.eh_frame;
    out->eh_frame_len = imgs.eh_frame_len;
    out->info_relocs = imgs.info_relocs;
    out->loc_relocs = imgs.loc_relocs;
    out->eh_frame_relocs = imgs.eh_frame_relocs;
  } else {
    dwarf_info_images_free(&imgs);
  }
  if (tblocks != NULL) {
    for (size_t i = 0; i < nf; i++) {
      if (tblocks[i] != NULL) {
        fd_free_lex_blocks(tblocks[i], fd->dfuncs[i].n_blocks);
      }
    }
    free(tblocks);
  }
  free(fi);
  if (rc != 0) {
    fdo_dwarf_free(out);
    fd_fail(fd, "failed to build DWARF info/unwind sections");
    return 1;
  }
  return 0;
}

/* Write one program header (PT_LOAD) at `at`. */
static void fd_write_phdr(Buf *out, size_t at, uint32_t flags, uint64_t off,
                          uint64_t vaddr, uint64_t filesz, uint64_t memsz) {
  buf_patch32(out, at + 0u, 1u); /* PT_LOAD */
  buf_patch32(out, at + 4u, flags);
  buf_patch64(out, at + 8u, off);
  buf_patch64(out, at + 16u, vaddr);
  buf_patch64(out, at + 24u, vaddr);
  buf_patch64(out, at + 32u, filesz);
  buf_patch64(out, at + 40u, memsz);
  buf_patch64(out, at + 48u, 0x1000u);
}

static int fd_write_elf(Fd *fd, FastDevResult *res) {
  int compact = fd->compact != 0;
  size_t code_len = fd->code.len;
  if (fd->rodata_len > fd->data.len || fd->bss_start < fd->rodata_len ||
      fd->bss_start > fd->data.len) {
    fd_fail(fd, "invalid data section split");
    return 1;
  }
  size_t data_file_len = fd->bss_start - fd->rodata_len;
  size_t bss_len =
      (fd->bt_len > 0u ? fd->bt_off : fd->data.len) - fd->bss_start;
  size_t rw_filesz = 0;
  if (align_up_checked(data_file_len, 8u, &rw_filesz) != 0 ||
      bss_len > SIZE_MAX - rw_filesz) {
    fd_fail(fd, "image layout overflow");
    return 1;
  }
  size_t rw_memsz = 0;
  if (align_up_checked(rw_filesz + bss_len, 8u, &rw_memsz) != 0) {
    fd_fail(fd, "image layout overflow");
    return 1;
  }
  /* Compact mode drops the file-backed copy of the writable data blob when
   * it is entirely zero: the whole writable region becomes NOBITS and the
   * image ends at the last readable byte. */
  if (compact) {
    int all_zero = 1;
    for (size_t i = fd->rodata_len; i < fd->bss_start; i++) {
      if (fd->data.data[i] != 0u) {
        all_zero = 0;
        break;
      }
    }
    if (all_zero) {
      rw_filesz = 0u;
      if (align_up_checked(data_file_len + bss_len, 8u, &rw_memsz) != 0) {
        fd_fail(fd, "image layout overflow");
        return 1;
      }
    }
  }
  int rw_needed = rw_filesz != 0u || rw_memsz != 0u;
  /* ELF header plus one program header per PT_LOAD: compact images fold
   * .rodata into the R+X text segment and omit an empty R+W segment. */
  size_t nph = compact ? (rw_needed ? 2u : 1u) : 3u;
  size_t code_off = 64u + nph * 56u;
  if (code_len > SIZE_MAX - code_off) {
    fd_fail(fd, "image layout overflow");
    return 1;
  }
  size_t code_end = code_off + code_len;
  size_t ro_off = 0;
  if (align_up_checked(code_end, compact ? 8u : 0x1000u, &ro_off) != 0) {
    fd_fail(fd, "image layout overflow");
    return 1;
  }
  size_t ro_len = 0;
  if (align_up_checked(fd->rodata_len, 8u, &ro_len) != 0 ||
      ro_len > SIZE_MAX - ro_off) {
    fd_fail(fd, "image layout overflow");
    return 1;
  }
  size_t rw_off = 0;
  if (align_up_checked(ro_off + ro_len, 0x1000u, &rw_off) != 0 ||
      rw_filesz > SIZE_MAX - rw_off) {
    fd_fail(fd, "image layout overflow");
    return 1;
  }
  if (fd_resolve(fd, code_off, ro_off, rw_off) != 0) {
    return 1;
  }
  size_t start_id = fd_codesym_get(fd, "_start");
  if (fd->failed || start_id >= fd->n_csyms ||
      !fd->csyms[start_id].defined) {
    fd_fail(fd, "missing _start entry symbol");
    return 1;
  }
  uint64_t entry_vaddr = (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)code_off +
                         (uint64_t)fd->csyms[start_id].off;
  uint64_t ro_vaddr = (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)ro_off;
  uint64_t rw_vaddr = (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)rw_off;
  size_t image_size = rw_off + rw_filesz;
  if (compact && !rw_needed) {
    image_size = ro_off + ro_len;
  }
  if (image_size < code_off || image_size < ro_off + ro_len) {
    fd_fail(fd, "image layout overflow");
    return 1;
  }
  if (compact) {
    /* Size-optimised image: no section table, symbol table, DWARF or
     * unwind metadata; .rodata shares the R+X text segment and writable
     * state is NOBITS.  Still pure W^X and byte-deterministic. */
    Buf out;
    memset(&out, 0, sizeof(out));
    int rc = 1;
    const char *err = NULL;
    if (buf_zeros(&out, code_off) != 0 ||
        buf_append(&out, fd->code.data, code_len) != 0 ||
        (out.len < ro_off && buf_zeros(&out, ro_off - out.len) != 0) ||
        buf_append(&out, fd->data.data, fd->rodata_len) != 0 ||
        (out.len < ro_off + ro_len &&
         buf_zeros(&out, ro_off + ro_len - out.len) != 0) ||
        (out.len < rw_off && buf_zeros(&out, rw_off - out.len) != 0) ||
        (rw_filesz != 0u &&
         buf_append(&out, fd->data.data + fd->rodata_len, rw_filesz) != 0) ||
        (out.len < image_size &&
         buf_zeros(&out, image_size - out.len) != 0)) {
      err = "out of memory writing compact ELF image";
      goto compact_cleanup;
    }
    if (out.oom || fd->code.oom || fd->data.oom || fd->failed ||
        out.len != image_size) {
      err = "out of memory writing compact ELF image";
      goto compact_cleanup;
    }
    static const uint8_t ehdr[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0,
                                     0,    0,   0,   0,   0, 0, 0, 0};
    memcpy(out.data, ehdr, sizeof(ehdr));
    buf_patch16(&out, 16u, 2u);  /* ET_EXEC */
    buf_patch16(&out, 18u, 62u); /* EM_X86_64 */
    buf_patch32(&out, 20u, 1u);
    buf_patch64(&out, 24u, entry_vaddr);
    buf_patch64(&out, 32u, 64u); /* e_phoff */
    buf_patch64(&out, 40u, 0u);  /* no section header table */
    buf_patch32(&out, 48u, 0u);  /* flags */
    buf_patch16(&out, 52u, 64u);
    buf_patch16(&out, 54u, 56u);
    buf_patch16(&out, 56u, (uint16_t)nph);
    buf_patch16(&out, 58u, 64u); /* e_shentsize */
    buf_patch16(&out, 60u, 0u);  /* e_shnum */
    buf_patch16(&out, 62u, 0u);  /* e_shstrndx */
    fd_write_phdr(&out, 64u, 5u, 0u, (uint64_t)FAST_DEV_BASE_VADDR,
                  (uint64_t)(ro_off + ro_len),
                  (uint64_t)(ro_off + ro_len));
    if (nph == 2u) {
      fd_write_phdr(&out, 64u + 56u, 6u, (uint64_t)rw_off, rw_vaddr,
                    (uint64_t)rw_filesz, (uint64_t)rw_memsz);
    }
    if (out.oom) {
      err = "out of memory writing compact ELF image";
      goto compact_cleanup;
    }
    fd->stats.code_bytes = code_len;
    fd->stats.rodata_bytes = fd->rodata_len;
    fd->stats.data_bytes = rw_filesz;
    fd->stats.bss_bytes = rw_memsz - rw_filesz;
    fd->stats.image_bytes = out.len;
    fd->stats.debug_line_bytes = 0u;
    fd->stats.debug_info_bytes = 0u;
    fd->stats.debug_abbrev_bytes = 0u;
    fd->stats.debug_str_bytes = 0u;
    fd->stats.debug_loc_bytes = 0u;
    fd->stats.eh_frame_bytes = 0u;
    fd->stats.debug_rows = 0u;
    fd->stats.compact_image = 1u;
    res->image = out.data;
    res->len = out.len;
    res->entry_vaddr = (size_t)entry_vaddr;
    res->code_offset = code_off;
    res->rodata_offset = ro_off;
    res->data_offset = rw_needed ? rw_off : ro_off + ro_len;
    res->stats = fd->stats;
    rc = 0;
  compact_cleanup:
    if (rc != 0) {
      if (!fd->failed) {
        fd_fail(fd, err != NULL ? err : "out of memory writing compact ELF");
      }
      buf_free(&out);
    }
    return rc;
  }
  uint8_t *debug_data = NULL;
  size_t debug_len = 0u;
  size_t debug_rows = 0u;
  FdoDwarf dw;
  memset(&dw, 0, sizeof(dw));
  if (fd_build_debug_line(fd, 1, code_off, &debug_data, &debug_len,
                          &debug_rows) != 0) {
    return 1;
  }
  if (fd_build_dwarf(fd, 1, code_off, &dw) != 0) {
    dwarf_line_free_buffer(debug_data);
    return 1;
  }
  uint8_t *hdr_data = NULL;
  size_t hdr_len = 0u;
  if (dw.eh_frame_len > 0u && dwarf_eh_frame_hdr_build == NULL) {
    fd_fail(fd, "failed to build .eh_frame_hdr section");
    fdo_dwarf_free(&dw);
    dwarf_line_free_buffer(debug_data);
    return 1;
  }
  if (dw.eh_frame_len > 0u &&
      (dwarf_eh_frame_hdr_build(dw.eh_frame, dw.eh_frame_len, 0u, 0u,
                                &hdr_data, &hdr_len) != 0 ||
       hdr_data == NULL || hdr_len == 0u)) {
    fd_fail(fd, "failed to build .eh_frame_hdr section");
    free(hdr_data);
    fdo_dwarf_free(&dw);
    dwarf_line_free_buffer(debug_data);
    return 1;
  }
  Buf shstr;
  Buf strtab;
  Buf symtab;
  Buf out;
  memset(&shstr, 0, sizeof(shstr));
  memset(&strtab, 0, sizeof(strtab));
  memset(&symtab, 0, sizeof(symtab));
  memset(&out, 0, sizeof(out));
  int rc = 1;
  const char *err = NULL;
  buf_u8(&shstr, 0u);
  uint32_t n_text = fd_strtab_add(&shstr, ".text");
  uint32_t n_rodata = fd_strtab_add(&shstr, ".rodata");
  uint32_t n_data = fd_strtab_add(&shstr, ".data");
  uint32_t n_bss = fd_strtab_add(&shstr, ".bss");
  uint32_t n_symtab = fd_strtab_add(&shstr, ".symtab");
  uint32_t n_strtab = fd_strtab_add(&shstr, ".strtab");
  uint32_t n_debug = fd_strtab_add(&shstr, ".debug_line");
  uint32_t n_info = fd_strtab_add(&shstr, ".debug_info");
  uint32_t n_abbrev = fd_strtab_add(&shstr, ".debug_abbrev");
  uint32_t n_dstr = fd_strtab_add(&shstr, ".debug_str");
  uint32_t n_loc = fd_strtab_add(&shstr, ".debug_loc");
  uint32_t n_eh = fd_strtab_add(&shstr, ".eh_frame");
  uint32_t n_hdr = fd_strtab_add(&shstr, ".eh_frame_hdr");
  uint32_t n_shstr = fd_strtab_add(&shstr, ".shstrtab");
  if (shstr.oom) {
    err = "out of memory writing ELF section names";
    goto cleanup;
  }
  if (fd_build_symbols(fd, code_off, &symtab, &strtab) != 0) {
    goto cleanup;
  }
  FdMetaLayout layout;
  if (fd_meta_layout(code_end, debug_len, dw.info_len, dw.abbrev_len,
                     dw.str_len, dw.loc_len, dw.eh_frame_len, hdr_len,
                     symtab.len, strtab.len, shstr.len, &layout) != 0) {
    err = "ELF metadata layout overflow";
    goto cleanup;
  }
  size_t final_size = image_size;
  if (layout.end > ro_off) {
    size_t meta_start = 0;
    if (align_up_checked(image_size, 8u, &meta_start) != 0 ||
        fd_meta_layout(meta_start, debug_len, dw.info_len, dw.abbrev_len,
                       dw.str_len, dw.loc_len, dw.eh_frame_len, hdr_len,
                       symtab.len, strtab.len, shstr.len, &layout) != 0) {
      err = "ELF metadata layout overflow";
      goto cleanup;
    }
    final_size = layout.end;
    if (final_size < image_size) {
      err = "ELF metadata layout overflow";
      goto cleanup;
    }
  }
  if (hdr_data != NULL && hdr_len > 0u) {
    uint8_t *rebuilt = NULL;
    size_t rebuilt_len = 0u;
    if (dwarf_eh_frame_hdr_build(
            dw.eh_frame, dw.eh_frame_len,
            (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)layout.eh_off,
            (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)layout.hdr_off,
            &rebuilt, &rebuilt_len) != 0 ||
        rebuilt == NULL || rebuilt_len != hdr_len) {
      free(rebuilt);
      err = "failed to build .eh_frame_hdr section";
      goto cleanup;
    }
    free(hdr_data);
    hdr_data = rebuilt;
  }
  if (buf_zeros(&out, code_off) != 0 ||
      buf_append(&out, fd->code.data, code_len) != 0 ||
      (out.len < ro_off && buf_zeros(&out, ro_off - out.len) != 0) ||
      buf_append(&out, fd->data.data, fd->rodata_len) != 0 ||
      (out.len < ro_off + ro_len &&
       buf_zeros(&out, ro_off + ro_len - out.len) != 0) ||
      (out.len < rw_off && buf_zeros(&out, rw_off - out.len) != 0) ||
      buf_append(&out, fd->data.data + fd->rodata_len, data_file_len) != 0 ||
      (out.len < rw_off + rw_filesz &&
       buf_zeros(&out, rw_off + rw_filesz - out.len) != 0) ||
      (out.len < final_size &&
       buf_zeros(&out, final_size - out.len) != 0)) {
    err = "out of memory writing ELF image";
    goto cleanup;
  }
  if (out.oom) {
    err = "out of memory writing ELF image";
    goto cleanup;
  }
  buf_write(&out, layout.debug_off, debug_data, debug_len);
  buf_write(&out, layout.info_off, dw.info, dw.info_len);
  buf_write(&out, layout.abbrev_off, dw.abbrev, dw.abbrev_len);
  buf_write(&out, layout.dstr_off, dw.str, dw.str_len);
  buf_write(&out, layout.loc_off, dw.loc, dw.loc_len);
  buf_write(&out, layout.eh_off, dw.eh_frame, dw.eh_frame_len);
  if (hdr_data != NULL && hdr_len > 0u) {
    buf_write(&out, layout.hdr_off, hdr_data, hdr_len);
  }
  buf_write(&out, layout.sym_off, symtab.data, symtab.len);
  buf_write(&out, layout.str_off, strtab.data, strtab.len);
  buf_write(&out, layout.shstr_off, shstr.data, shstr.len);
  if (out.oom) {
    err = "out of memory writing ELF metadata";
    goto cleanup;
  }
  static const uint8_t ehdr[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0,
                                  0,    0,   0,   0,   0, 0, 0, 0};
  memcpy(out.data, ehdr, sizeof(ehdr));
  buf_patch16(&out, 16u, 2u);  /* ET_EXEC */
  buf_patch16(&out, 18u, 62u); /* EM_X86_64 */
  buf_patch32(&out, 20u, 1u);
  buf_patch64(&out, 24u, entry_vaddr);
  buf_patch64(&out, 32u, 64u); /* e_phoff */
  buf_patch64(&out, 40u, (uint64_t)layout.shdr_off);
  buf_patch32(&out, 48u, 0u);
  buf_patch16(&out, 52u, 64u);
  buf_patch16(&out, 54u, 56u);
  buf_patch16(&out, 56u, 3u);
  buf_patch16(&out, 58u, 64u); /* e_shentsize */
  buf_patch16(&out, 60u, (uint16_t)FD_SEC_COUNT);
  buf_patch16(&out, 62u, (uint16_t)FD_SEC_SHSTRTAB);
  size_t ph0 = 64u;
  buf_patch32(&out, ph0 + 0u, 1u); /* PT_LOAD */
  buf_patch32(&out, ph0 + 4u, 5u); /* PF_R | PF_X */
  buf_patch64(&out, ph0 + 8u, 0u);
  buf_patch64(&out, ph0 + 16u, (uint64_t)FAST_DEV_BASE_VADDR);
  buf_patch64(&out, ph0 + 24u, (uint64_t)FAST_DEV_BASE_VADDR);
  buf_patch64(&out, ph0 + 32u, (uint64_t)(code_off + code_len));
  buf_patch64(&out, ph0 + 40u, (uint64_t)(code_off + code_len));
  buf_patch64(&out, ph0 + 48u, 0x1000u);
  size_t ph1 = 64u + 56u;
  buf_patch32(&out, ph1 + 0u, 1u); /* PT_LOAD */
  buf_patch32(&out, ph1 + 4u, 4u); /* PF_R (read-only .rodata) */
  buf_patch64(&out, ph1 + 8u, (uint64_t)ro_off);
  buf_patch64(&out, ph1 + 16u, ro_vaddr);
  buf_patch64(&out, ph1 + 24u, ro_vaddr);
  buf_patch64(&out, ph1 + 32u, (uint64_t)ro_len);
  buf_patch64(&out, ph1 + 40u, (uint64_t)ro_len);
  buf_patch64(&out, ph1 + 48u, 0x1000u);
  size_t ph2 = 64u + 2u * 56u;
  buf_patch32(&out, ph2 + 0u, 1u); /* PT_LOAD */
  buf_patch32(&out, ph2 + 4u, 6u); /* PF_R | PF_W */
  buf_patch64(&out, ph2 + 8u, (uint64_t)rw_off);
  buf_patch64(&out, ph2 + 16u, rw_vaddr);
  buf_patch64(&out, ph2 + 24u, rw_vaddr);
  buf_patch64(&out, ph2 + 32u, (uint64_t)rw_filesz);
  buf_patch64(&out, ph2 + 40u, (uint64_t)rw_memsz);
  buf_patch64(&out, ph2 + 48u, 0x1000u);
  size_t sh = layout.shdr_off;
  fd_write_shdr(&out, sh + (size_t)FD_SEC_TEXT * 64u, n_text, 1u, 6u,
                (uint64_t)code_off, (uint64_t)code_len, 0u, 0u, 16u, 0u);
  buf_patch64(&out, sh + (size_t)FD_SEC_TEXT * 64u + 16u,
              (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)code_off);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_RODATA * 64u, n_rodata, 1u, 2u,
                (uint64_t)ro_off, (uint64_t)fd->rodata_len, 0u, 0u, 8u, 0u);
  buf_patch64(&out, sh + (size_t)FD_SEC_RODATA * 64u + 16u, ro_vaddr);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_DATA * 64u, n_data, 1u, 3u,
                (uint64_t)rw_off, (uint64_t)data_file_len, 0u, 0u, 8u, 0u);
  buf_patch64(&out, sh + (size_t)FD_SEC_DATA * 64u + 16u, rw_vaddr);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_BSS * 64u, n_bss, 8u, 3u,
                (uint64_t)(rw_off + rw_filesz), (uint64_t)bss_len, 0u, 0u, 8u,
                0u);
  buf_patch64(&out, sh + (size_t)FD_SEC_BSS * 64u + 16u,
              rw_vaddr + (uint64_t)rw_filesz);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_SYMTAB * 64u, n_symtab, 2u, 0u,
                (uint64_t)layout.sym_off, (uint64_t)symtab.len,
                (uint32_t)FD_SEC_STRTAB, 1u, 8u, 24u);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_STRTAB * 64u, n_strtab, 3u, 0u,
                (uint64_t)layout.str_off, (uint64_t)strtab.len, 0u, 0u, 1u,
                0u);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_DEBUG_LINE * 64u, n_debug, 1u, 0u,
                (uint64_t)layout.debug_off, (uint64_t)debug_len, 0u, 0u, 1u,
                0u);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_DEBUG_INFO * 64u, n_info, 1u, 0u,
                (uint64_t)layout.info_off, (uint64_t)dw.info_len, 0u, 0u, 1u,
                0u);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_DEBUG_ABBREV * 64u, n_abbrev, 1u,
                0u, (uint64_t)layout.abbrev_off, (uint64_t)dw.abbrev_len, 0u,
                0u, 1u, 0u);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_DEBUG_STR * 64u, n_dstr, 1u, 0u,
                (uint64_t)layout.dstr_off, (uint64_t)dw.str_len, 0u, 0u, 1u,
                0u);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_DEBUG_LOC * 64u, n_loc, 1u, 0u,
                (uint64_t)layout.loc_off, (uint64_t)dw.loc_len, 0u, 0u, 1u,
                0u);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_EH_FRAME * 64u, n_eh, 1u, 0u,
                (uint64_t)layout.eh_off, (uint64_t)dw.eh_frame_len, 0u, 0u,
                8u, 0u);
  buf_patch64(&out, sh + (size_t)FD_SEC_EH_FRAME * 64u + 16u,
              (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)layout.eh_off);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_EH_FRAME_HDR * 64u, n_hdr, 1u, 0u,
                (uint64_t)layout.hdr_off, (uint64_t)hdr_len, 0u, 0u, 8u, 0u);
  buf_patch64(&out, sh + (size_t)FD_SEC_EH_FRAME_HDR * 64u + 16u,
              (uint64_t)FAST_DEV_BASE_VADDR + (uint64_t)layout.hdr_off);
  fd_write_shdr(&out, sh + (size_t)FD_SEC_SHSTRTAB * 64u, n_shstr, 3u, 0u,
                (uint64_t)layout.shstr_off, (uint64_t)shstr.len, 0u, 0u, 1u,
                0u);
  if (out.oom || fd->code.oom || fd->data.oom || fd->failed ||
      out.len != final_size) {
    err = "out of memory writing ELF image";
    goto cleanup;
  }
  fd->stats.code_bytes = code_len;
  fd->stats.rodata_bytes = fd->rodata_len;
  fd->stats.data_bytes = data_file_len;
  fd->stats.bss_bytes = bss_len;
  fd->stats.image_bytes = out.len;
  fd->stats.debug_line_bytes = debug_len;
  fd->stats.debug_info_bytes = dw.info_len;
  fd->stats.debug_abbrev_bytes = dw.abbrev_len;
  fd->stats.debug_str_bytes = dw.str_len;
  fd->stats.debug_loc_bytes = dw.loc_len;
  fd->stats.eh_frame_bytes = dw.eh_frame_len;
  fd->stats.debug_rows = debug_rows;
  res->image = out.data;
  res->len = out.len;
  res->entry_vaddr = (size_t)entry_vaddr;
  res->code_offset = code_off;
  res->rodata_offset = ro_off;
  res->data_offset = rw_off;
  res->stats = fd->stats;
  rc = 0;
cleanup:
  if (rc != 0) {
    if (!fd->failed) {
      fd_fail(fd, err != NULL ? err : "out of memory writing ELF image");
    }
    buf_free(&out);
  }
  buf_free(&shstr);
  buf_free(&strtab);
  buf_free(&symtab);
  free(hdr_data);
  if (debug_data != NULL) {
    dwarf_line_free_buffer(debug_data);
  }
  fdo_dwarf_free(&dw);
  return rc;
}
/* ---------------------------------------------------------------------- */
/* Relocatable ELF64 ET_REL object writer                                 */
/* ---------------------------------------------------------------------- */

enum {
  FDO_NULL = 0,
  FDO_TEXT,
  FDO_RODATA,
  FDO_DATA,
  FDO_BSS,
  FDO_RELA_TEXT,
  FDO_RELA_RODATA,
  FDO_RELA_DATA,
  FDO_SYMTAB,
  FDO_STRTAB,
  FDO_SHSTRTAB,
  FDO_NOTE,
  FDO_DEBUG_LINE,
  FDO_DEBUG_INFO,
  FDO_DEBUG_ABBREV,
  FDO_DEBUG_STR,
  FDO_DEBUG_LOC,
  FDO_EH_FRAME,
  FDO_RELA_DEBUG_LINE,
  FDO_RELA_DEBUG_INFO,
  FDO_RELA_DEBUG_LOC,
  FDO_RELA_EH_FRAME,
  FDO_COUNT
};

typedef struct FdoSym {
  uint32_t name;
  uint8_t info;
  uint8_t other;
  uint16_t shndx;
  uint64_t value;
  uint64_t size;
} FdoSym;

typedef struct FdoSymTab {
  FdoSym *v;
  size_t n;
  size_t cap;
  Buf str;
} FdoSymTab;

static int fd_resolve_internal_code(Fd *fd) {
  for (size_t i = 0; i < fd->n_fixups; i++) {
    const FdFixup *f = &fd->fixups[i];
    if (f->kind == FIX_LABEL) {
      if (f->id >= fd->n_labels || fd->label_off[f->id] == SIZE_MAX) {
        fd_fail(fd, "unresolved internal label");
        return 1;
      }
      if (f->off > fd->code.len || fd->code.len - f->off < 4u) {
        fd_fail(fd, "fixup offset out of range");
        return 1;
      }
      int64_t disp = (int64_t)fd->label_off[f->id] -
                     ((int64_t)f->off + 4) + f->addend;
      if (disp < INT32_MIN || disp > INT32_MAX) {
        fd_fail(fd, "branch out of range");
        return 1;
      }
      buf_patch32(&fd->code, f->off, (uint32_t)(int32_t)disp);
    } else if (f->kind == FIX_CSYM) {
      if (f->id >= fd->n_csyms) {
        fd_fail(fd, "invalid code symbol fixup");
        return 1;
      }
      const FdCodeSym *cs = &fd->csyms[f->id];
      if (!cs->defined) {
        continue; /* leave zero for PLT32 relocation */
      }
      if (f->off > fd->code.len || fd->code.len - f->off < 4u) {
        fd_fail(fd, "fixup offset out of range");
        return 1;
      }
      int64_t disp = (int64_t)cs->off - ((int64_t)f->off + 4) + f->addend;
      if (disp < INT32_MIN || disp > INT32_MAX) {
        fd_fail(fd, "call out of range");
        return 1;
      }
      buf_patch32(&fd->code, f->off, (uint32_t)(int32_t)disp);
    } else {
      if (f->off > fd->code.len || fd->code.len - f->off < 4u) {
        fd_fail(fd, "fixup offset out of range");
        return 1;
      }
    }
  }
  if (fd->code.oom) {
    fd_fail(fd, "out of memory resolving fixups");
    return 1;
  }
  return 0;
}

static size_t fd_find_dsym(const Fd *fd, size_t off) {
  for (size_t i = 0; i < fd->n_dsyms; i++) {
    if (fd->dsyms[i].off == off) {
      return i;
    }
  }
  return SIZE_MAX;
}

static int fd_data_off_section(const Fd *fd, size_t off, uint16_t *shndx,
                               uint64_t *value) {
  if (fd->bt_len > 0u && off >= fd->bt_off &&
      off - fd->bt_off < fd->bt_len) {
    *shndx = (uint16_t)FDO_DATA;
    *value = (uint64_t)(fd->bss_start - fd->rodata_len) +
             (uint64_t)(off - fd->bt_off);
    return 0;
  }
  if (off < fd->rodata_len) {
    *shndx = (uint16_t)FDO_RODATA;
    *value = (uint64_t)off;
    return 0;
  }
  if (off < fd->bss_start) {
    *shndx = (uint16_t)FDO_DATA;
    *value = (uint64_t)(off - fd->rodata_len);
    return 0;
  }
  if (off < fd->data.len) {
    *shndx = (uint16_t)FDO_BSS;
    *value = (uint64_t)(off - fd->bss_start);
    return 0;
  }
  return -1;
}

static int fdo_sym_add(Fd *fd, FdoSymTab *st, uint32_t name, uint8_t bind,
                       uint8_t type, uint16_t shndx, uint64_t value,
                       uint64_t size, size_t *out_idx) {
  if (fd->failed) {
    return 1;
  }
  if (st->n == st->cap) {
    size_t ncap = st->cap == 0 ? 32u : st->cap * 2u;
    FdoSym *grown = (FdoSym *)FD_REALLOC(st->v, ncap * sizeof(FdoSym));
    if (grown == NULL) {
      fd_fail(fd, "out of memory building ELF symbol table");
      return 1;
    }
    st->v = grown;
    st->cap = ncap;
  }
  FdoSym *e = &st->v[st->n];
  e->name = name;
  e->info = (uint8_t)(((unsigned)bind << 4) | ((unsigned)type & 0x0fu));
  e->other = 0;
  e->shndx = shndx;
  e->value = value;
  e->size = size;
  if (out_idx != NULL) {
    *out_idx = st->n;
  }
  st->n++;
  return 0;
}

static int fdo_rela_add(Buf *b, uint64_t off, uint32_t sym, uint32_t type,
                        int64_t addend) {
  buf_u64(b, off);
  buf_u64(b, ((uint64_t)sym << 32) | (uint64_t)type);
  buf_u64(b, (uint64_t)addend);
  return b->oom ? 1 : 0;
}

static size_t fdo_place_section(Buf *out, const uint8_t *data, size_t len,
                                size_t align) {
  if (out->oom) {
    return 0;
  }
  size_t target = 0;
  if (align_up_checked(out->len, align, &target) != 0) {
    out->oom = 1;
    return 0;
  }
  if (target > out->len && buf_zeros(out, target - out->len) != 0) {
    return 0;
  }
  size_t off = out->len;
  if (len > 0u && data != NULL && buf_append(out, data, len) != 0) {
    return 0;
  }
  return off;
}

static int fd_write_object(Fd *fd, uint8_t **out_buf, size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0u;
  if (fd->rodata_len > fd->data.len || fd->bss_start < fd->rodata_len ||
      fd->bss_start > fd->data.len) {
    fd_fail(fd, "invalid data section split");
    return 1;
  }
  if (fd->code.len > 0u && fd->code.data == NULL) {
    fd_fail(fd, "missing code buffer");
    return 1;
  }
  if (fd_resolve_internal_code(fd) != 0) {
    return 1;
  }
  FdoSymTab st;
  memset(&st, 0, sizeof(st));
  buf_u8(&st.str, 0u);
  if (st.str.oom) {
    fd_fail(fd, "out of memory building ELF symbol table");
    return 1;
  }
  int rc = 1;
  const char *err = NULL;
  char unresolved_msg[256];
  size_t *data_idx = NULL;
  size_t *code_idx = NULL;
  Buf rela_text;
  Buf rela_rodata;
  Buf rela_data;
  Buf rela_dline;
  Buf rela_dinfo;
  Buf rela_dloc;
  Buf rela_eh;
  Buf symtab;
  Buf shstr;
  Buf out;
  memset(&rela_text, 0, sizeof(rela_text));
  memset(&rela_rodata, 0, sizeof(rela_rodata));
  memset(&rela_data, 0, sizeof(rela_data));
  memset(&rela_dline, 0, sizeof(rela_dline));
  memset(&rela_dinfo, 0, sizeof(rela_dinfo));
  memset(&rela_dloc, 0, sizeof(rela_dloc));
  memset(&rela_eh, 0, sizeof(rela_eh));
  memset(&symtab, 0, sizeof(symtab));
  memset(&shstr, 0, sizeof(shstr));
  memset(&out, 0, sizeof(out));
  uint8_t *debug_data = NULL;
  size_t debug_len = 0u;
  size_t debug_rows = 0u;
  DwarfRelocList line_relocs;
  memset(&line_relocs, 0, sizeof(line_relocs));
  FdoDwarf dw;
  memset(&dw, 0, sizeof(dw));

  /* Build symbol table. */
  if (fdo_sym_add(fd, &st, 0u, 0u, 0u, 0u, 0u, 0u, NULL) != 0) {
    goto cleanup;
  }
  for (int sec = FDO_TEXT; sec <= FDO_BSS; sec++) {
    if (fdo_sym_add(fd, &st, 0u, 0u, 3u, (uint16_t)sec, 0u, 0u, NULL) != 0) {
      goto cleanup;
    }
  }
  size_t sym_dline = 0u, sym_dabbrev = 0u, sym_dstr = 0u, sym_dloc = 0u;
  if (fdo_sym_add(fd, &st, 0u, 0u, 3u, (uint16_t)FDO_DEBUG_LINE, 0u, 0u,
                  &sym_dline) != 0 ||
      fdo_sym_add(fd, &st, 0u, 0u, 3u, (uint16_t)FDO_DEBUG_ABBREV, 0u, 0u,
                  &sym_dabbrev) != 0 ||
      fdo_sym_add(fd, &st, 0u, 0u, 3u, (uint16_t)FDO_DEBUG_STR, 0u, 0u,
                  &sym_dstr) != 0 ||
      fdo_sym_add(fd, &st, 0u, 0u, 3u, (uint16_t)FDO_DEBUG_LOC, 0u, 0u,
                  &sym_dloc) != 0) {
    goto cleanup;
  }
  data_idx = (size_t *)FD_CALLOC(fd->n_dsyms == 0u ? 1u : fd->n_dsyms,
                                 sizeof(size_t));
  code_idx = (size_t *)FD_CALLOC(fd->n_csyms == 0u ? 1u : fd->n_csyms,
                                 sizeof(size_t));
  if (data_idx == NULL || code_idx == NULL) {
    err = "out of memory building ELF symbol table";
    goto cleanup;
  }
  for (size_t i = 0; i < fd->n_dsyms; i++) {
    const FdDataSym *ds = &fd->dsyms[i];
    data_idx[i] = SIZE_MAX;
    if (ds->global) {
      continue;
    }
    uint16_t shndx = 0u;
    uint64_t value = 0u;
    if (fd_data_off_section(fd, ds->off, &shndx, &value) != 0) {
      err = "data symbol out of range";
      goto cleanup;
    }
    uint32_t name = fd_strtab_add(&st.str, ds->name);
    if (st.str.oom ||
        fdo_sym_add(fd, &st, name, 0u, 1u, shndx, value, ds->size,
                    &data_idx[i]) != 0) {
      err = "out of memory building ELF symbol table";
      goto cleanup;
    }
  }
  /* Local code symbols first (ELF requires locals before globals). */
  for (size_t i = 0; i < fd->n_csyms; i++) {
    const FdCodeSym *cs = &fd->csyms[i];
    code_idx[i] = SIZE_MAX;
    if (!cs->defined || cs->global) {
      continue;
    }
    uint32_t name = fd_strtab_add(&st.str, cs->name);
    if (st.str.oom ||
        fdo_sym_add(fd, &st, name, 0u, cs->is_func ? 2u : 0u,
                    (uint16_t)FDO_TEXT, (uint64_t)cs->off, 0u,
                    &code_idx[i]) != 0) {
      err = "out of memory building ELF symbol table";
      goto cleanup;
    }
  }
  uint32_t first_global = (uint32_t)st.n;
  for (size_t i = 0; i < fd->n_dsyms; i++) {
    const FdDataSym *ds = &fd->dsyms[i];
    if (!ds->global) {
      continue;
    }
    uint16_t shndx = 0u;
    uint64_t value = 0u;
    if (fd_data_off_section(fd, ds->off, &shndx, &value) != 0) {
      err = "data symbol out of range";
      goto cleanup;
    }
    uint32_t name = fd_strtab_add(&st.str, ds->name);
    if (st.str.oom ||
        fdo_sym_add(fd, &st, name, 1u, 1u, shndx, value, ds->size,
                    &data_idx[i]) != 0) {
      err = "out of memory building ELF symbol table";
      goto cleanup;
    }
  }
  for (size_t i = 0; i < fd->n_csyms; i++) {
    const FdCodeSym *cs = &fd->csyms[i];
    if (cs->defined && cs->global) {
      uint32_t name = fd_strtab_add(&st.str, cs->name);
      if (st.str.oom ||
          fdo_sym_add(fd, &st, name, 1u, cs->is_func ? 2u : 0u,
                      (uint16_t)FDO_TEXT, (uint64_t)cs->off, 0u,
                      &code_idx[i]) != 0) {
        err = "out of memory building ELF symbol table";
        goto cleanup;
      }
    } else if (!cs->defined) {
      uint32_t name = fd_strtab_add(&st.str, cs->name);
      if (st.str.oom ||
          fdo_sym_add(fd, &st, name, 1u, 0u, 0u, 0u, 0u, &code_idx[i]) != 0) {
        err = "out of memory building ELF symbol table";
        goto cleanup;
      }
    }
  }
  if (st.str.oom) {
    err = "out of memory building ELF string table";
    goto cleanup;
  }

  /* Text relocations: RIP-relative data references and external calls. */
  for (size_t i = 0; i < fd->n_fixups; i++) {
    const FdFixup *f = &fd->fixups[i];
    if (f->kind == FIX_DATA_RIP) {
      size_t di = fd_find_dsym(fd, f->id);
      if (di == SIZE_MAX) {
        err = "missing data symbol for relocation";
        goto cleanup;
      }
      if (fdo_rela_add(&rela_text, (uint64_t)f->off,
                       (uint32_t)data_idx[di], 2u,
                       f->addend - 4) != 0) {
        err = "out of memory building ELF relocations";
        goto cleanup;
      }
    } else if (f->kind == FIX_CSYM) {
      if (f->id >= fd->n_csyms) {
        err = "invalid code symbol fixup";
        goto cleanup;
      }
      if (fd->csyms[f->id].defined) {
        continue;
      }
      if (code_idx[f->id] == SIZE_MAX) {
        (void)snprintf(unresolved_msg, sizeof(unresolved_msg),
                       "unresolved external symbol \"%s\" in object "
                       "emission (no symbol table entry was created)",
                       fd->csyms[f->id].name != NULL
                           ? fd->csyms[f->id].name
                           : "<unnamed>");
        err = unresolved_msg;
        goto cleanup;
      }
      if (fdo_rela_add(&rela_text, (uint64_t)f->off,
                       (uint32_t)code_idx[f->id], 4u,
                       f->addend - 4) != 0) {
        err = "out of memory building ELF relocations";
        goto cleanup;
      }
    }
  }
  /* Data pointer relocations (string descriptors, metadata, etc.). */
  for (size_t i = 0; i < fd->n_drelocs; i++) {
    const FdDataReloc *dr = &fd->drelocs[i];
    if (dr->target_code) {
      if (fd->bt_len == 0u || dr->at < fd->bt_off ||
          dr->at - fd->bt_off > fd->bt_len ||
          fd->bt_len - (dr->at - fd->bt_off) < 8u) {
        err = "code data relocation out of range";
        goto cleanup;
      }
      if (dr->target >= fd->n_csyms ||
          code_idx[dr->target] == SIZE_MAX) {
        err = "missing code relocation target symbol";
        goto cleanup;
      }
      uint64_t roff = (uint64_t)(fd->bss_start - fd->rodata_len) +
                      (uint64_t)(dr->at - fd->bt_off);
      if (fdo_rela_add(&rela_data, roff,
                       (uint32_t)code_idx[dr->target], 1u, 0) != 0) {
        err = "out of memory building ELF relocations";
        goto cleanup;
      }
      continue;
    }
    if (dr->at > fd->data.len || fd->data.len - dr->at < 8u) {
      err = "data relocation out of range";
      goto cleanup;
    }
    if (dr->at >= fd->bss_start) {
      err = "data relocation in .bss";
      goto cleanup;
    }
    Buf *rb = &rela_data;
    if (dr->at < fd->rodata_len) {
      if (dr->at > fd->rodata_len || fd->rodata_len - dr->at < 8u) {
        err = "data relocation crosses section boundary";
        goto cleanup;
      }
      rb = &rela_rodata;
    } else if (dr->at > fd->bss_start || fd->bss_start - dr->at < 8u) {
      err = "data relocation crosses section boundary";
      goto cleanup;
    }
    size_t ti = fd_find_dsym(fd, dr->target);
    if (ti == SIZE_MAX) {
      err = "missing data relocation target symbol";
      goto cleanup;
    }
    uint64_t roff = rb == &rela_data
                         ? (uint64_t)(dr->at - fd->rodata_len)
                         : (uint64_t)dr->at;
    if (fdo_rela_add(rb, roff, (uint32_t)data_idx[ti], 1u, 0) != 0) {
      err = "out of memory building ELF relocations";
      goto cleanup;
    }
  }
  if (rela_text.oom || rela_rodata.oom || rela_data.oom) {
    err = "out of memory building ELF relocations";
    goto cleanup;
  }

  /* Serialize symbol table. */
  for (size_t i = 0; i < st.n; i++) {
    const FdoSym *e = &st.v[i];
    buf_u32(&symtab, e->name);
    buf_u8(&symtab, e->info);
    buf_u8(&symtab, e->other);
    buf_u16(&symtab, e->shndx);
    buf_u64(&symtab, e->value);
    buf_u64(&symtab, e->size);
  }
  if (symtab.oom) {
    err = "out of memory building ELF symbol table";
    goto cleanup;
  }

  /* Section-name string table. */
  static const char *const secnames[FDO_COUNT] = {
      "",          ".text",        ".rodata",     ".data",
      ".bss",      ".rela.text",   ".rela.rodata", ".rela.data",
      ".symtab",   ".strtab",      ".shstrtab",   ".note.GNU-stack",
      ".debug_line", ".debug_info", ".debug_abbrev", ".debug_str",
      ".debug_loc", ".eh_frame", ".rela.debug_line", ".rela.debug_info",
      ".rela.debug_loc", ".rela.eh_frame"};
  uint32_t shname[FDO_COUNT];
  shname[FDO_NULL] = 0u;
  buf_u8(&shstr, 0u);
  for (int i = 1; i < FDO_COUNT; i++) {
    shname[i] = fd_strtab_add(&shstr, secnames[i]);
  }
  if (shstr.oom) {
    err = "out of memory writing ELF section names";
    goto cleanup;
  }

  /* Debug/unwind metadata uses .text-relative addresses plus .rela.* entries. */
  if (fd_build_debug_line(fd, 0, 0u, &debug_data, &debug_len,
                          &debug_rows) != 0) {
    err = "failed to build DWARF debug line section";
    goto cleanup;
  }
  if (debug_len > 0u &&
      dwarf_line_collect_relocs(debug_data, debug_len, &line_relocs) != 0) {
    err = "failed to collect DWARF debug line relocations";
    goto cleanup;
  }
  if (fd_build_dwarf(fd, 0, 0u, &dw) != 0) {
    err = "failed to build DWARF info/unwind sections";
    goto cleanup;
  }
  {
    const DwarfRelocList *dlists[4] = {
        &line_relocs, &dw.info_relocs, &dw.eh_frame_relocs, &dw.loc_relocs
    };
    Buf *dbufs[4] = { &rela_dline, &rela_dinfo, &rela_eh, &rela_dloc };
    for (int li = 0; li < 4; li++) {
      for (size_t k = 0; k < dlists[li]->n; k++) {
        const DwarfReloc *dr = &dlists[li]->v[k];
        size_t sym = 0u;
        if (dr->target == DWARF_RELOC_TEXT) {
          sym = 1u; /* FDO_TEXT section symbol */
        } else if (dr->target == DWARF_RELOC_ABBREV) {
          sym = sym_dabbrev;
        } else if (dr->target == DWARF_RELOC_STR) {
          sym = sym_dstr;
        } else if (dr->target == DWARF_RELOC_LINE) {
          sym = sym_dline;
        } else if (dr->target == DWARF_RELOC_LOC) {
          sym = sym_dloc;
        } else {
          err = "unsupported DWARF relocation target";
          goto cleanup;
        }
        if (dr->size != 4u && dr->size != 8u) {
          err = "unsupported DWARF relocation width";
          goto cleanup;
        }
        uint32_t rtype = dr->size == 4u ? 10u /* R_X86_64_32 */
                                        : 1u /* R_X86_64_64 */;
        uint64_t info = ((uint64_t)(uint32_t)sym << 32) | (uint64_t)rtype;
        buf_u64(dbufs[li], (uint64_t)dr->offset);
        buf_u64(dbufs[li], info);
        buf_u64(dbufs[li], dr->addend);
      }
      if (dbufs[li]->oom) {
        err = "out of memory emitting DWARF relocations";
        goto cleanup;
      }
    }
  }
  fd->stats.debug_line_bytes = debug_len;
  fd->stats.debug_info_bytes = dw.info_len;
  fd->stats.debug_abbrev_bytes = dw.abbrev_len;
  fd->stats.debug_str_bytes = dw.str_len;
  fd->stats.debug_loc_bytes = dw.loc_len;
  fd->stats.eh_frame_bytes = dw.eh_frame_len;
  fd->stats.debug_rows = debug_rows;
  fd->stats.code_bytes = fd->code.len;
  fd->stats.rodata_bytes = fd->rodata_len;
  fd->stats.data_bytes =
      (fd->bss_start - fd->rodata_len) + fd->bt_len;
  fd->stats.bss_bytes =
      (fd->bt_len > 0u ? fd->bt_off : fd->data.len) - fd->bss_start;

  /* Lay out file contents. */
  if (buf_zeros(&out, 64u) != 0) {
    err = "out of memory writing ELF object";
    goto cleanup;
  }
  size_t text_off = fdo_place_section(&out, fd->code.data, fd->code.len, 16u);
  size_t rodata_off = fdo_place_section(&out, fd->data.data, fd->rodata_len,
                                        8u);
  size_t data_base_len = fd->bss_start - fd->rodata_len;
  size_t data_len = data_base_len + fd->bt_len;
  Buf data_full;
  memset(&data_full, 0, sizeof(data_full));
  if (data_base_len > 0u &&
      buf_append(&data_full, fd->data.data + fd->rodata_len,
                 data_base_len) != 0) {
    buf_free(&data_full);
    err = "out of memory writing ELF object";
    goto cleanup;
  }
  if (fd->bt_len > 0u &&
      buf_append(&data_full, fd->data.data + fd->bt_off, fd->bt_len) != 0) {
    buf_free(&data_full);
    err = "out of memory writing ELF object";
    goto cleanup;
  }
  const uint8_t *data_ptr = data_len > 0u ? data_full.data : NULL;
  size_t data_off = fdo_place_section(&out, data_ptr, data_len, 8u);
  buf_free(&data_full);
  size_t bss_off = 0u;
  if (align_up_checked(out.len, 8u, &bss_off) != 0) {
    err = "ELF object layout overflow";
    goto cleanup;
  }
  if (bss_off > out.len && buf_zeros(&out, bss_off - out.len) != 0) {
    err = "out of memory writing ELF object";
    goto cleanup;
  }
  size_t rela_text_off =
      fdo_place_section(&out, rela_text.data, rela_text.len, 8u);
  size_t rela_rodata_off =
      fdo_place_section(&out, rela_rodata.data, rela_rodata.len, 8u);
  size_t rela_data_off =
      fdo_place_section(&out, rela_data.data, rela_data.len, 8u);
  size_t symtab_off =
      fdo_place_section(&out, symtab.data, symtab.len, 8u);
  size_t strtab_off =
      fdo_place_section(&out, st.str.data, st.str.len, 1u);
  size_t shstr_off =
      fdo_place_section(&out, shstr.data, shstr.len, 1u);
  size_t note_off = out.len;
  size_t debug_off =
      fdo_place_section(&out, debug_data, debug_len, 1u);
  size_t info_off =
      fdo_place_section(&out, dw.info, dw.info_len, 1u);
  size_t abbrev_off =
      fdo_place_section(&out, dw.abbrev, dw.abbrev_len, 1u);
  size_t debug_str_off =
      fdo_place_section(&out, dw.str, dw.str_len, 1u);
  size_t debug_loc_off =
      fdo_place_section(&out, dw.loc, dw.loc_len, 1u);
  size_t eh_off =
      fdo_place_section(&out, dw.eh_frame, dw.eh_frame_len, 8u);
  size_t rela_dline_off =
      fdo_place_section(&out, rela_dline.data, rela_dline.len, 8u);
  size_t rela_dinfo_off =
      fdo_place_section(&out, rela_dinfo.data, rela_dinfo.len, 8u);
  size_t rela_dloc_off =
      fdo_place_section(&out, rela_dloc.data, rela_dloc.len, 8u);
  size_t rela_eh_off =
      fdo_place_section(&out, rela_eh.data, rela_eh.len, 8u);
  size_t shoff = 0u;
  if (align_up_checked(out.len, 8u, &shoff) != 0 ||
      (shoff > out.len && buf_zeros(&out, shoff - out.len) != 0) ||
      buf_zeros(&out, (size_t)FDO_COUNT * 64u) != 0 || out.oom) {
    err = "out of memory writing ELF object";
    goto cleanup;
  }
  size_t bss_len = fd->data.len - fd->bss_start;
  size_t sh = shoff;
  fd_write_shdr(&out, sh + (size_t)FDO_TEXT * 64u, shname[FDO_TEXT], 1u,
                6u, (uint64_t)text_off, (uint64_t)fd->code.len, 0u, 0u, 16u,
                0u);
  fd_write_shdr(&out, sh + (size_t)FDO_RODATA * 64u,
                shname[FDO_RODATA], 1u, 2u, (uint64_t)rodata_off,
                (uint64_t)fd->rodata_len, 0u, 0u, 8u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_DATA * 64u, shname[FDO_DATA], 1u,
                3u, (uint64_t)data_off, (uint64_t)data_len, 0u, 0u, 8u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_BSS * 64u, shname[FDO_BSS], 8u, 3u,
                (uint64_t)bss_off, (uint64_t)bss_len, 0u, 0u, 8u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_RELA_TEXT * 64u,
                shname[FDO_RELA_TEXT], 4u, 0x40u, (uint64_t)rela_text_off,
                (uint64_t)rela_text.len, (uint32_t)FDO_SYMTAB,
                (uint32_t)FDO_TEXT, 8u, 24u);
  fd_write_shdr(&out, sh + (size_t)FDO_RELA_RODATA * 64u,
                shname[FDO_RELA_RODATA], 4u, 0x40u,
                (uint64_t)rela_rodata_off, (uint64_t)rela_rodata.len,
                (uint32_t)FDO_SYMTAB, (uint32_t)FDO_RODATA, 8u, 24u);
  fd_write_shdr(&out, sh + (size_t)FDO_RELA_DATA * 64u,
                shname[FDO_RELA_DATA], 4u, 0x40u, (uint64_t)rela_data_off,
                (uint64_t)rela_data.len, (uint32_t)FDO_SYMTAB,
                (uint32_t)FDO_DATA, 8u, 24u);
  fd_write_shdr(&out, sh + (size_t)FDO_SYMTAB * 64u, shname[FDO_SYMTAB],
                2u, 0u, (uint64_t)symtab_off, (uint64_t)symtab.len,
                (uint32_t)FDO_STRTAB, first_global, 8u, 24u);
  fd_write_shdr(&out, sh + (size_t)FDO_STRTAB * 64u, shname[FDO_STRTAB],
                3u, 0u, (uint64_t)strtab_off, (uint64_t)st.str.len, 0u, 0u, 1u,
                0u);
  fd_write_shdr(&out, sh + (size_t)FDO_SHSTRTAB * 64u,
                shname[FDO_SHSTRTAB], 3u, 0u, (uint64_t)shstr_off,
                (uint64_t)shstr.len, 0u, 0u, 1u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_NOTE * 64u, shname[FDO_NOTE], 1u,
                0u, (uint64_t)note_off, 0u, 0u, 0u, 1u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_DEBUG_LINE * 64u,
                shname[FDO_DEBUG_LINE], 1u, 0u, (uint64_t)debug_off,
                (uint64_t)debug_len, 0u, 0u, 1u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_DEBUG_INFO * 64u,
                shname[FDO_DEBUG_INFO], 1u, 0u, (uint64_t)info_off,
                (uint64_t)dw.info_len, 0u, 0u, 1u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_DEBUG_ABBREV * 64u,
                shname[FDO_DEBUG_ABBREV], 1u, 0u, (uint64_t)abbrev_off,
                (uint64_t)dw.abbrev_len, 0u, 0u, 1u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_DEBUG_STR * 64u,
                shname[FDO_DEBUG_STR], 1u, 0u, (uint64_t)debug_str_off,
                (uint64_t)dw.str_len, 0u, 0u, 1u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_DEBUG_LOC * 64u,
                shname[FDO_DEBUG_LOC], 1u, 0u, (uint64_t)debug_loc_off,
                (uint64_t)dw.loc_len, 0u, 0u, 1u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_EH_FRAME * 64u,
                shname[FDO_EH_FRAME], 1u, 0u, (uint64_t)eh_off,
                (uint64_t)dw.eh_frame_len, 0u, 0u, 8u, 0u);
  fd_write_shdr(&out, sh + (size_t)FDO_RELA_DEBUG_LINE * 64u,
                shname[FDO_RELA_DEBUG_LINE], 4u, 0x40u,
                (uint64_t)rela_dline_off, (uint64_t)rela_dline.len,
                (uint32_t)FDO_SYMTAB, (uint32_t)FDO_DEBUG_LINE, 8u, 24u);
  fd_write_shdr(&out, sh + (size_t)FDO_RELA_DEBUG_INFO * 64u,
                shname[FDO_RELA_DEBUG_INFO], 4u, 0x40u,
                (uint64_t)rela_dinfo_off, (uint64_t)rela_dinfo.len,
                (uint32_t)FDO_SYMTAB, (uint32_t)FDO_DEBUG_INFO, 8u, 24u);
  fd_write_shdr(&out, sh + (size_t)FDO_RELA_DEBUG_LOC * 64u,
                shname[FDO_RELA_DEBUG_LOC], 4u, 0x40u,
                (uint64_t)rela_dloc_off, (uint64_t)rela_dloc.len,
                (uint32_t)FDO_SYMTAB, (uint32_t)FDO_DEBUG_LOC, 8u, 24u);
  fd_write_shdr(&out, sh + (size_t)FDO_RELA_EH_FRAME * 64u,
                shname[FDO_RELA_EH_FRAME], 4u, 0x40u,
                (uint64_t)rela_eh_off, (uint64_t)rela_eh.len,
                (uint32_t)FDO_SYMTAB, (uint32_t)FDO_EH_FRAME, 8u, 24u);
  if (out.oom || fd->failed || out.len < (size_t)FDO_COUNT * 64u + 64u ||
      shoff > out.len || out.len - shoff < (size_t)FDO_COUNT * 64u) {
    err = "out of memory writing ELF object";
    goto cleanup;
  }
  static const uint8_t ehdr[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0,
                                   0,    0,   0,   0,   0, 0, 0, 0};
  memcpy(out.data, ehdr, sizeof(ehdr));
  buf_patch16(&out, 16u, 1u);  /* ET_REL */
  buf_patch16(&out, 18u, 62u); /* EM_X86_64 */
  buf_patch32(&out, 20u, 1u);
  buf_patch64(&out, 24u, 0u);
  buf_patch64(&out, 32u, 0u);
  buf_patch64(&out, 40u, (uint64_t)shoff);
  buf_patch32(&out, 48u, 0u);
  buf_patch16(&out, 52u, 64u);
  buf_patch16(&out, 54u, 0u);
  buf_patch16(&out, 56u, 0u);
  buf_patch16(&out, 58u, 64u);
  buf_patch16(&out, 60u, (uint16_t)FDO_COUNT);
  buf_patch16(&out, 62u, (uint16_t)FDO_SHSTRTAB);
  if (out.oom) {
    err = "out of memory writing ELF object";
    goto cleanup;
  }
  *out_buf = out.data;
  *out_len = out.len;
  out.data = NULL;
  out.len = 0u;
  out.cap = 0u;
  rc = 0;
cleanup:
  if (rc != 0) {
    if (!fd->failed) {
      fd_fail(fd, err != NULL ? err : "out of memory writing ELF object");
    }
  }
  buf_free(&out);
  buf_free(&shstr);
  buf_free(&symtab);
  buf_free(&rela_eh);
  buf_free(&rela_dloc);
  buf_free(&rela_dinfo);
  buf_free(&rela_dline);
  buf_free(&rela_data);
  buf_free(&rela_rodata);
  buf_free(&rela_text);
  buf_free(&st.str);
  free(st.v);
  free(data_idx);
  free(code_idx);
  free(line_relocs.v);
  if (debug_data != NULL) {
    dwarf_line_free_buffer(debug_data);
  }
  fdo_dwarf_free(&dw);
  return rc;
}

/* ---------------------------------------------------------------------- */
/* Deterministic GAS (AT&T) assembly writer                               */
/* ---------------------------------------------------------------------- */

typedef struct FdAsmReloc {
  size_t off;
  int kind; /* 0 = external code symbol, 1 = data reference */
  size_t id;
  int64_t addend;
} FdAsmReloc;

typedef struct FdAsmSymRef {
  size_t off;
  size_t id;
} FdAsmSymRef;

static int fd_asm_symref_cmp(const void *a, const void *b) {
  const FdAsmSymRef *pa = (const FdAsmSymRef *)a;
  const FdAsmSymRef *pb = (const FdAsmSymRef *)b;
  if (pa->off < pb->off) {
    return -1;
  }
  if (pa->off > pb->off) {
    return 1;
  }
  if (pa->id < pb->id) {
    return -1;
  }
  if (pa->id > pb->id) {
    return 1;
  }
  return 0;
}

static int fd_asm_reloc_cmp(const void *a, const void *b) {
  const FdAsmReloc *pa = (const FdAsmReloc *)a;
  const FdAsmReloc *pb = (const FdAsmReloc *)b;
  if (pa->off < pb->off) {
    return -1;
  }
  if (pa->off > pb->off) {
    return 1;
  }
  if (pa->kind < pb->kind) {
    return -1;
  }
  if (pa->kind > pb->kind) {
    return 1;
  }
  if (pa->id < pb->id) {
    return -1;
  }
  if (pa->id > pb->id) {
    return 1;
  }
  return 0;
}

static void asm_emit_bytes(FILE *out, const uint8_t *data, size_t n) {
  size_t i = 0;
  while (i < n) {
    fputs("\t.byte ", out);
    size_t line = n - i < 16u ? n - i : 16u;
    for (size_t k = 0; k < line; k++) {
      if (k > 0) {
        fputc(',', out);
      }
      fprintf(out, "0x%02x", (unsigned)data[i + k]);
    }
    fputc('\n', out);
    i += line;
  }
}

static int fd_asm_emit_pc32(FILE *out, const char *name, int64_t addend) {
  int64_t adj = addend - 4;
  if (adj == 0) {
    return fprintf(out, "\t.long %s - .\n", name) < 0 ? 1 : 0;
  }
  if (adj > 0) {
    return fprintf(out, "\t.long %s + %lld - .\n", name,
                   (long long)adj) < 0
               ? 1
               : 0;
  }
  return fprintf(out, "\t.long %s - %lld - .\n", name,
                 (long long)(-adj)) < 0
             ? 1
             : 0;
}

static const char *fd_dsym_name(const Fd *fd, size_t off) {
  size_t i = fd_find_dsym(fd, off);
  return i == SIZE_MAX ? NULL : fd->dsyms[i].name;
}

static int fd_asm_emit_data_section(Fd *fd, FILE *out, const char *secname,
                                    size_t start, size_t end, int is_bss,
                                    const FdAsmSymRef *ds_order,
                                    size_t n_ds, const FdAsmReloc *rel_order,
                                    size_t n_rel) {
  if (fprintf(out, "\t.section %s\n", secname) < 0) {
    return 1;
  }
  size_t di = 0u;
  size_t ri = 0u;
  size_t cur = start;
  while (cur < end) {
    while (di < n_ds && fd->dsyms[ds_order[di].id].off < cur) {
      di++;
    }
    while (ri < n_rel && rel_order[ri].off < cur) {
      ri++;
    }
    size_t next_sym = di < n_ds ? fd->dsyms[ds_order[di].id].off : end;
    size_t next_rel = ri < n_rel ? rel_order[ri].off : end;
    size_t stop = next_sym < next_rel ? next_sym : next_rel;
    if (stop > end) {
      stop = end;
    }
    if (stop > cur) {
      if (is_bss) {
        if (fprintf(out, "\t.zero %zu\n", stop - cur) < 0) {
          return 1;
        }
      } else {
        asm_emit_bytes(out, fd->data.data + cur, stop - cur);
      }
      cur = stop;
      if (cur >= end) {
        break;
      }
    }
    int emitted = 0;
    while (di < n_ds && fd->dsyms[ds_order[di].id].off == cur) {
      if (fprintf(out, "%s:\n", fd->dsyms[ds_order[di].id].name) < 0) {
        return 1;
      }
      di++;
      emitted = 1;
    }
    if (ri < n_rel && rel_order[ri].off == cur) {
      if (is_bss) {
        fd_fail(fd, "data relocation in .bss in assembly output");
        return 1;
      }
      if (end - cur < 8u) {
        fd_fail(fd, "data relocation out of range in assembly output");
        return 1;
      }
      const char *target = fd_dsym_name(fd, rel_order[ri].id);
      if (target == NULL) {
        fd_fail(fd, "missing data relocation target in assembly output");
        return 1;
      }
      if (fprintf(out, "\t.quad %s\n", target) < 0) {
        return 1;
      }
      ri++;
      cur += 8u;
      emitted = 1;
    }
    if (!emitted && stop == cur) {
      fd_fail(fd, "internal assembly layout failure");
      return 1;
    }
  }
  return 0;
}

static int fd_write_asm(Fd *fd, FILE *out) {
  if (fd_resolve_internal_code(fd) != 0) {
    return 1;
  }
  /* Collect and sort code-symbol and relocation events. */
  FdAsmSymRef *cs_order = (FdAsmSymRef *)FD_CALLOC(
      fd->n_csyms == 0u ? 1u : fd->n_csyms, sizeof(FdAsmSymRef));
  FdAsmSymRef *ds_order = (FdAsmSymRef *)FD_CALLOC(
      fd->n_dsyms == 0u ? 1u : fd->n_dsyms, sizeof(FdAsmSymRef));
  FdAsmReloc *dre_order = (FdAsmReloc *)FD_CALLOC(
      fd->n_drelocs == 0u ? 1u : fd->n_drelocs, sizeof(FdAsmReloc));
  /* Upper bound: every fixup may need a relocation (external/data only). */
  FdAsmReloc *rel_order = (FdAsmReloc *)FD_CALLOC(
      fd->n_fixups == 0u ? 1u : fd->n_fixups, sizeof(FdAsmReloc));
  if (cs_order == NULL || ds_order == NULL || dre_order == NULL ||
      rel_order == NULL) {
    fd_fail(fd, "out of memory emitting assembly");
    free(cs_order);
    free(ds_order);
    free(dre_order);
    free(rel_order);
    return 1;
  }
  size_t n_cs = 0u;
  for (size_t i = 0; i < fd->n_csyms; i++) {
    if (fd->csyms[i].defined) {
      cs_order[n_cs].off = fd->csyms[i].off;
      cs_order[n_cs].id = i;
      n_cs++;
    }
  }
  qsort(cs_order, n_cs, sizeof(FdAsmSymRef), fd_asm_symref_cmp);
  size_t n_ds = 0u;
  for (size_t i = 0; i < fd->n_dsyms; i++) {
    ds_order[n_ds].off = fd->dsyms[i].off;
    ds_order[n_ds].id = i;
    n_ds++;
  }
  qsort(ds_order, n_ds, sizeof(FdAsmSymRef), fd_asm_symref_cmp);
  size_t n_dre = 0u;
  for (size_t i = 0; i < fd->n_drelocs; i++) {
    dre_order[n_dre].off = fd->drelocs[i].at;
    dre_order[n_dre].kind = 1;
    dre_order[n_dre].id = fd->drelocs[i].target;
    dre_order[n_dre].addend = 0;
    n_dre++;
  }
  qsort(dre_order, n_dre, sizeof(FdAsmReloc), fd_asm_reloc_cmp);
  size_t n_rel = 0u;
  for (size_t i = 0; i < fd->n_fixups; i++) {
    const FdFixup *f = &fd->fixups[i];
    if (f->kind == FIX_DATA_RIP) {
      rel_order[n_rel].off = f->off;
      rel_order[n_rel].kind = 1;
      rel_order[n_rel].id = f->id;
      rel_order[n_rel].addend = f->addend;
      n_rel++;
    } else if (f->kind == FIX_CSYM && f->id < fd->n_csyms &&
               !fd->csyms[f->id].defined) {
      rel_order[n_rel].off = f->off;
      rel_order[n_rel].kind = 0;
      rel_order[n_rel].id = f->id;
      rel_order[n_rel].addend = f->addend;
      n_rel++;
    }
  }
  qsort(rel_order, n_rel, sizeof(FdAsmReloc), fd_asm_reloc_cmp);
  for (size_t i = 1; i < n_rel; i++) {
    if (rel_order[i].off == rel_order[i - 1].off) {
      fd_fail(fd, "overlapping relocations in assembly output");
      goto fail;
    }
  }

  if (fputs("\t.text\n", out) == EOF) {
    goto io_fail;
  }
  size_t ci = 0u;
  size_t ri = 0u;
  size_t cur = 0u;
  while (cur < fd->code.len || ci < n_cs || ri < n_rel) {
    size_t next = fd->code.len;
    if (ci < n_cs && cs_order[ci].off < next) {
      next = cs_order[ci].off;
    }
    if (ri < n_rel && rel_order[ri].off < next) {
      next = rel_order[ri].off;
    }
    if (next > fd->code.len) {
      fd_fail(fd, "assembly symbol/relocation out of range");
      goto fail;
    }
    if (next > cur) {
      asm_emit_bytes(out, fd->code.data + cur, next - cur);
      cur = next;
    }
    int emitted = 0;
    while (ci < n_cs && cs_order[ci].off == cur) {
      const FdCodeSym *cs = &fd->csyms[cs_order[ci].id];
      if (cs->global && fprintf(out, "\t.globl %s\n", cs->name) < 0) {
        goto io_fail;
      }
      if (cs->is_func && fprintf(out, "\t.type %s, @function\n", cs->name) < 0) {
        goto io_fail;
      }
      if (fprintf(out, "%s:\n", cs->name) < 0) {
        goto io_fail;
      }
      ci++;
      emitted = 1;
    }
    if (ri < n_rel && rel_order[ri].off == cur) {
      const FdAsmReloc *r = &rel_order[ri];
      if (r->off > fd->code.len || fd->code.len - r->off < 4u) {
        fd_fail(fd, "relocation offset out of range in assembly output");
        goto fail;
      }
      if (r->kind == 0) {
        const FdCodeSym *cs = &fd->csyms[r->id];
        if (cs->name == NULL) {
          fd_fail(fd, "missing external symbol in assembly output");
          goto fail;
        }
        if (fd_asm_emit_pc32(out, cs->name, r->addend) != 0) {
          goto io_fail;
        }
      } else {
        const char *target = fd_dsym_name(fd, r->id);
        if (target == NULL) {
          fd_fail(fd, "missing data symbol in assembly output");
          goto fail;
        }
        if (fd_asm_emit_pc32(out, target, r->addend) != 0) {
          goto io_fail;
        }
      }
      cur = r->off + 4u;
      ri++;
      emitted = 1;
    }
    if (!emitted) {
      if (next == cur && cur < fd->code.len) {
        fd_fail(fd, "internal assembly layout failure");
        goto fail;
      }
      if (cur >= fd->code.len && ci >= n_cs && ri >= n_rel) {
        break;
      }
      if (next == cur) {
        break;
      }
    }
  }
  if (ferror(out)) {
    goto io_fail;
  }

  if (fd_asm_emit_data_section(fd, out, ".rodata", 0u, fd->rodata_len, 0,
                               ds_order, n_ds, dre_order, n_dre) != 0) {
    if (fd->failed) {
      goto fail;
    }
    goto io_fail;
  }
  if (fd_asm_emit_data_section(fd, out, ".data", fd->rodata_len,
                               fd->bss_start, 0, ds_order, n_ds, dre_order,
                               n_dre) != 0) {
    if (fd->failed) {
      goto fail;
    }
    goto io_fail;
  }
  if (fd_asm_emit_data_section(fd, out, ".bss", fd->bss_start,
                               fd->data.len, 1, ds_order, n_ds, dre_order,
                               n_dre) != 0) {
    if (fd->failed) {
      goto fail;
    }
    goto io_fail;
  }
  if (fputs("\t.section .note.GNU-stack,\"\",@progbits\n", out) == EOF ||
      ferror(out)) {
    goto io_fail;
  }
  free(cs_order);
  free(ds_order);
  free(dre_order);
  free(rel_order);
  return 0;

io_fail:
  if (!fd->failed) {
    fd_fail(fd, "failed to write assembly");
  }
  free(cs_order);
  free(ds_order);
  free(dre_order);
  free(rel_order);
  return 1;
fail:
  free(cs_order);
  free(ds_order);
  free(dre_order);
  free(rel_order);
  return 1;
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

static int fd_emit_result_ex(const LangIrModule *mod, int compact,
                             FastDevResult *out, LangIrIssueList *issues) {
  if (out == NULL) {
    return 1;
  }
  memset(out, 0, sizeof(*out));
  if (mod == NULL) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "fast dev x64 backend: null module");
    }
    return 1;
  }
  Fd fd;
  if (fd_build(mod, issues, &fd) != 0) {
    fd_free(&fd);
    return 1;
  }
  fd.compact = compact ? 1 : 0;
  int rc = fd_write_elf(&fd, out);
  fd_free(&fd);
  if (rc != 0) {
    memset(out, 0, sizeof(*out));
    return 1;
  }
  return 0;
}

int fast_dev_emit_result(const LangIrModule *mod, FastDevResult *out,
                         LangIrIssueList *issues) {
  return fd_emit_result_ex(mod, 0, out, issues);
}

int fast_dev_emit_compact_result(const LangIrModule *mod, FastDevResult *out,
                                 LangIrIssueList *issues) {
  return fd_emit_result_ex(mod, 1, out, issues);
}

int fast_dev_emit_compact_executable(const LangIrModule *mod, uint8_t **out_buf,
                                     size_t *out_len,
                                     LangIrIssueList *issues) {
  if (out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  FastDevResult res;
  if (fd_emit_result_ex(mod, 1, &res, issues) != 0) {
    return 1;
  }
  *out_buf = res.image;
  *out_len = res.len;
  return 0;
}

int fast_dev_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                             size_t *out_len, LangIrIssueList *issues) {
  if (out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0;
  FastDevResult res;
  if (fast_dev_emit_result(mod, &res, issues) != 0) {
    return 1;
  }
  *out_buf = res.image;
  *out_len = res.len;
  return 0;
}

int fast_dev_emit_object_ex(const LangIrModule *mod, int include_startup,
                            uint8_t **out_buf, size_t *out_len,
                            LangIrIssueList *issues) {
  if (out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0u;
  if (mod == NULL) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "fast dev x64 backend: null module");
    }
    return 1;
  }
  Fd fd;
  if (fd_build_ex(mod, issues, &fd, include_startup ? 1 : 0, 0, 1) != 0) {
    fd_free(&fd);
    return 1;
  }
  int rc = fd_write_object(&fd, out_buf, out_len);
  fd_free(&fd);
  if (rc != 0) {
    *out_buf = NULL;
    *out_len = 0u;
    return 1;
  }
  return 0;
}

int fast_dev_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                         size_t *out_len, LangIrIssueList *issues) {
  return fast_dev_emit_object_ex(mod, 0, out_buf, out_len, issues);
}

int fast_dev_emit_object_runtime(const LangIrModule *mod,
                                 int include_startup, int shared_runtime,
                                 uint8_t **out_buf, size_t *out_len,
                                 LangIrIssueList *issues) {
  if (out_buf == NULL || out_len == NULL) {
    return 1;
  }
  *out_buf = NULL;
  *out_len = 0u;
  if (mod == NULL) {
    if (issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "fast dev x64 backend: null module");
    }
    return 1;
  }
  Fd fd;
  if (fd_build_ex(mod, issues, &fd, include_startup ? 1 : 0,
                  shared_runtime ? 1 : 0, 1) != 0) {
    fd_free(&fd);
    return 1;
  }
  int rc = fd_write_object(&fd, out_buf, out_len);
  fd_free(&fd);
  if (rc != 0) {
    *out_buf = NULL;
    *out_len = 0u;
    return 1;
  }
  return 0;
}

int fast_dev_emit_asm(const LangIrModule *mod, FILE *out,
                      LangIrIssueList *issues) {
  if (mod == NULL || out == NULL) {
    if (mod == NULL && issues != NULL) {
      (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                              "fast dev x64 backend: null module");
    }
    return 1;
  }
  Fd fd;
  if (fd_build_ex(mod, issues, &fd, 1, 0, 0) != 0) {
    fd_free(&fd);
    return 1;
  }
  int rc = fd_write_asm(&fd, out);
  fd_free(&fd);
  return rc;
}

void fast_dev_free(uint8_t *buf) { free(buf); }

size_t fast_dev_template_count(void) { return FAST_DEV_TPL_COUNT; }

const char *fast_dev_template_name(size_t index) {
  if (index >= FAST_DEV_TPL_COUNT) {
    return NULL;
  }
  return k_templates[index].name;
}

int fast_dev_template_info(size_t index, const char **name,
                           const uint8_t **bytes, size_t *len) {
  if (index >= FAST_DEV_TPL_COUNT) {
    return 1;
  }
  if (name != NULL) {
    *name = k_templates[index].name;
  }
  if (bytes != NULL) {
    *bytes = k_templates[index].bytes;
  }
  if (len != NULL) {
    *len = k_templates[index].len;
  }
  return 0;
}
