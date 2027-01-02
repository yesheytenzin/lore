/*
 * riscv64.h — deterministic RV64I machine-code encoder and ELF64 relocation
 * emitter.
 *
 * This module is the self-contained instruction layer for the direct RISC-V
 * 64 backend.  It emits little-endian RV64I instruction words into a growable
 * code buffer, records labels/fixups and a deterministic GAS-style assembly
 * listing, and applies fixups (or emits relocations for relocatable objects).
 * It has no dependency on the frontend, IR, VM or any external assembler.
 *
 * Supported instruction surface (RV64I base integer, no M/A/F/D/C):
 *   lui/addi/addiw/slti/sltiu/xori/ori/andi/slli/srli/srai,
 *   add/sub/sll/slt/sltu/xor/srl/sra/or/and,
 *   lbu/ld/sb/sd,
 *   beq/bne/blt/bge/bltu/bgeu, jal/jalr, ecall/ebreak.
 *
 * Fixups to numeric labels are always resolved inside the code buffer.
 * Fixups to symbolic targets are resolved against caller-supplied symbols for
 * executables or emitted as RISC-V ELF64 RELA records for objects.
 */
#ifndef LANG_BACKEND_RISCV64_H
#define LANG_BACKEND_RISCV64_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RV_X0 = 0,
    RV_X1 = 1,
    RV_X2 = 2,
    RV_X3 = 3,
    RV_X4 = 4,
    RV_X5 = 5,
    RV_X6 = 6,
    RV_X7 = 7,
    RV_X8 = 8,
    RV_X9 = 9,
    RV_X10 = 10,
    RV_X11 = 11,
    RV_X12 = 12,
    RV_X13 = 13,
    RV_X14 = 14,
    RV_X15 = 15,
    RV_X16 = 16,
    RV_X17 = 17,
    RV_X18 = 18,
    RV_X19 = 19,
    RV_X20 = 20,
    RV_X21 = 21,
    RV_X22 = 22,
    RV_X23 = 23,
    RV_X24 = 24,
    RV_X25 = 25,
    RV_X26 = 26,
    RV_X27 = 27,
    RV_X28 = 28,
    RV_X29 = 29,
    RV_X30 = 30,
    RV_X31 = 31,
    RV_ZERO = 0,
    RV_RA = 1,
    RV_SP = 2,
    RV_GP = 3,
    RV_TP = 4,
    RV_T0 = 5,
    RV_T1 = 6,
    RV_T2 = 7,
    RV_S0 = 8,
    RV_FP = 8,
    RV_S1 = 9,
    RV_A0 = 10,
    RV_A1 = 11,
    RV_A2 = 12,
    RV_A3 = 13,
    RV_A4 = 14,
    RV_A5 = 15,
    RV_A6 = 16,
    RV_A7 = 17,
    RV_S2 = 18,
    RV_S3 = 19,
    RV_S4 = 20,
    RV_S5 = 21,
    RV_S6 = 22,
    RV_S7 = 23,
    RV_S8 = 24,
    RV_S9 = 25,
    RV_S10 = 26,
    RV_S11 = 27,
    RV_T3 = 28,
    RV_T4 = 29,
    RV_T5 = 30,
    RV_T6 = 31
} RvReg;

typedef enum {
    RV_OK = 0,
    RV_ERR_INVALID = -1,
    RV_ERR_RANGE = -2,
    RV_ERR_BAD_LABEL = -3,
    RV_ERR_UNBOUND_LABEL = -4,
    RV_ERR_BAD_SYMBOL = -5,
    RV_ERR_TOO_LARGE = -6,
    RV_ERR_NOMEM = -7
} RvError;

typedef enum {
    RV_FIX_B = 0,      /* B-type branch offset */
    RV_FIX_J = 1,      /* J-type jal offset */
    RV_FIX_HI20 = 2,   /* U-type absolute %hi20 */
    RV_FIX_LO12_I = 3  /* I-type absolute %lo12 */
} RvFixKind;

typedef struct RvCode RvCode;
typedef uint32_t RvLabel;
#define RV_NO_LABEL UINT32_MAX

typedef struct RvReloc {
    uint32_t type;   /* R_RISCV_* */
    uint32_t offset; /* offset within .text */
    char *symbol;    /* owned */
    int64_t addend;
} RvReloc;

typedef struct RvSymVal {
    const char *name;
    uint64_t value;
} RvSymVal;

RvCode *rv_code_new(void);
void rv_code_free(RvCode *code);

int rv_label_new(RvCode *code, RvLabel *out_label);
int rv_label_bind(RvCode *code, RvLabel label);
size_t rv_code_size(const RvCode *code);
const uint8_t *rv_code_data(const RvCode *code);
const char *rv_code_asm(const RvCode *code);

/* Append a symbol label line to the GAS-style assembly listing.  This does
 * not affect encoded machine code. */
int rv_asm_symbol(RvCode *code, const char *symbol);

/* Emit one instruction.  Immediate arguments are range-checked. */
int rv_addi(RvCode *c, RvReg rd, RvReg rs1, int32_t imm);
int rv_addiw(RvCode *c, RvReg rd, RvReg rs1, int32_t imm);
int rv_slti(RvCode *c, RvReg rd, RvReg rs1, int32_t imm);
int rv_sltiu(RvCode *c, RvReg rd, RvReg rs1, int32_t imm);
int rv_xori(RvCode *c, RvReg rd, RvReg rs1, int32_t imm);
int rv_ori(RvCode *c, RvReg rd, RvReg rs1, int32_t imm);
int rv_andi(RvCode *c, RvReg rd, RvReg rs1, int32_t imm);
int rv_slli(RvCode *c, RvReg rd, RvReg rs1, unsigned shamt);
int rv_srli(RvCode *c, RvReg rd, RvReg rs1, unsigned shamt);
int rv_srai(RvCode *c, RvReg rd, RvReg rs1, unsigned shamt);
int rv_add(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_sub(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_sll(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_slt(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_sltu(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_xor(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_srl(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_sra(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_or(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_and(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2);
int rv_lb(RvCode *c, RvReg rd, RvReg rs1, int32_t off);
int rv_lbu(RvCode *c, RvReg rd, RvReg rs1, int32_t off);
int rv_lh(RvCode *c, RvReg rd, RvReg rs1, int32_t off);
int rv_lhu(RvCode *c, RvReg rd, RvReg rs1, int32_t off);
int rv_lw(RvCode *c, RvReg rd, RvReg rs1, int32_t off);
int rv_lwu(RvCode *c, RvReg rd, RvReg rs1, int32_t off);
int rv_ld(RvCode *c, RvReg rd, RvReg rs1, int32_t off);
int rv_sb(RvCode *c, RvReg rs2, RvReg rs1, int32_t off);
int rv_sh(RvCode *c, RvReg rs2, RvReg rs1, int32_t off);
int rv_sw(RvCode *c, RvReg rs2, RvReg rs1, int32_t off);
int rv_sd(RvCode *c, RvReg rs2, RvReg rs1, int32_t off);

/* RV64D scalar double-precision instructions (used by the direct backend
 * for f64 language values).  Floating-point register operands are 0..31. */
int rv_fld(RvCode *c, unsigned fd, RvReg rs1, int32_t off);
int rv_fsd(RvCode *c, unsigned fs, RvReg rs1, int32_t off);
int rv_fadd_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2);
int rv_fsub_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2);
int rv_fmul_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2);
int rv_fdiv_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2);
int rv_fsgnj_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2);
int rv_fsgnjn_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2);
int rv_fsgnjx_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2);
int rv_feq_d(RvCode *c, RvReg rd, unsigned fs1, unsigned fs2);
int rv_flt_d(RvCode *c, RvReg rd, unsigned fs1, unsigned fs2);
int rv_fle_d(RvCode *c, RvReg rd, unsigned fs1, unsigned fs2);
int rv_fcvt_d_w(RvCode *c, unsigned fd, RvReg rs1);
int rv_fcvt_d_wu(RvCode *c, unsigned fd, RvReg rs1);
int rv_fcvt_d_l(RvCode *c, unsigned fd, RvReg rs1);
int rv_fcvt_d_lu(RvCode *c, unsigned fd, RvReg rs1);
int rv_fcvt_w_d(RvCode *c, RvReg rd, unsigned fs1);
int rv_fcvt_wu_d(RvCode *c, RvReg rd, unsigned fs1);
int rv_fcvt_l_d(RvCode *c, RvReg rd, unsigned fs1);
int rv_fcvt_lu_d(RvCode *c, RvReg rd, unsigned fs1);
int rv_fcvt_s_d(RvCode *c, unsigned fd, unsigned fs1);
int rv_fcvt_d_s(RvCode *c, unsigned fd, unsigned fs1);
int rv_fmv_x_d(RvCode *c, RvReg rd, unsigned fs1);
int rv_fmv_d_x(RvCode *c, unsigned fd, RvReg rs1);
int rv_beq(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target);
int rv_bne(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target);
int rv_blt(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target);
int rv_bge(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target);
int rv_bltu(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target);
int rv_bgeu(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target);
int rv_jal(RvCode *c, RvReg rd, RvLabel target);
int rv_jalr(RvCode *c, RvReg rd, RvReg rs1, int32_t imm);
int rv_ecall(RvCode *c);
int rv_ebreak(RvCode *c);

/* Symbol-target instructions. */
int rv_jal_symbol(RvCode *c, RvReg rd, const char *symbol, int64_t addend);
int rv_lui_symbol(RvCode *c, RvReg rd, const char *symbol);
int rv_addi_symbol(RvCode *c, RvReg rd, RvReg rs1, const char *symbol);

/* Pseudo-instructions. */
int rv_mv(RvCode *c, RvReg rd, RvReg rs);
int rv_nop(RvCode *c);
int rv_ret(RvCode *c);
int rv_li(RvCode *c, RvReg rd, uint64_t value);

/* Apply all fixups.  When `for_object` is nonzero, symbolic fixups become
 * RISC-V RELA entries instead of being resolved; label fixups are always
 * patched in place.  The caller owns *out_bytes and *out_relocs. */
int rv_code_finalize(const RvCode *code, uint64_t code_vaddr,
                     const RvSymVal *syms, size_t n_syms, int for_object,
                     uint8_t **out_bytes, size_t *out_len,
                     RvReloc **out_relocs, size_t *out_nrelocs,
                     char *errbuf, size_t errcap);
void rv_relocs_free(RvReloc *relocs, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_RISCV64_H */
