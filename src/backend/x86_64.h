/*
 * x86_64.h — deterministic x86-64 machine-code encoder, textual GAS
 * assembly renderer and ELF64 relocatable object writer.
 *
 * This module is self-contained (no libc runtime dependency beyond the C
 * standard library used to build the compiler itself) and is intended as
 * the low-level emission layer for the direct x86-64 backend.
 *
 * Design overview
 * ---------------
 * An X64Module owns three output areas:
 *   - code  (`.text`): emitted with the x64_* instruction functions;
 *   - read-only data (`.rodata`) and writable data (`.data`): appended
 *     with x64_add_data(), optionally with symbol relocations;
 *   - zero-initialised `.bss`: reserved with x64_add_bss() (NOBITS, no
 *     file bytes are emitted).
 *
 * Instructions reference GPRs (X64Reg), XMM registers (X64Xmm) and memory
 * operands (X64Mem).  Branch targets are local labels created with
 * x64_label_new() and bound with x64_label_bind(); forward references are
 * supported.  RIP-relative references to named symbols in `.rodata`,
 * `.data`, `.bss` or external objects become ELF relocations (PC32 for
 * data/lea operands, PLT32 for direct calls/jumps); references to symbols
 * are matched by name at object-write time, so definitions may appear
 * after their first use.
 *
 * Determinism: every output is a pure function of the module contents.
 * No timestamps, host paths, pointer values or random data are emitted.
 *
 * Output:
 *   x64_emit_asm()    - deterministic AT&T-syntax GAS assembly text.
 *   x64_emit_object() - ELF64 ET_REL object with .text, .rodata, .data,
 *                       .bss, .symtab, .strtab, .shstrtab and, when
 *                       needed, .rela.text and .rela.data.  Section flags
 *                       preserve W^X: `.text` is ALLOC|EXECINSTR (never
 *                       WRITE), `.rodata` is ALLOC (never WRITE/EXEC),
 *                       `.data`/`.bss` are ALLOC|WRITE (never EXEC).  A
 *                       non-executable `.note.GNU-stack` marker is
 *                       included.  Line tables are optional and not
 *                       emitted.
 *
 * Error handling: all functions that can fail return X64_OK (0) or a
 * negative X64Error.  Emit functions leave the module suitable for
 * further emission on validation errors; out-of-memory may leave it
 * partially updated.  Buffers returned via out parameters are allocated
 * with malloc() and released with x64_free().
 */
#ifndef LANG_BACKEND_X86_64_H
#define LANG_BACKEND_X86_64_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    X64_OK = 0,
    X64_ERR_INVALID = -1,      /* invalid argument or operand combination */
    X64_ERR_NOMEM = -2,        /* allocation failure */
    X64_ERR_RANGE = -3,        /* immediate or symbol range error */
    X64_ERR_DUPLICATE = -4,    /* symbol defined twice */
    X64_ERR_UNBOUND_LABEL = -5,/* branch/fixup references unbound label */
    X64_ERR_OVERFLOW = -6      /* output/offset exceeds implementation limits */
} X64Error;

/* General-purpose registers; numeric values match the x86-64 encoding. */
typedef enum {
    X64_RAX = 0, X64_RCX = 1, X64_RDX = 2, X64_RBX = 3,
    X64_RSP = 4, X64_RBP = 5, X64_RSI = 6, X64_RDI = 7,
    X64_R8 = 8,  X64_R9 = 9,  X64_R10 = 10, X64_R11 = 11,
    X64_R12 = 12, X64_R13 = 13, X64_R14 = 14, X64_R15 = 15,
    X64_REG_NONE = 16, /* no base/index register */
    X64_REG_RIP = 17   /* RIP-relative memory operand */
} X64Reg;

/* SSE2 registers; numeric values match the x86-64 encoding. */
typedef enum {
    X64_XMM0 = 0,  X64_XMM1 = 1,  X64_XMM2 = 2,  X64_XMM3 = 3,
    X64_XMM4 = 4,  X64_XMM5 = 5,  X64_XMM6 = 6,  X64_XMM7 = 7,
    X64_XMM8 = 8,  X64_XMM9 = 9,  X64_XMM10 = 10, X64_XMM11 = 11,
    X64_XMM12 = 12, X64_XMM13 = 13, X64_XMM14 = 14, X64_XMM15 = 15
} X64Xmm;

/* Condition codes (numeric values match the x86 0F 8x/9x encoding). */
typedef enum {
    X64_CC_O = 0,  X64_CC_NO = 1, X64_CC_B = 2,  X64_CC_AE = 3,
    X64_CC_E = 4,  X64_CC_NE = 5, X64_CC_BE = 6, X64_CC_A = 7,
    X64_CC_S = 8,  X64_CC_NS = 9, X64_CC_P = 10, X64_CC_NP = 11,
    X64_CC_L = 12, X64_CC_GE = 13, X64_CC_LE = 14, X64_CC_G = 15
} X64CC;

/* Common aliases. */
#define X64_CC_Z X64_CC_E
#define X64_CC_NZ X64_CC_NE
#define X64_CC_C X64_CC_B
#define X64_CC_NC X64_CC_AE
#define X64_CC_NAE X64_CC_B
#define X64_CC_NB X64_CC_AE
#define X64_CC_NA X64_CC_BE
#define X64_CC_NBE X64_CC_A

/* Sections managed by a module. */
typedef enum {
    X64_SEC_TEXT = 0,   /* executable code (alloc, exec, not write) */
    X64_SEC_RODATA = 1, /* read-only data (alloc, not write/exec) */
    X64_SEC_DATA = 2,   /* initialised writable data (alloc, write) */
    X64_SEC_BSS = 3     /* zero-initialised writable data (NOBITS) */
} X64Section;

/* ELF symbol type and binding. */
typedef enum {
    X64_SYM_NOTYPE = 0,
    X64_SYM_OBJECT = 1,
    X64_SYM_FUNC = 2
} X64SymKind;

typedef enum {
    X64_BIND_LOCAL = 0,
    X64_BIND_GLOBAL = 1,
    X64_BIND_WEAK = 2
} X64SymBinding;

/*
 * Memory operand: [base + index*scale + disp] or RIP-relative
 * [symbol + disp] / [label + disp].
 *
 * Use the constructors below.  For a RIP-relative symbol reference set
 * base = X64_REG_RIP, symbol to a non-NULL name and disp to the addend;
 * label must be -1.  For a RIP-relative local text label set
 * base = X64_REG_RIP, symbol = NULL and label to a label id created by
 * x64_label_new().  The symbol/label reference is encoded as a 32-bit
 * RIP displacement; the assembler adds the -4 relocation addend
 * automatically.
 */
typedef struct {
    X64Reg base;        /* 0..15, X64_REG_NONE (absolute) or X64_REG_RIP */
    X64Reg index;       /* 0..15 or X64_REG_NONE; RSP is not encodable */
    uint8_t scale;      /* 1, 2, 4 or 8 (0 is treated as 1); index only */
    int32_t disp;       /* displacement, or addend for RIP-relative form */
    const char *symbol; /* RIP-relative symbol name, or NULL */
    int label;          /* RIP-relative text label id, or -1 */
} X64Mem;

/* Constructors for common memory operand forms. */
X64Mem x64_mem(X64Reg base, int32_t disp);
X64Mem x64_mem_sib(X64Reg base, X64Reg index, uint8_t scale, int32_t disp);
X64Mem x64_mem_abs(int32_t addr);
X64Mem x64_mem_rip_sym(const char *symbol, int32_t addend);
X64Mem x64_mem_rip_label(int label, int32_t addend);

/* Local label id value used by X64Mem.label when unused. */
#define X64_LABEL_NONE (-1)

/* Opaque module containing code, data, symbols, labels and fixups. */
typedef struct X64Module X64Module;

/* Create an empty module (NULL on allocation failure). */
X64Module *x64_module_new(void);

/* Release a module and all internal storage.  Accepts NULL. */
void x64_module_free(X64Module *m);

/* Release a buffer returned by x64_emit_asm/x64_emit_object/etc. */
void x64_free(void *buf);

/* ------------------------------------------------------------------ */
/* Sections, data and symbols                                         */
/* ------------------------------------------------------------------ */

/*
 * Append bytes to `.rodata` or `.data`, first aligning the section offset
 * to `align` (0 or 1 means no alignment; otherwise a power of two) by
 * inserting zero padding.  Returns the byte offset of the new data, or a
 * negative X64Error.  `data` may be NULL only when len == 0.
 */
int64_t x64_add_data(X64Module *m, X64Section sec, const void *data,
                     size_t len, size_t align);

/*
 * Append an 8-byte (width == 8, R_X86_64_64) or 4-byte (width == 4,
 * R_X86_64_32) symbol reference to `.data`, aligned to `width`, and
 * record a `.rela.data` relocation with the given addend.  The emitted
 * data bytes are zero and are filled in by the linker.  Returns the
 * offset of the reference, or a negative X64Error.
 */
int64_t x64_add_data_reloc(X64Module *m, const char *symbol,
                           int64_t addend, size_t width);

/*
 * Reserve/advance `.bss` space, aligning the offset to `align` first.
 * No bytes are stored in the module or emitted in the object file.
 * Returns the offset of the reservation, or a negative X64Error.
 */
int64_t x64_add_bss(X64Module *m, size_t len, size_t align);

/*
 * Define a symbol in a section at `offset` with size `size`.  Symbol
 * names are matched against relocations by name; defining a symbol that
 * was previously only referenced as an undefined relocation target
 * resolves that reference.  Redefining an already-defined symbol fails
 * with X64_ERR_DUPLICATE.
 */
int x64_define_symbol(X64Module *m, const char *name, X64Section sec,
                      uint64_t offset, uint64_t size, X64SymKind kind,
                      X64SymBinding binding);

/* Convenience wrapper for a function symbol in `.text`. */
int x64_define_func(X64Module *m, const char *name, uint64_t offset,
                    uint64_t size, X64SymBinding binding);

/* Declare an undefined external symbol (idempotent for existing names). */
int x64_declare_extern(X64Module *m, const char *name, X64SymKind kind);

/* Current `.text` byte offset (where the next instruction will land). */
size_t x64_text_offset(const X64Module *m);

/*
 * Read-only access to an emitted section's bytes.  Call
 * x64_finalize() first so branch/label displacements are patched.  For
 * X64_SEC_BSS the returned pointer is NULL and *out_len is the `.bss`
 * size if out_len is non-NULL.  For a NULL module returns NULL.
 */
const uint8_t *x64_section_data(const X64Module *m, X64Section sec,
                                size_t *out_len);

/* Total `.bss` size in bytes. */
size_t x64_bss_size(const X64Module *m);

/* ------------------------------------------------------------------ */
/* Labels and fixups                                                  */
/* ------------------------------------------------------------------ */

/*
 * Create a local branch label.  If `name` is non-NULL it is copied and
 * used verbatim in textual assembly (e.g. ".Lloop" or "done"); if NULL
 * a deterministic name ".L<id>" is generated.  Returns label id >= 0 on
 * success or a negative X64Error.
 */
int x64_label_new(X64Module *m, const char *name);

/* Bind a label to the current `.text` offset.  A label may be bound once. */
int x64_label_bind(X64Module *m, int label);

/*
 * Resolve all label fixups in `.text` (idempotent; branch displacements
 * are recomputed from current label offsets).  Called automatically by
 * x64_emit_asm() and x64_emit_object().
 */
int x64_finalize(X64Module *m);

/* ------------------------------------------------------------------ */
/* General-purpose instructions                                       */
/* ------------------------------------------------------------------ */
/*
 * Register widths `bits` are 8, 16, 32 or 64.  Register operands use
 * the low 8/16/32 bits of the corresponding X64Reg; 8-bit register
 * encodings correctly emit REX where needed for SPL/BPL/SIL/DIL and
 * R8B..R15B.  Immediates are accepted in signed or unsigned form for
 * their width and range-checked (X64_ERR_RANGE).
 *
 * Binary ALU conventions: `dst`/`lhs` naming follows the operation's
 * destination semantics ("dst op= src"), and the textual AT&T syntax is
 * emitted with the source first.  For cmp_rr(lhs, rhs) the flags reflect
 * `lhs - rhs`.  test_rr(a, b) tests `a & b`.
 */

/* mov */
int x64_mov_rr(X64Module *m, int bits, X64Reg dst, X64Reg src);
int x64_mov_ri(X64Module *m, int bits, X64Reg dst, int64_t imm);
int x64_mov_rm(X64Module *m, int bits, X64Reg dst, X64Mem src);
int x64_mov_mr(X64Module *m, int bits, X64Mem dst, X64Reg src);
int x64_mov_mi(X64Module *m, int bits, X64Mem dst, int64_t imm);

/* lea (bits 32 or 64; source must be memory) */
int x64_lea(X64Module *m, int bits, X64Reg dst, X64Mem src);

/* add */
int x64_add_rr(X64Module *m, int bits, X64Reg dst, X64Reg src);
int x64_add_ri(X64Module *m, int bits, X64Reg dst, int64_t imm);
int x64_add_rm(X64Module *m, int bits, X64Reg dst, X64Mem src);
int x64_add_mr(X64Module *m, int bits, X64Mem dst, X64Reg src);

/* sub */
int x64_sub_rr(X64Module *m, int bits, X64Reg dst, X64Reg src);
int x64_sub_ri(X64Module *m, int bits, X64Reg dst, int64_t imm);
int x64_sub_rm(X64Module *m, int bits, X64Reg dst, X64Mem src);
int x64_sub_mr(X64Module *m, int bits, X64Mem dst, X64Reg src);

/* xor */
int x64_xor_rr(X64Module *m, int bits, X64Reg dst, X64Reg src);
int x64_xor_ri(X64Module *m, int bits, X64Reg dst, int64_t imm);
int x64_xor_rm(X64Module *m, int bits, X64Reg dst, X64Mem src);
int x64_xor_mr(X64Module *m, int bits, X64Mem dst, X64Reg src);

/* and */
int x64_and_rr(X64Module *m, int bits, X64Reg dst, X64Reg src);
int x64_and_ri(X64Module *m, int bits, X64Reg dst, int64_t imm);
int x64_and_rm(X64Module *m, int bits, X64Reg dst, X64Mem src);
int x64_and_mr(X64Module *m, int bits, X64Mem dst, X64Reg src);

/* or */
int x64_or_rr(X64Module *m, int bits, X64Reg dst, X64Reg src);
int x64_or_ri(X64Module *m, int bits, X64Reg dst, int64_t imm);
int x64_or_rm(X64Module *m, int bits, X64Reg dst, X64Mem src);
int x64_or_mr(X64Module *m, int bits, X64Mem dst, X64Reg src);

/* cmp (flags = lhs - rhs/imm/mem) */
int x64_cmp_rr(X64Module *m, int bits, X64Reg lhs, X64Reg rhs);
int x64_cmp_ri(X64Module *m, int bits, X64Reg lhs, int64_t imm);
int x64_cmp_rm(X64Module *m, int bits, X64Reg lhs, X64Mem rhs);
int x64_cmp_mr(X64Module *m, int bits, X64Mem lhs, X64Reg rhs);

/* test (flags = operand & operand) */
int x64_test_rr(X64Module *m, int bits, X64Reg lhs, X64Reg rhs);
int x64_test_ri(X64Module *m, int bits, X64Reg lhs, int64_t imm);
int x64_test_rm(X64Module *m, int bits, X64Reg lhs, X64Mem rhs);
int x64_test_mr(X64Module *m, int bits, X64Mem lhs, X64Reg rhs);
int x64_test_mi(X64Module *m, int bits, X64Mem lhs, int64_t imm);

/* imul (two/three operand and one-operand forms; bits 16/32/64 for
 * two/three-operand, 8/16/32/64 for one-operand) */
int x64_imul_rr(X64Module *m, int bits, X64Reg dst, X64Reg src);
int x64_imul_rm(X64Module *m, int bits, X64Reg dst, X64Mem src);
int x64_imul_rri(X64Module *m, int bits, X64Reg dst, X64Reg src,
                 int32_t imm);
int x64_imul_rmi(X64Module *m, int bits, X64Reg dst, X64Mem src,
                 int32_t imm);
int x64_imul_r(X64Module *m, int bits, X64Reg src);
int x64_imul_m(X64Module *m, int bits, X64Mem src);

/* idiv (one-operand, RDX:RAX / operand; bits 8/16/32/64) */
int x64_idiv_r(X64Module *m, int bits, X64Reg src);
int x64_idiv_m(X64Module *m, int bits, X64Mem src);

/* setcc (8-bit destination) */
int x64_setcc_r(X64Module *m, X64CC cc, X64Reg dst);
int x64_setcc_m(X64Module *m, X64CC cc, X64Mem dst);

/* Sign-extend RAX into RDX:RAX (REX.W 99) / EAX into EDX:EAX (99). */
int x64_cqo(X64Module *m);
int x64_cdq(X64Module *m);

/* neg / not */
int x64_neg_r(X64Module *m, int bits, X64Reg dst);
int x64_neg_m(X64Module *m, int bits, X64Mem dst);
int x64_not_r(X64Module *m, int bits, X64Reg dst);
int x64_not_m(X64Module *m, int bits, X64Mem dst);

/* shl / shr: by immediate, or by CL */
int x64_shl_ri(X64Module *m, int bits, X64Reg dst, unsigned imm);
int x64_shl_mi(X64Module *m, int bits, X64Mem dst, unsigned imm);
int x64_shl_r_cl(X64Module *m, int bits, X64Reg dst);
int x64_shl_m_cl(X64Module *m, int bits, X64Mem dst);
int x64_shr_ri(X64Module *m, int bits, X64Reg dst, unsigned imm);
int x64_shr_mi(X64Module *m, int bits, X64Mem dst, unsigned imm);
int x64_shr_r_cl(X64Module *m, int bits, X64Reg dst);
int x64_shr_m_cl(X64Module *m, int bits, X64Mem dst);

/* push / pop (64-bit stack width) */
int x64_push_r(X64Module *m, X64Reg reg);
int x64_pop_r(X64Module *m, X64Reg reg);
int x64_push_m(X64Module *m, X64Mem mem);
int x64_pop_m(X64Module *m, X64Mem mem);

/* ------------------------------------------------------------------ */
/* Control flow                                                       */
/* ------------------------------------------------------------------ */
/* jcc/jmp/call to a local label emit a rel32 resolved by x64_finalize. */
int x64_jcc(X64Module *m, X64CC cc, int label);
int x64_jmp(X64Module *m, int label);
int x64_call(X64Module *m, int label);

/* Direct call/jmp to a named symbol (R_X86_64_PLT32 relocation). */
int x64_jmp_sym(X64Module *m, const char *symbol);
int x64_call_sym(X64Module *m, const char *symbol);

/* Indirect call/jmp through a register or memory operand. */
int x64_jmp_r(X64Module *m, X64Reg reg);
int x64_jmp_m(X64Module *m, X64Mem mem);
int x64_call_r(X64Module *m, X64Reg reg);
int x64_call_m(X64Module *m, X64Mem mem);

int x64_ret(X64Module *m);
int x64_nop(X64Module *m);
int x64_syscall(X64Module *m);

/* ------------------------------------------------------------------ */
/* SSE2 scalar floating point                                         */
/* ------------------------------------------------------------------ */
/* cvtsi2sd: integer source (32/64 bits) -> double in XMM. */
int x64_cvtsi2sd_r(X64Module *m, X64Xmm dst, X64Reg src, int src_bits);
int x64_cvtsi2sd_m(X64Module *m, X64Xmm dst, X64Mem src, int src_bits);

/* cvttsd2si: double -> integer destination (32/64 bits, truncated). */
int x64_cvttsd2si_r(X64Module *m, int dst_bits, X64Reg dst, X64Xmm src);
int x64_cvttsd2si_m(X64Module *m, int dst_bits, X64Reg dst, X64Mem src);

/* Scalar double arithmetic (dst = dst op src). */
int x64_addsd_rr(X64Module *m, X64Xmm dst, X64Xmm src);
int x64_addsd_rm(X64Module *m, X64Xmm dst, X64Mem src);
int x64_subsd_rr(X64Module *m, X64Xmm dst, X64Xmm src);
int x64_subsd_rm(X64Module *m, X64Xmm dst, X64Mem src);
int x64_mulsd_rr(X64Module *m, X64Xmm dst, X64Xmm src);
int x64_mulsd_rm(X64Module *m, X64Xmm dst, X64Mem src);
int x64_divsd_rr(X64Module *m, X64Xmm dst, X64Xmm src);
int x64_divsd_rm(X64Module *m, X64Xmm dst, X64Mem src);

/* ucomisd: compare lhs (reg field) with rhs; sets ZF/PF/CF. */
int x64_ucomisd_rr(X64Module *m, X64Xmm lhs, X64Xmm rhs);
int x64_ucomisd_rm(X64Module *m, X64Xmm lhs, X64Mem rhs);

/* movsd load/store/move (useful for double constants and spills). */
int x64_movsd_rr(X64Module *m, X64Xmm dst, X64Xmm src);
int x64_movsd_rm(X64Module *m, X64Xmm dst, X64Mem src);
int x64_movsd_mr(X64Module *m, X64Mem dst, X64Xmm src);

/* ------------------------------------------------------------------ */
/* Output                                                             */
/* ------------------------------------------------------------------ */

/*
 * Render the module as deterministic AT&T-syntax assembly accepted by
 * GNU as.  On success *out_buf is a NUL-terminated malloc'd string and
 * *out_len is its length excluding the terminating NUL.  Free with
 * x64_free().
 */
int x64_emit_asm(X64Module *m, char **out_buf, size_t *out_len);

/*
 * Render the module as a deterministic ELF64 little-endian relocatable
 * object (ET_REL, EM_X86_64) suitable for system ld/cc.  On success
 * *out_buf is a malloc'd byte buffer and *out_len its size.  Free with
 * x64_free().
 */
int x64_emit_object(X64Module *m, uint8_t **out_buf, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_X86_64_H */
