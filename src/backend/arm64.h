/*
 * arm64.h — deterministic AArch64 machine-code encoder, GAS-style assembly
 * emitter and ELF64 EM_AARCH64 writer.
 *
 * This module is the ARM64 foundation for the direct backend.  It is
 * self-contained: it has no dependency on the frontend, IR or VM, and no
 * dependency on an external assembler/linker.
 *
 * Three layers are provided:
 *
 *   1. Code buffer encoder (A64Code)
 *      Emit 64-bit AArch64 instructions into a growable little-endian code
 *      buffer.  Every instruction is also recorded for deterministic GAS
 *      assembly rendering.  Labels and fixups live in the same buffer.
 *
 *   2. Assembly renderer
 *      a64_render_asm() returns a malloc'd, deterministic GAS-syntax text
 *      listing (".text" header, .L<id> labels, tab-indented instructions).
 *      The output is accepted by GNU as / clang's AArch64 integrated
 *      assembler and is a pure function of the emitted code buffer.
 *
 *   3. ELF64 writer
 *      a64_emit_object() serialises a relocatable ET_REL object with
 *      .text/.data/.bss/.symtab/.strtab/.shstrtab/.rela.text.
 *      a64_emit_executable() serialises a tiny freestanding ET_EXEC image
 *      (one R+X PT_LOAD, plus an optional page-aligned R+W PT_LOAD for
 *      writable data/bss) with all fixups resolved.  When metadata is
 *      supplied, an `.eh_frame_hdr` binary-search table matching
 *      `.eh_frame` is emitted automatically.
 *
 * Supported instruction surface (all 64-bit X registers unless noted):
 *   movz/movk/movn/mov (register and pseudo-immediate),
 *   add/sub (reg, shifted-reg, imm, low-12 symbol fixup),
 *   and/orr/eor (reg and logical-imm), neg, not/mvn,
 *   lsl/lsr/asr (imm and register), mul, sdiv, udiv,
 *   cmp (reg/imm), cset,
 *   b/bl/b.cond/cbz/cbnz/br/blr/ret/svc/nop,
 *   adrp (+ add/ldr/str low-12 fixups),
 *   ldr/str (unsigned offset and low-12 symbol fixup),
 *   ldur/stur (unscaled signed imm9),
 *   ldp/stp (signed offset, pre-index and post-index),
 *   movz/movk absolute-address sequences for labels/symbols,
 *   scalar FP/SIMD (AArch64 FP/SIMD register file, 128-bit V registers
 *   accessed as 64-bit D and 32-bit S): ldr/str/ldur/stur dT,
 *   fmov d<->x, fadd/fsub/fmul/fdiv d, fneg d, fcmp d,d and d,#0.0,
 *   fcsel d, scvtf/ucvtf d,x, fcvtzs/fcvtzu x,d, fcvt d,s and fcvt s,d.
 *
 * Registers: A64_X0..A64_X30, A64_XZR (zero register) and A64_SP.  SP is
 * only accepted where the encoding permits it (add/sub immediate, base
 * registers of loads/stores); other uses return A64_ERR_INVALID.  Scalar
 * floating-point operands use A64_D0..A64_D31 (64-bit) and A64_S0..A64_S31
 * (32-bit), which name the same 32 architectural FP registers at different
 * widths.
 *
 * Errors are negative A64Error values.  Output buffers returned through
 * out_buf are malloc'd, owned by the caller, and released with
 * a64_buf_free().
 *
 * Determinism: no timestamps, random values, pointer values or host paths
 * are emitted.  Relocations are sorted by instruction offset; symbol table
 * order is local section symbols, local user symbols, then global/weak user
 * symbols in caller-supplied order.  Identical input produces byte-identical
 * objects, executables and assembly text.
 */
#ifndef LANG_BACKEND_ARM64_H
#define LANG_BACKEND_ARM64_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Errors and opaque code buffer                                      */
/* ------------------------------------------------------------------ */

typedef enum {
    A64_OK = 0,
    A64_ERR_INVALID = -1,       /* bad register/operand/argument */
    A64_ERR_NOMEM = -2,         /* allocation failure */
    A64_ERR_RANGE = -3,         /* immediate/offset/branch out of range */
    A64_ERR_BAD_LABEL = -4,     /* unknown or already-bound label */
    A64_ERR_UNBOUND_LABEL = -5, /* label referenced before binding */
    A64_ERR_BAD_FIXUP = -6,     /* malformed fixup kind/offset */
    A64_ERR_BAD_SYMBOL = -7,    /* unknown/undefined/duplicate symbol */
    A64_ERR_TOO_LARGE = -8      /* size overflow / output limit */
} A64Error;

typedef uint32_t A64Label;
#define A64_NO_LABEL UINT32_MAX

typedef struct A64Code A64Code;

/* Create an empty code buffer.  Returns NULL on allocation failure. */
A64Code *a64_code_new(void);

/* Release a code buffer and all owned label/fixup/assembly storage. */
void a64_code_free(A64Code *code);

/* Encoded machine-code bytes and length (never NULL when length is 0). */
const uint8_t *a64_code_data(const A64Code *code);
size_t a64_code_size(const A64Code *code);

/* ------------------------------------------------------------------ */
/* Registers, conditions, shifts                                      */
/* ------------------------------------------------------------------ */

typedef enum {
    A64_X0 = 0,
    A64_X1 = 1,
    A64_X2 = 2,
    A64_X3 = 3,
    A64_X4 = 4,
    A64_X5 = 5,
    A64_X6 = 6,
    A64_X7 = 7,
    A64_X8 = 8,
    A64_X9 = 9,
    A64_X10 = 10,
    A64_X11 = 11,
    A64_X12 = 12,
    A64_X13 = 13,
    A64_X14 = 14,
    A64_X15 = 15,
    A64_X16 = 16,
    A64_X17 = 17,
    A64_X18 = 18,
    A64_X19 = 19,
    A64_X20 = 20,
    A64_X21 = 21,
    A64_X22 = 22,
    A64_X23 = 23,
    A64_X24 = 24,
    A64_X25 = 25,
    A64_X26 = 26,
    A64_X27 = 27,
    A64_X28 = 28,
    A64_X29 = 29,
    A64_X30 = 30,
    A64_XZR = 31, /* architectural zero register (encoding 31) */
    A64_SP = 32   /* stack pointer where SP is allowed (also encoding 31) */
} A64Reg;

typedef enum {
    A64_COND_EQ = 0,
    A64_COND_NE = 1,
    A64_COND_CS = 2, /* carry set / unsigned >= (hs) */
    A64_COND_CC = 3, /* carry clear / unsigned < (lo) */
    A64_COND_MI = 4,
    A64_COND_PL = 5,
    A64_COND_VS = 6,
    A64_COND_VC = 7,
    A64_COND_HI = 8,
    A64_COND_LS = 9,
    A64_COND_GE = 10,
    A64_COND_LT = 11,
    A64_COND_GT = 12,
    A64_COND_LE = 13,
    A64_COND_AL = 14,
    A64_COND_NV = 15
} A64Cond;

typedef enum {
    A64_SHIFT_LSL = 0,
    A64_SHIFT_LSR = 1,
    A64_SHIFT_ASR = 2,
    A64_SHIFT_ROR = 3
} A64Shift;

/* Scalar floating-point registers.  A64_D* names the 64-bit view and A64_S*
 * the 32-bit view of architectural FP/SIMD register file entry 0..31; the
 * instruction chooses the width (for example fcvt d0, s0 uses both). */
typedef enum {
    A64_D0 = 0,
    A64_D1 = 1,
    A64_D2 = 2,
    A64_D3 = 3,
    A64_D4 = 4,
    A64_D5 = 5,
    A64_D6 = 6,
    A64_D7 = 7,
    A64_D8 = 8,
    A64_D9 = 9,
    A64_D10 = 10,
    A64_D11 = 11,
    A64_D12 = 12,
    A64_D13 = 13,
    A64_D14 = 14,
    A64_D15 = 15,
    A64_D16 = 16,
    A64_D17 = 17,
    A64_D18 = 18,
    A64_D19 = 19,
    A64_D20 = 20,
    A64_D21 = 21,
    A64_D22 = 22,
    A64_D23 = 23,
    A64_D24 = 24,
    A64_D25 = 25,
    A64_D26 = 26,
    A64_D27 = 27,
    A64_D28 = 28,
    A64_D29 = 29,
    A64_D30 = 30,
    A64_D31 = 31
} A64DReg;

typedef enum {
    A64_S0 = 0,
    A64_S1 = 1,
    A64_S2 = 2,
    A64_S3 = 3,
    A64_S4 = 4,
    A64_S5 = 5,
    A64_S6 = 6,
    A64_S7 = 7,
    A64_S8 = 8,
    A64_S9 = 9,
    A64_S10 = 10,
    A64_S11 = 11,
    A64_S12 = 12,
    A64_S13 = 13,
    A64_S14 = 14,
    A64_S15 = 15,
    A64_S16 = 16,
    A64_S17 = 17,
    A64_S18 = 18,
    A64_S19 = 19,
    A64_S20 = 20,
    A64_S21 = 21,
    A64_S22 = 22,
    A64_S23 = 23,
    A64_S24 = 24,
    A64_S25 = 25,
    A64_S26 = 26,
    A64_S27 = 27,
    A64_S28 = 28,
    A64_S29 = 29,
    A64_S30 = 30,
    A64_S31 = 31
} A64SReg;

/* 128-bit Advanced SIMD/FP view of the same 32 architectural registers. */
typedef A64DReg A64VReg;

/* Canonical lowercase names ("x0".."x30", "xzr", "sp"), or NULL. */
const char *a64_reg_name(A64Reg reg);
/* Canonical lowercase FP names ("d0".."d31" / "s0".."s31"), or NULL. */
const char *a64_dreg_name(A64DReg reg);
const char *a64_sreg_name(A64SReg reg);
const char *a64_vreg_name(A64VReg reg);
/* Canonical lowercase condition name ("eq", "ne", ...), or NULL. */
const char *a64_cond_name(A64Cond cond);

/* ------------------------------------------------------------------ */
/* Labels and fixups                                                  */
/* ------------------------------------------------------------------ */

/*
 * Fixup kinds.  The instruction word keeps a zeroed placeholder field;
 * fixups store the target (label or named symbol) and addend, and are
 * applied by the ELF writers (or emitted as ELF relocations in objects).
 *
 * For relocatable objects the relocation types are:
 *   A64_FIXUP_B26          R_AARCH64_JUMP26
 *   A64_FIXUP_BL26         R_AARCH64_CALL26
 *   A64_FIXUP_B19          R_AARCH64_CONDBR19
 *   A64_FIXUP_ADRP         R_AARCH64_ADR_PREL_PG_HI21
 *   A64_FIXUP_ADD_LO12     R_AARCH64_ADD_ABS_LO12_NC
 *   A64_FIXUP_LDST64_LO12  R_AARCH64_LDST64_ABS_LO12_NC
 *   A64_FIXUP_MOVW_G0      R_AARCH64_MOVW_UABS_G0_NC
 *   A64_FIXUP_MOVW_G1      R_AARCH64_MOVW_UABS_G1_NC
 *   A64_FIXUP_MOVW_G2      R_AARCH64_MOVW_UABS_G2_NC
 *   A64_FIXUP_MOVW_G3      R_AARCH64_MOVW_UABS_G3
 *
 * Branch fixups that target a label bound in the same code buffer are
 * resolved in place even in relocatable objects.  All other fixups target
 * an ELF symbol in objects (section symbols + addend for labels, the named
 * symbol for symbol targets) and are resolved to absolute addresses in
 * executables.
 */
typedef enum {
    A64_FIXUP_B26 = 0,
    A64_FIXUP_BL26 = 1,
    A64_FIXUP_B19 = 2,
    A64_FIXUP_ADRP = 3,
    A64_FIXUP_ADD_LO12 = 4,
    A64_FIXUP_LDST64_LO12 = 5,
    A64_FIXUP_MOVW_G0 = 6,
    A64_FIXUP_MOVW_G1 = 7,
    A64_FIXUP_MOVW_G2 = 8,
    A64_FIXUP_MOVW_G3 = 9
} A64FixupKind;

typedef enum {
    A64_TARGET_LABEL = 0,
    A64_TARGET_SYMBOL = 1
} A64TargetKind;

typedef struct {
    size_t offset;       /* byte offset of the instruction in the code buffer */
    A64FixupKind kind;   /* field being patched */
    A64TargetKind target_kind;
    A64Label label;      /* valid when target_kind == A64_TARGET_LABEL */
    char *symbol;        /* owned by A64Code; valid for A64_TARGET_SYMBOL */
    int64_t addend;      /* byte addend applied to the target value */
} A64Fixup;

/* Allocate a new, initially unbound label. */
int a64_label_new(A64Code *code, A64Label *out_label);
/* Bind a label at the current end of the code buffer. */
int a64_label_bind(A64Code *code, A64Label label);
/* Bind a label at an explicit byte offset (must be <= code size). */
int a64_label_bind_at(A64Code *code, A64Label label, size_t offset);
/* Return a bound label's byte offset; A64_ERR_UNBOUND_LABEL if unbound. */
int a64_label_offset(const A64Code *code, A64Label label, size_t *out_offset);

/* Number of recorded fixups and read-only access to one (NULL if OOB). */
size_t a64_fixup_count(const A64Code *code);
const A64Fixup *a64_fixup_at(const A64Code *code, size_t index);

/*
 * Attach a fixup to an already-emitted instruction at insn_offset.  Useful
 * for backend-generated instruction placeholders.  Returns A64_OK or an
 * error if the offset/kind/label/symbol is invalid.
 */
int a64_fixup_label(A64Code *code, size_t insn_offset, A64FixupKind kind,
                    A64Label label, int64_t addend);
int a64_fixup_symbol(A64Code *code, size_t insn_offset, A64FixupKind kind,
                     const char *symbol, int64_t addend);

/* ------------------------------------------------------------------ */
/* Instruction emitters                                               */
/* ------------------------------------------------------------------ */

/* --- Moves --------------------------------------------------------- */

/* movz/movn/movk: imm16 shifted left by lsl (0, 16, 32 or 48). */
int a64_movz(A64Code *code, A64Reg rd, uint16_t imm16, unsigned lsl);
int a64_movn(A64Code *code, A64Reg rd, uint16_t imm16, unsigned lsl);
int a64_movk(A64Code *code, A64Reg rd, uint16_t imm16, unsigned lsl);

/* mov rd, rm  (ORR rd, xzr, rm). */
int a64_mov_reg(A64Code *code, A64Reg rd, A64Reg rm);

/* Pseudo-instruction: load an arbitrary 64-bit constant using a
 * deterministic shortest movz/movk sequence. */
int a64_mov_imm(A64Code *code, A64Reg rd, uint64_t imm);

/* Load an absolute label/symbol address with a fixed 4-instruction
 * movz/movk sequence carrying MOVW_UABS_G0_NC..G3 fixups. */
int a64_mov_abs_label(A64Code *code, A64Reg rd, A64Label label);
int a64_mov_abs_symbol(A64Code *code, A64Reg rd, const char *symbol);

/* --- Integer arithmetic -------------------------------------------- */

int a64_add_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
/* add/sub shifted register; shift is LSL/LSR/ASR, amount 0..63. */
int a64_add_shifted(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm,
                    A64Shift shift, unsigned amount);
/* add/sub immediate; lsl must be 0 or 12 (imm12 << lsl). */
int a64_add_imm(A64Code *code, A64Reg rd, A64Reg rn, uint32_t imm12,
                unsigned lsl);
int a64_sub_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
int a64_sub_shifted(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm,
                    A64Shift shift, unsigned amount);
int a64_sub_imm(A64Code *code, A64Reg rd, A64Reg rn, uint32_t imm12,
                unsigned lsl);
/* neg rd, rm  (SUB rd, xzr, rm). */
int a64_neg(A64Code *code, A64Reg rd, A64Reg rm);

/* --- Bitwise ------------------------------------------------------- */

int a64_and_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
int a64_orr_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
int a64_eor_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
/* Logical-immediate forms; imm must be an encodable AArch64 bitmask. */
int a64_and_imm(A64Code *code, A64Reg rd, A64Reg rn, uint64_t imm);
int a64_orr_imm(A64Code *code, A64Reg rd, A64Reg rn, uint64_t imm);
int a64_eor_imm(A64Code *code, A64Reg rd, A64Reg rn, uint64_t imm);
/* not rd, rm / mvn rd, rm  (ORN rd, xzr, rm). */
int a64_not(A64Code *code, A64Reg rd, A64Reg rm);

/* --- Shifts -------------------------------------------------------- */

int a64_lsl_imm(A64Code *code, A64Reg rd, A64Reg rn, unsigned amount);
int a64_lsr_imm(A64Code *code, A64Reg rd, A64Reg rn, unsigned amount);
int a64_asr_imm(A64Code *code, A64Reg rd, A64Reg rn, unsigned amount);
int a64_lsl_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
int a64_lsr_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
int a64_asr_reg(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);

/* --- Multiply / divide --------------------------------------------- */

int a64_mul(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
int a64_sdiv(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);
int a64_udiv(A64Code *code, A64Reg rd, A64Reg rn, A64Reg rm);

/* --- Compare / conditional set ------------------------------------- */

int a64_cmp_reg(A64Code *code, A64Reg rn, A64Reg rm);
int a64_cmp_imm(A64Code *code, A64Reg rn, uint32_t imm12, unsigned lsl);
/* cset rd, cond  (CSINC rd, xzr, xzr, invert(cond)). */
int a64_cset(A64Code *code, A64Reg rd, A64Cond cond);

/* --- Scalar floating point (IEEE-754 double, plus binary32 narrowing) --- */

/* Bitwise move between a 64-bit general register and a D register. */
int a64_fmov_d_from_x(A64Code *code, A64DReg dd, A64Reg xn);
int a64_fmov_x_from_d(A64Code *code, A64Reg xd, A64DReg dn);
/* Scalar double-precision arithmetic (IEEE-754 operation per FPCR). */
int a64_fadd(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm);
int a64_fsub(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm);
int a64_fmul(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm);
int a64_fdiv(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm);
/* fneg dd, dn (flips the sign bit). */
int a64_fneg(A64Code *code, A64DReg dd, A64DReg dn);
/* fcmp dn, dm / fcmp dn, #0.0: NZCV = equal(Z=C=1), less(N=1),
 * greater(C=1), or unordered(N=0,Z=0,C=1,V=1). */
int a64_fcmp(A64Code *code, A64DReg dn, A64DReg dm);
int a64_fcmp_zero(A64Code *code, A64DReg dn);
/* fcsel dd, dn, dm, cond (select dn when cond holds, else dm). */
int a64_fcsel(A64Code *code, A64DReg dd, A64DReg dn, A64DReg dm,
              A64Cond cond);
/* scvtf/ucvtf dd, xn: 64-bit signed/unsigned integer to double. */
int a64_scvtf_d(A64Code *code, A64DReg dd, A64Reg xn);
int a64_ucvtf_d(A64Code *code, A64DReg dd, A64Reg xn);
/* fcvtzs/fcvtzu xd, dn: double to 64-bit signed/unsigned integer with
 * round-toward-zero; out-of-range values saturate. */
int a64_fcvtzs_x(A64Code *code, A64Reg xd, A64DReg dn);
int a64_fcvtzu_x(A64Code *code, A64Reg xd, A64DReg dn);
/* fcvt dd, sn (binary32 -> binary64) and fcvt sd, dn (binary64 -> binary32,
 * rounding to single precision). */
int a64_fcvt_d_from_s(A64Code *code, A64DReg dd, A64SReg sn);
int a64_fcvt_s_from_d(A64Code *code, A64SReg sd, A64DReg dn);

/* --- Advanced SIMD / NEON packed lanes ----------------------------- */

/* These emitters use Q/V register views of the FP/SIMD register file.
 * All helpers validate the 0..31 architectural register range. */
int a64_neon_fadd_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_fsub_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_fmul_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_fdiv_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_fneg_2d(A64Code *code, A64VReg vd, A64VReg vn);
int a64_neon_add_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_sub_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_mul_4s(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_neg_2d(A64Code *code, A64VReg vd, A64VReg vn);
int a64_neon_and_16b(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_orr_16b(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_eor_16b(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_not_16b(A64Code *code, A64VReg vd, A64VReg vn);
int a64_neon_mov_16b(A64Code *code, A64VReg vd, A64VReg vn);
int a64_neon_shl_2d(A64Code *code, A64VReg vd, A64VReg vn, unsigned shift);
int a64_neon_sshr_2d(A64Code *code, A64VReg vd, A64VReg vn, unsigned shift);
int a64_neon_ushr_2d(A64Code *code, A64VReg vd, A64VReg vn, unsigned shift);
int a64_neon_cmeq_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_addp_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_cmgt_2d(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_cmlt_zero_2d(A64Code *code, A64VReg vd, A64VReg vn);
int a64_neon_smull_2d_2s(A64Code *code, A64VReg vd, A64VReg vn,
                         A64VReg vm);
int a64_neon_umull_2d_2s(A64Code *code, A64VReg vd, A64VReg vn,
                         A64VReg vm);
int a64_neon_uzp1_4s(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_uzp2_4s(A64Code *code, A64VReg vd, A64VReg vn, A64VReg vm);
int a64_neon_movi_zero_2d(A64Code *code, A64VReg vd);
int a64_neon_dup_d0_2d(A64Code *code, A64VReg vd, A64VReg vn);
int a64_neon_dup_x_2d(A64Code *code, A64VReg vd, A64Reg xn);
int a64_neon_umov_d(A64Code *code, A64Reg xd, A64VReg vn, unsigned index);

/* --- Memory -------------------------------------------------------- */

/* ldr/str xt, [xn, #offset] (unsigned scaled offset, multiple of 8,
 * 0..32760 bytes). */
int a64_ldr_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_str_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
/* Narrow zero-/sign-extending loads and truncating stores. The offset is
 * unsigned and scaled by the access size: ldrsw/ldr wt/str wt take multiples
 * of 4 in 0..16380, ldrb/strb take 0..4095. Loads define all 64 bits. */
int a64_ldrsw_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_ldr_w_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_str_w_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_ldrb_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_ldrsb_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_strb_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_ldrh_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_ldrsh_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
int a64_strh_imm(A64Code *code, A64Reg rt, A64Reg rn, uint32_t offset_bytes);
/* ldur/stur xt, [xn, #simm9] (unscaled signed byte offset -256..255). */
int a64_ldur(A64Code *code, A64Reg rt, A64Reg rn, int32_t offset_bytes);
int a64_stur(A64Code *code, A64Reg rt, A64Reg rn, int32_t offset_bytes);
/* ldr/str dt, [xn, #offset] (unsigned scaled by 8, multiple of 8,
 * 0..32760 bytes) and ldur/stur dt (unscaled -256..255). */
int a64_ldr_d_imm(A64Code *code, A64DReg rt, A64Reg rn,
                  uint32_t offset_bytes);
int a64_str_d_imm(A64Code *code, A64DReg rt, A64Reg rn,
                  uint32_t offset_bytes);
int a64_ldur_d(A64Code *code, A64DReg rt, A64Reg rn, int32_t offset_bytes);
int a64_stur_d(A64Code *code, A64DReg rt, A64Reg rn, int32_t offset_bytes);
/* ldr/str qt, [xn, #offset] (unsigned scaled by 16, multiple of 16,
 * 0..65520 bytes); unaligned normal-memory addresses are architecturally
 * permitted on AArch64. */
int a64_ldr_q_imm(A64Code *code, A64VReg rt, A64Reg rn,
                  uint32_t offset_bytes);
int a64_str_q_imm(A64Code *code, A64VReg rt, A64Reg rn,
                  uint32_t offset_bytes);
/* ldp/stp rt, rt2, [rn, #offset] (signed scaled offset, multiple of 8,
 * -512..504 bytes). */
int a64_ldp(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
            int32_t offset_bytes);
int a64_stp(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
            int32_t offset_bytes);
/* ldp/stp rt, rt2, [rn, #offset]! (pre-index / writeback). */
int a64_ldp_pre(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
                int32_t offset_bytes);
int a64_stp_pre(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
                int32_t offset_bytes);
/* ldp/stp rt, rt2, [rn], #offset (post-index / writeback). */
int a64_ldp_post(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
                 int32_t offset_bytes);
int a64_stp_post(A64Code *code, A64Reg rt, A64Reg rt2, A64Reg rn,
                 int32_t offset_bytes);
/* ldr/str xt, [xn, :lo12:target] with LDST64_ABS_LO12_NC fixups. */
int a64_ldr_lo12_label(A64Code *code, A64Reg rt, A64Reg rn, A64Label label);
int a64_ldr_lo12_symbol(A64Code *code, A64Reg rt, A64Reg rn,
                        const char *symbol);
int a64_str_lo12_label(A64Code *code, A64Reg rt, A64Reg rn, A64Label label);
int a64_str_lo12_symbol(A64Code *code, A64Reg rt, A64Reg rn,
                        const char *symbol);

/* --- PC-relative addressing ---------------------------------------- */

/* adrp rd, target (page-granular ADRP fixup). */
int a64_adrp_label(A64Code *code, A64Reg rd, A64Label label);
int a64_adrp_symbol(A64Code *code, A64Reg rd, const char *symbol);
/* add rd, rn, :lo12:target (ADD_ABS_LO12_NC fixup). */
int a64_add_lo12_label(A64Code *code, A64Reg rd, A64Reg rn, A64Label label);
int a64_add_lo12_symbol(A64Code *code, A64Reg rd, A64Reg rn,
                        const char *symbol);
/* Convenience pair: adrp rd, target ; add rd, rd, :lo12:target. */
int a64_adrp_add_label(A64Code *code, A64Reg rd, A64Label label);
int a64_adrp_add_symbol(A64Code *code, A64Reg rd, const char *symbol);

/* --- Branches and control flow ------------------------------------- */

int a64_b_label(A64Code *code, A64Label label);
int a64_b_symbol(A64Code *code, const char *symbol);
int a64_bl_label(A64Code *code, A64Label label);
int a64_bl_symbol(A64Code *code, const char *symbol);
int a64_b_cond_label(A64Code *code, A64Cond cond, A64Label label);
int a64_b_cond_symbol(A64Code *code, A64Cond cond, const char *symbol);
int a64_cbz_label(A64Code *code, A64Reg rt, A64Label label);
int a64_cbnz_label(A64Code *code, A64Reg rt, A64Label label);
int a64_cbz_symbol(A64Code *code, A64Reg rt, const char *symbol);
int a64_cbnz_symbol(A64Code *code, A64Reg rt, const char *symbol);
int a64_br(A64Code *code, A64Reg rn);
int a64_blr(A64Code *code, A64Reg rn);
/* ret (uses x30); ret_reg rn uses an explicit register. */
int a64_ret(A64Code *code);
int a64_ret_reg(A64Code *code, A64Reg rn);
int a64_svc(A64Code *code, uint16_t imm16);
int a64_nop(A64Code *code);

/* ------------------------------------------------------------------ */
/* Deterministic GAS-style assembly renderer                          */
/* ------------------------------------------------------------------ */

/*
 * Render the code buffer as GAS assembly text:
 *   - starts with ".text\n";
 *   - internal labels are printed as ".L<id>:" on their own lines;
 *   - every instruction is printed as "\t<mnemonic> <operands>\n";
 *   - branches/ADRP/low-12/abs fixups reference ".L<id>" or the named
 *     symbol, using ":lo12:" and ":abs_gN[_nc]:" expression syntax.
 *
 * Returns a malloc'd NUL-terminated string, or NULL on failure.  Free with
 * a64_asm_free() (or free()).  Output is byte-identical for identical
 * code buffers.
 */
char *a64_render_asm(const A64Code *code);
void a64_asm_free(char *text);

/* ------------------------------------------------------------------ */
/* ELF64 EM_AARCH64 object and executable writers                     */
/* ------------------------------------------------------------------ */

typedef enum {
    A64_SEC_UNDEF = 0,
    A64_SEC_TEXT = 1,
    A64_SEC_DATA = 2,
    A64_SEC_BSS = 3,
    A64_SEC_ABS = 0xfff1
} A64Section;

typedef enum {
    A64_BIND_LOCAL = 0,
    A64_BIND_GLOBAL = 1,
    A64_BIND_WEAK = 2
} A64Binding;

typedef enum {
    A64_TYPE_NOTYPE = 0,
    A64_TYPE_OBJECT = 1,
    A64_TYPE_FUNC = 2
} A64SymbolType;

/*
 * One symbol definition.
 *   name   : non-empty NUL-terminated symbol name (caller-owned)
 *   section: TEXT/DATA/BSS with value = offset within that section, or
 *            ABS with value = absolute value, or UNDEF (value 0, global)
 *   size   : symbol size in bytes (0 if unknown)
 *   binding/type: ELF binding/type
 * All defined section symbols must lie within their section
 * (value + size <= section size).
 */
typedef struct {
    const char *name;
    A64Section section;
    uint64_t value;
    uint64_t size;
    A64Binding binding;
    A64SymbolType type;
} A64Symbol;

/* One absolute 64-bit relocation applied to the `.data` section image
 * (e.g. runtime backtrace metadata function pointers).  `offset` is a byte
 * offset inside data/data_len; `symbol_index` indexes spec->symbols. */
typedef struct {
    uint64_t offset;
    size_t symbol_index;
    int64_t addend;
} A64DataReloc;

/* Optional split output section for code bytes (e.g. one ".text.<fn>"
 * section per function/helper).  Ranges are half-open byte offsets into
 * spec->code; they must be ordered, non-overlapping and in range.  Symbols
 * and fixups are mapped into the containing section automatically, and
 * cross-section branches become ELF relocations against the target section
 * symbol so the linker can GC/ICF sections independently.  When omitted
 * (NULL/zero) the writer keeps the legacy single ".text" section. */
typedef struct {
    const char *name;
    size_t start;
    size_t end;
    uint64_t align;
} A64TextSection;

/* Optional split output section for constant/data bytes (e.g. one
 * ".rodata.<name>" or ".data.<name>" section per constant).  writable == 0
 * emits SHF_ALLOC read-only .rodata; writable != 0 emits SHF_ALLOC|SHF_WRITE
 * .data.  Offset/size are relative to spec->data.  When omitted the writer
 * keeps the legacy single ".data" section. */
typedef struct {
    const char *name;
    int writable;
    size_t offset;
    size_t size;
    uint64_t align;
} A64DataSection;

/* One relocation site inside an optional DWARF/unwind metadata section.
 * target: 0=.text (unsplit code offset in addend), 1=.debug_abbrev,
 * 2=.debug_str, 3=.debug_line. */
typedef struct {
    size_t offset;
    uint8_t size;
    uint8_t target;
    uint64_t addend;
} A64MetaReloc;

/* Input for a relocatable ET_REL object.
 *
 * .text comes from code, .data from data/data_len, .bss is bss_size zero
 * bytes.  No file bytes are emitted for .bss.  All fixups in code are
 * either resolved in place (same-section label branches) or converted to
 * entries in .rela.text referencing a section or named symbol.  Named
 * fixup targets must match one of symbols[].  Optional split text/data
 * section lists replace the single `.text`/`.data` outputs with
 * per-function/per-constant sections (`/rela.<section>` per target). */
typedef struct {
    const A64Code *code;
    const uint8_t *data;
    size_t data_len;
    size_t bss_size;
    const A64Symbol *symbols;
    size_t symbol_count;
    /* Optional `.rela.data` entries (4-byte aligned/8-byte fields). */
    const A64DataReloc *data_relocs;
    size_t data_reloc_count;
    /* Optional split text/data section layout (see A64TextSection /
     * A64DataSection).  Both must be omitted together or supplied together
     * when data_len > 0. */
    const A64TextSection *text_sections;
    size_t text_section_count;
    const A64DataSection *data_sections;
    size_t data_section_count;
    /* Optional prebuilt deterministic DWARF v4 `.debug_line` section image
     * (built by the caller from source line/column metadata).  When
     * debug_line_len > 0 it is emitted as a non-alloc SHT_PROGBITS
     * ".debug_line" section; debug_line must then be non-NULL. */
    const uint8_t *debug_line;
    size_t debug_line_len;
    /* Optional prebuilt deterministic metadata images (non-alloc
     * SHT_PROGBITS, no relocations): `.debug_info`, `.debug_abbrev`,
     * `.debug_str` and `.eh_frame`.  A non-zero length requires a non-NULL
     * pointer and emits the matching section after `.debug_line`. */
    const uint8_t *debug_info;
    size_t debug_info_len;
    const uint8_t *debug_abbrev;
    size_t debug_abbrev_len;
    const uint8_t *debug_str;
    size_t debug_str_len;
    const uint8_t *eh_frame;
    size_t eh_frame_len;
    /* Optional relocations for .debug_line / .debug_info / .eh_frame. */
    const A64MetaReloc *debug_line_relocs;
    size_t debug_line_reloc_count;
    const A64MetaReloc *debug_info_relocs;
    size_t debug_info_reloc_count;
    const A64MetaReloc *eh_frame_relocs;
    size_t eh_frame_reloc_count;
} A64ObjectSpec;

/* Input for a freestanding ET_EXEC image (Linux AArch64).
 *
 * Layout mirrors src/backend/elf_x64.c:
 *   - file 0: ELF64 header + 1 or 2 PT_LOAD program headers;
 *   - .text immediately follows the headers, entry = base + code_off + entry;
 *   - read-only data is appended to the R+X segment when data_writable == 0
 *     and bss_size == 0;
 *   - when data_writable != 0 or bss_size > 0, a second page-aligned PT_LOAD
 *     (R+W) holds writable data and/or bss; zero padding aligns it in file;
 *   - no PT_INTERP, .dynamic, sections or relocations are emitted.
 *
 * entry is a byte offset into .text (must be 4-byte aligned and < code_len).
 * All fixups are resolved to absolute virtual addresses; named symbols must
 * exist and be defined (TEXT/DATA/BSS/ABS).  Base virtual address is
 * A64_EXEC_BASE_VADDR. */
typedef struct {
    const A64Code *code;
    const uint8_t *data;
    size_t data_len;
    size_t bss_size;
    const A64Symbol *symbols;
    size_t symbol_count;
    /* Optional absolute 64-bit data relocations resolved in-place. */
    const A64DataReloc *data_relocs;
    size_t data_reloc_count;
    uint64_t entry;
    int data_writable;
    /* Optional prebuilt deterministic DWARF v4 `.debug_line` section image
     * whose addresses are final virtual addresses (A64_EXEC_BASE_VADDR +
     * code offset).  When debug_line_len > 0 the executable carries section
     * headers for .text/.rodata/.data/.bss/.debug_line/.shstrtab. */
    const uint8_t *debug_line;
    size_t debug_line_len;
    /* Optional prebuilt deterministic metadata images (non-alloc
     * SHT_PROGBITS, no relocations): `.debug_info`, `.debug_abbrev`,
     * `.debug_str` and `.eh_frame`.  Any non-zero length enables section
     * metadata; all sections are packed in the page gap when they fit. */
    const uint8_t *debug_info;
    size_t debug_info_len;
    const uint8_t *debug_abbrev;
    size_t debug_abbrev_len;
    const uint8_t *debug_str;
    size_t debug_str_len;
    const uint8_t *eh_frame;
    size_t eh_frame_len;
} A64ExecSpec;

/* Return the file offset of `.text` for a64_emit_executable() with the
 * given data/BSS layout.  Callers building `.debug_line` addresses for a
 * freestanding executable use A64_EXEC_BASE_VADDR + this offset. */
size_t a64_executable_code_offset(size_t data_len, size_t bss_size,
                                  int data_writable);

/* Emit a relocatable ELF64 relocatable object (ET_REL, EM_AARCH64). */
int a64_emit_object(const A64ObjectSpec *spec, uint8_t **out_buf,
                    size_t *out_len);

/* Emit a freestanding ELF64 executable (ET_EXEC, EM_AARCH64). */
int a64_emit_executable(const A64ExecSpec *spec, uint8_t **out_buf,
                        size_t *out_len);

/* Free a buffer returned by the ELF emitters.  Accepts NULL. */
void a64_buf_free(uint8_t *buf);

#define A64_EXEC_BASE_VADDR UINT64_C(0x400000)

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_ARM64_H */
