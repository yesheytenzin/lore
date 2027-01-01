/* Test harness for the AArch64 encoder / assembler / ELF writer.
 *
 * Usage:
 *   arm64_harness check
 *   arm64_harness hello <message> <outfile>
 *   arm64_harness hello_writable <message> <outfile>
 *   arm64_harness compute <outfile>
 *   arm64_harness sample <objfile> <asmfile>
 */
#include "backend/arm64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int write_file(const char *path, const void *buf, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return 1;
    }
    size_t written = len > 0u ? fwrite(buf, 1u, len, f) : 0u;
    int close_rc = fclose(f);
    if (written != len || close_rc != 0) {
        return 1;
    }
    return 0;
}

static uint32_t word_at(const A64Code *code, size_t index)
{
    const uint8_t *p = a64_code_data(code) + index * 4u;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int failures;

static void expect_word(const char *what, const A64Code *code, size_t index,
                        uint32_t want)
{
    uint32_t got = word_at(code, index);
    if (got != want) {
        fprintf(stderr, "FAIL %s: got 0x%08x want 0x%08x\n", what,
                (unsigned)got, (unsigned)want);
        failures++;
    }
}

static void expect_rc(const char *what, int got, int want)
{
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %d want %d\n", what, got, want);
        failures++;
    }
}

static void expect_true(const char *what, int cond)
{
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", what);
        failures++;
    }
}

#define TRY(expr)                                                          \
    do {                                                                   \
        int try_rc = (expr);                                               \
        if (try_rc != A64_OK) {                                            \
            fprintf(stderr, "FAIL %s -> %d\n", #expr, try_rc);             \
            return 1;                                                      \
        }                                                                  \
    } while (0)

static int check_encodings(void)
{
    A64Code *c = a64_code_new();
    if (c == NULL) {
        fprintf(stderr, "FAIL code_new\n");
        return 1;
    }

    /* Moves. */
    TRY(a64_movz(c, A64_X0, 0x1234u, 16u));
    expect_word("movz x0,#0x1234,lsl#16", c, 0u, 0xD2A24680u);
    TRY(a64_movk(c, A64_X0, 0xabcd, 0u));
    expect_word("movk x0,#0xabcd", c, 1u, 0xF29579A0u);
    TRY(a64_movn(c, A64_X1, 0x55u, 0u));
    expect_word("movn x1,#0x55", c, 2u, 0x92800AA1u);
    TRY(a64_mov_reg(c, A64_X0, A64_X1));
    expect_word("mov x0,x1", c, 3u, 0xAA0103E0u);
    TRY(a64_mov_imm(c, A64_X2, 0u));
    expect_word("mov_imm zero", c, 4u, 0xD2800002u);
    TRY(a64_mov_imm(c, A64_X3, UINT64_C(0x123456789abcdef0)));
    expect_word("mov_imm chunk0", c, 5u, 0xD29BDE03u);
    expect_word("mov_imm chunk1", c, 6u, 0xF2B35783u);
    expect_word("mov_imm chunk2", c, 7u, 0xF2CACF03u);
    expect_word("mov_imm chunk3", c, 8u, 0xF2E24683u);

    size_t idx = 9u;
    /* Arithmetic and logical. */
    TRY(a64_add_reg(c, A64_X0, A64_X1, A64_X2));
    expect_word("add reg", c, idx++, 0x8B020020u);
    TRY(a64_add_shifted(c, A64_X0, A64_X1, A64_X2, A64_SHIFT_LSL, 3u));
    expect_word("add lsl#3", c, idx++, 0x8B020C20u);
    TRY(a64_add_imm(c, A64_X0, A64_X1, 8u, 0u));
    expect_word("add imm", c, idx++, 0x91002020u);
    TRY(a64_add_imm(c, A64_X0, A64_X1, 1u, 12u));
    expect_word("add imm lsl#12", c, idx++, 0x91400420u);
    TRY(a64_sub_reg(c, A64_X0, A64_X1, A64_X2));
    expect_word("sub reg", c, idx++, 0xCB020020u);
    TRY(a64_sub_shifted(c, A64_X0, A64_X1, A64_X2, A64_SHIFT_ASR, 4u));
    expect_word("sub asr#4", c, idx++, 0xCB821020u);
    TRY(a64_sub_imm(c, A64_X0, A64_X1, 1u, 0u));
    expect_word("sub imm", c, idx++, 0xD1000420u);
    TRY(a64_neg(c, A64_X0, A64_X1));
    expect_word("neg", c, idx++, 0xCB0103E0u);
    TRY(a64_and_reg(c, A64_X0, A64_X1, A64_X2));
    expect_word("and reg", c, idx++, 0x8A020020u);
    TRY(a64_orr_reg(c, A64_X0, A64_X1, A64_X2));
    expect_word("orr reg", c, idx++, 0xAA020020u);
    TRY(a64_eor_reg(c, A64_X0, A64_X1, A64_X2));
    expect_word("eor reg", c, idx++, 0xCA020020u);
    TRY(a64_and_imm(c, A64_X0, A64_X1, UINT64_C(0xff)));
    expect_word("and #0xff", c, idx++, 0x92401C20u);
    TRY(a64_and_imm(c, A64_X0, A64_X1, UINT64_C(0xffff)));
    expect_word("and #0xffff", c, idx++, 0x92403C20u);
    TRY(a64_orr_imm(c, A64_X0, A64_X1, UINT64_C(0xff)));
    expect_word("orr #0xff", c, idx++, 0xB2401C20u);
    TRY(a64_eor_imm(c, A64_X0, A64_X1, UINT64_C(0xf0f0f0f0f0f0f0f0)));
    expect_word("eor #0xf0...", c, idx++, 0xD204CC20u);
    TRY(a64_and_imm(c, A64_SP, A64_XZR, ~UINT64_C(0xf)));
    expect_word("and sp,xzr,#-16", c, idx++, 0x927CEFFFu);
    TRY(a64_and_imm(c, A64_X0, A64_X1, UINT64_C(0x5555555555555555)));
    expect_word("and #0x55...", c, idx++, 0x9200F020u);
    TRY(a64_orr_imm(c, A64_X0, A64_X1, UINT64_C(0x00ff00ff00ff00ff)));
    expect_word("orr #0x00ff...", c, idx++, 0xB2009C20u);
    TRY(a64_not(c, A64_X0, A64_X1));
    expect_word("not", c, idx++, 0xAA2103E0u);

    /* Shifts, multiply, divide, compare, cset. */
    TRY(a64_lsl_imm(c, A64_X0, A64_X1, 3u));
    expect_word("lsl imm", c, idx++, 0xD37DF020u);
    TRY(a64_lsr_imm(c, A64_X0, A64_X1, 3u));
    expect_word("lsr imm", c, idx++, 0xD343FC20u);
    TRY(a64_asr_imm(c, A64_X0, A64_X1, 3u));
    expect_word("asr imm", c, idx++, 0x9343FC20u);
    TRY(a64_lsl_reg(c, A64_X0, A64_X1, A64_X2));
    expect_word("lsl reg", c, idx++, 0x9AC22020u);
    TRY(a64_lsr_reg(c, A64_X0, A64_X1, A64_X2));
    expect_word("lsr reg", c, idx++, 0x9AC22420u);
    TRY(a64_asr_reg(c, A64_X0, A64_X1, A64_X2));
    expect_word("asr reg", c, idx++, 0x9AC22820u);
    TRY(a64_mul(c, A64_X0, A64_X1, A64_X2));
    expect_word("mul", c, idx++, 0x9B027C20u);
    TRY(a64_sdiv(c, A64_X0, A64_X1, A64_X2));
    expect_word("sdiv", c, idx++, 0x9AC20C20u);
    TRY(a64_udiv(c, A64_X0, A64_X1, A64_X2));
    expect_word("udiv", c, idx++, 0x9AC20820u);
    TRY(a64_cmp_reg(c, A64_X0, A64_X1));
    expect_word("cmp reg", c, idx++, 0xEB01001Fu);
    TRY(a64_cmp_imm(c, A64_X0, 1u, 0u));
    expect_word("cmp imm", c, idx++, 0xF100041Fu);
    TRY(a64_cmp_imm(c, A64_X0, 1u, 12u));
    expect_word("cmp imm lsl12", c, idx++, 0xF140041Fu);
    TRY(a64_cset(c, A64_X0, A64_COND_EQ));
    expect_word("cset eq", c, idx++, 0x9A9F17E0u);
    TRY(a64_cset(c, A64_X0, A64_COND_NE));
    expect_word("cset ne", c, idx++, 0x9A9F07E0u);

    /* Scalar floating point (FP/SIMD register file). */
    TRY(a64_fadd(c, A64_D0, A64_D1, A64_D2));
    expect_word("fadd", c, idx++, 0x1E622820u);
    TRY(a64_fsub(c, A64_D3, A64_D4, A64_D5));
    expect_word("fsub", c, idx++, 0x1E653883u);
    TRY(a64_fmul(c, A64_D6, A64_D7, A64_D8));
    expect_word("fmul", c, idx++, 0x1E6808E6u);
    TRY(a64_fdiv(c, A64_D9, A64_D10, A64_D11));
    expect_word("fdiv", c, idx++, 0x1E6B1949u);
    TRY(a64_fneg(c, A64_D12, A64_D13));
    expect_word("fneg", c, idx++, 0x1E6141ACu);
    TRY(a64_fcmp(c, A64_D16, A64_D17));
    expect_word("fcmp", c, idx++, 0x1E712200u);
    TRY(a64_fcmp_zero(c, A64_D18));
    expect_word("fcmp #0.0", c, idx++, 0x1E602248u);
    TRY(a64_fcsel(c, A64_D19, A64_D20, A64_D21, A64_COND_EQ));
    expect_word("fcsel", c, idx++, 0x1E750E93u);
    TRY(a64_fcsel(c, A64_D31, A64_D30, A64_D29, A64_COND_LS));
    expect_word("fcsel ls d31", c, idx++, 0x1E7D9FDFu);
    TRY(a64_fmov_d_from_x(c, A64_D22, A64_X23));
    expect_word("fmov d,x", c, idx++, 0x9E6702F6u);
    TRY(a64_fmov_x_from_d(c, A64_X24, A64_D25));
    expect_word("fmov x,d", c, idx++, 0x9E660338u);
    TRY(a64_fmov_d_from_x(c, A64_D31, A64_XZR));
    expect_word("fmov d31,xzr", c, idx++, 0x9E6703FFu);
    TRY(a64_fmov_x_from_d(c, A64_XZR, A64_D31));
    expect_word("fmov xzr,d31", c, idx++, 0x9E6603FFu);
    TRY(a64_scvtf_d(c, A64_D26, A64_X27));
    expect_word("scvtf", c, idx++, 0x9E62037Au);
    TRY(a64_ucvtf_d(c, A64_D28, A64_X29));
    expect_word("ucvtf", c, idx++, 0x9E6303BCu);
    TRY(a64_fcvtzs_x(c, A64_X0, A64_D1));
    expect_word("fcvtzs", c, idx++, 0x9E780020u);
    TRY(a64_fcvtzu_x(c, A64_X2, A64_D3));
    expect_word("fcvtzu", c, idx++, 0x9E790062u);
    TRY(a64_fcvt_d_from_s(c, A64_D4, A64_S5));
    expect_word("fcvt d,s", c, idx++, 0x1E22C0A4u);
    TRY(a64_fcvt_s_from_d(c, A64_S6, A64_D7));
    expect_word("fcvt s,d", c, idx++, 0x1E6240E6u);
    TRY(a64_ldr_d_imm(c, A64_D0, A64_SP, 16u));
    expect_word("ldr d", c, idx++, 0xFD400BE0u);
    TRY(a64_str_d_imm(c, A64_D1, A64_X2, 24u));
    expect_word("str d", c, idx++, 0xFD000C41u);
    TRY(a64_ldur_d(c, A64_D3, A64_X4, -8));
    expect_word("ldur d", c, idx++, 0xFC5F8083u);
    TRY(a64_stur_d(c, A64_D5, A64_X6, 8));
    expect_word("stur d", c, idx++, 0xFC0080C5u);
    TRY(a64_ldur_d(c, A64_D0, A64_X0, -1));
    expect_word("ldur d -1", c, idx++, 0xFC5FF000u);
    TRY(a64_stur_d(c, A64_D31, A64_X30, 255));
    expect_word("stur d 255", c, idx++, 0xFC0FF3DFu);

    /* Memory. */
    TRY(a64_ldr_imm(c, A64_X0, A64_X1, 8u));
    expect_word("ldr imm", c, idx++, 0xF9400420u);
    TRY(a64_str_imm(c, A64_X0, A64_X1, 8u));
    expect_word("str imm", c, idx++, 0xF9000420u);
    TRY(a64_ldrsw_imm(c, A64_X0, A64_X1, 4u));
    expect_word("ldrsw imm", c, idx++, 0xB9800420u);
    TRY(a64_ldr_w_imm(c, A64_X0, A64_X1, 4u));
    expect_word("ldr w imm", c, idx++, 0xB9400420u);
    TRY(a64_str_w_imm(c, A64_X0, A64_X1, 4u));
    expect_word("str w imm", c, idx++, 0xB9000420u);
    TRY(a64_ldrb_imm(c, A64_X0, A64_X1, 1u));
    expect_word("ldrb imm", c, idx++, 0x39400420u);
    TRY(a64_strb_imm(c, A64_X0, A64_X1, 1u));
    expect_word("strb imm", c, idx++, 0x39000420u);
    TRY(a64_ldur(c, A64_X0, A64_X1, -8));
    expect_word("ldur", c, idx++, 0xF85F8020u);
    TRY(a64_stur(c, A64_X0, A64_X1, -8));
    expect_word("stur", c, idx++, 0xF81F8020u);
    TRY(a64_ldp(c, A64_X0, A64_X1, A64_SP, 16));
    expect_word("ldp", c, idx++, 0xA94107E0u);
    TRY(a64_stp(c, A64_X0, A64_X1, A64_SP, 16));
    expect_word("stp", c, idx++, 0xA90107E0u);
    TRY(a64_stp_pre(c, A64_X29, A64_X30, A64_SP, -32));
    expect_word("stp pre", c, idx++, 0xA9BE7BFDu);
    TRY(a64_ldp_post(c, A64_X29, A64_X30, A64_SP, 32));
    expect_word("ldp post", c, idx++, 0xA8C27BFDu);
    TRY(a64_stp_pre(c, A64_X0, A64_X1, A64_SP, -16));
    expect_word("stp pre 2", c, idx++, 0xA9BF07E0u);
    TRY(a64_ldp_post(c, A64_X0, A64_X1, A64_SP, 16));
    expect_word("ldp post 2", c, idx++, 0xA8C107E0u);

    /* Control flow, adrp/add/ldr placeholders. */
    A64Label placeholder = 0u;
    TRY(a64_label_new(c, &placeholder));
    TRY(a64_br(c, A64_X0));
    expect_word("br", c, idx++, 0xD61F0000u);
    TRY(a64_blr(c, A64_X0));
    expect_word("blr", c, idx++, 0xD63F0000u);
    TRY(a64_ret(c));
    expect_word("ret", c, idx++, 0xD65F03C0u);
    TRY(a64_ret_reg(c, A64_X0));
    expect_word("ret x0", c, idx++, 0xD65F0000u);
    TRY(a64_svc(c, 0u));
    expect_word("svc #0", c, idx++, 0xD4000001u);
    TRY(a64_svc(c, 1u));
    expect_word("svc #1", c, idx++, 0xD4000021u);
    TRY(a64_nop(c));
    expect_word("nop", c, idx++, 0xD503201Fu);
    TRY(a64_cbz_label(c, A64_X0, 0u));
    expect_word("cbz placeholder", c, idx++, 0xB4000000u);
    TRY(a64_cbnz_label(c, A64_X0, 0u));
    expect_word("cbnz placeholder", c, idx++, 0xB5000000u);
    TRY(a64_b_cond_label(c, A64_COND_EQ, 0u));
    expect_word("b.eq placeholder", c, idx++, 0x54000000u);
    TRY(a64_b_label(c, 0u));
    expect_word("b placeholder", c, idx++, 0x14000000u);
    TRY(a64_bl_label(c, 0u));
    expect_word("bl placeholder", c, idx++, 0x94000000u);
    TRY(a64_adrp_label(c, A64_X0, 0u));
    expect_word("adrp placeholder", c, idx++, 0x90000000u);
    TRY(a64_add_lo12_label(c, A64_X0, A64_X0, 0u));
    expect_word("add lo12 placeholder", c, idx++, 0x91000000u);
    TRY(a64_ldr_lo12_label(c, A64_X1, A64_X0, 0u));
    expect_word("ldr lo12 placeholder", c, idx++, 0xF9400001u);
    TRY(a64_str_lo12_label(c, A64_X1, A64_X0, 0u));
    expect_word("str lo12 placeholder", c, idx++, 0xF9000001u);
    TRY(a64_mov_abs_label(c, A64_X2, 0u));
    expect_word("mov_abs g0", c, idx++, 0xD2800002u);
    expect_word("mov_abs g1", c, idx++, 0xF2A00002u);
    expect_word("mov_abs g2", c, idx++, 0xF2C00002u);
    expect_word("mov_abs g3", c, idx++, 0xF2E00002u);

    /* Assembly rendering shape/determinism. */
    char *asm1 = a64_render_asm(c);
    char *asm2 = a64_render_asm(c);
    expect_true("asm non-null", asm1 != NULL && asm2 != NULL);
    if (asm1 != NULL && asm2 != NULL) {
        expect_true("asm deterministic", strcmp(asm1, asm2) == 0);
        expect_true("asm .text header", strncmp(asm1, ".text\n", 6u) == 0);
        expect_true("asm movz line", strstr(asm1, "\tmovz x0, #0x1234, lsl #16\n") != NULL);
        expect_true("asm adrp symbol line", strstr(asm1, "\tadrp x0, .L0\n") != NULL);
        expect_true("asm abs_g0 line", strstr(asm1, "#:abs_g0_nc:.L0") != NULL);
        expect_true("asm mvn line", strstr(asm1, "\tmvn x0, x1\n") != NULL);
        expect_true("asm svc line", strstr(asm1, "\tsvc #0x0\n") != NULL);
        expect_true("asm fadd line",
                    strstr(asm1, "\tfadd d0, d1, d2\n") != NULL);
        expect_true("asm fcmp zero line",
                    strstr(asm1, "\tfcmp d18, #0.0\n") != NULL);
        expect_true("asm fcsel line",
                    strstr(asm1, "\tfcsel d19, d20, d21, eq\n") != NULL);
        expect_true("asm fmov line",
                    strstr(asm1, "\tfmov d22, x23\n") != NULL);
        expect_true("asm fcvt line",
                    strstr(asm1, "\tfcvt s6, d7\n") != NULL);
        expect_true("asm ldr d line",
                    strstr(asm1, "\tldr d0, [sp, #16]\n") != NULL);
    }
    a64_asm_free(asm1);
    a64_asm_free(asm2);
    a64_code_free(c);

    /* Error paths. */
    c = a64_code_new();
    expect_rc("movz sp", a64_movz(c, A64_SP, 0u, 0u), A64_ERR_INVALID);
    expect_rc("and sp source", a64_and_imm(c, A64_X0, A64_SP, 0xffu),
              A64_ERR_INVALID);
    expect_rc("and xzr dest", a64_and_imm(c, A64_XZR, A64_X1, 0xffu),
              A64_ERR_INVALID);
    expect_rc("lsl imm 64", a64_lsl_imm(c, A64_X0, A64_X1, 64u),
              A64_ERR_RANGE);
    expect_rc("add imm lsl 8", a64_add_imm(c, A64_X0, A64_X1, 1u, 8u),
              A64_ERR_RANGE);
    expect_rc("ldr unaligned", a64_ldr_imm(c, A64_X0, A64_X1, 4u),
              A64_ERR_RANGE);
    expect_rc("ldrsw unaligned", a64_ldrsw_imm(c, A64_X0, A64_X1, 2u),
              A64_ERR_RANGE);
    expect_rc("str w range", a64_str_w_imm(c, A64_X0, A64_X1, 16384u),
              A64_ERR_RANGE);
    expect_rc("strb range", a64_strb_imm(c, A64_X0, A64_X1, 4096u),
              A64_ERR_RANGE);
    expect_rc("stur range", a64_stur(c, A64_X0, A64_X1, 256), A64_ERR_RANGE);
    expect_rc("stp unaligned", a64_stp(c, A64_X0, A64_X1, A64_SP, 4),
              A64_ERR_RANGE);
    expect_rc("cset bad cond", a64_cset(c, A64_X0, (A64Cond)99),
              A64_ERR_INVALID);
    expect_rc("fadd bad reg", a64_fadd(c, (A64DReg)32, A64_D0, A64_D0),
              A64_ERR_INVALID);
    expect_rc("fmov bad dreg", a64_fmov_d_from_x(c, (A64DReg)40, A64_X0),
              A64_ERR_INVALID);
    expect_rc("fcvt bad sreg",
              a64_fcvt_d_from_s(c, A64_D0, (A64SReg)33), A64_ERR_INVALID);
    expect_rc("fcsel bad cond",
              a64_fcsel(c, A64_D0, A64_D0, A64_D0, (A64Cond)99),
              A64_ERR_INVALID);
    expect_rc("ldr d unaligned", a64_ldr_d_imm(c, A64_D0, A64_X0, 4u),
              A64_ERR_RANGE);
    expect_rc("ldr d range", a64_ldr_d_imm(c, A64_D0, A64_X0, 32768u),
              A64_ERR_RANGE);
    expect_rc("stur d range", a64_stur_d(c, A64_D0, A64_X0, 256),
              A64_ERR_RANGE);
    expect_rc("ldur d range", a64_ldur_d(c, A64_D0, A64_X0, -257),
              A64_ERR_RANGE);
    expect_true("dreg name d31", strcmp(a64_dreg_name(A64_D31), "d31") == 0);
    expect_true("sreg name s0", strcmp(a64_sreg_name(A64_S0), "s0") == 0);
    expect_true("dreg name oob", a64_dreg_name((A64DReg)32) == NULL);
    expect_true("sreg name oob", a64_sreg_name((A64SReg)32) == NULL);
    expect_rc("and zero imm", a64_and_imm(c, A64_X0, A64_X1, 0u),
              A64_ERR_RANGE);
    expect_rc("and all-ones imm", a64_and_imm(c, A64_X0, A64_X1, UINT64_MAX),
              A64_ERR_RANGE);
    expect_rc("and unencodable imm",
              a64_and_imm(c, A64_X0, A64_X1, UINT64_C(0x123456789)),
              A64_ERR_RANGE);
    expect_rc("bad label range", a64_b_label(c, 7u), A64_ERR_BAD_LABEL);
    A64Label lab = 0u;
    TRY(a64_label_new(c, &lab));
    expect_rc("unbound offset", a64_label_offset(c, lab, NULL),
              A64_ERR_INVALID);
    size_t off = 0u;
    expect_rc("unbound offset2", a64_label_offset(c, lab, &off),
              A64_ERR_UNBOUND_LABEL);
    TRY(a64_label_bind(c, lab));
    expect_rc("double bind", a64_label_bind(c, lab), A64_ERR_BAD_LABEL);
    TRY(a64_nop(c));
    expect_rc("fixup bad offset", a64_fixup_label(c, 3u, A64_FIXUP_B26, lab, 0),
              A64_ERR_BAD_FIXUP);
    expect_rc("fixup bad label", a64_fixup_label(c, 0u, A64_FIXUP_B26, 9u, 0),
              A64_ERR_BAD_LABEL);
    expect_rc("fixup empty symbol",
              a64_fixup_symbol(c, 0u, A64_FIXUP_B26, "", 0),
              A64_ERR_INVALID);
    (void)off;
    a64_code_free(c);

    if (failures != 0) {
        fprintf(stderr, "check: %d failures\n", failures);
        return 1;
    }
    return 0;
}

/* Resolve a tiny label branch and check the patched executable bytes. */
static int check_label_resolution(void)
{
    A64Code *c = a64_code_new();
    if (c == NULL) {
        return 1;
    }
    A64Label loop = 0u;
    if (a64_label_new(c, &loop) != A64_OK ||
        a64_b_cond_label(c, A64_COND_NE, loop) != A64_OK ||
        a64_nop(c) != A64_OK ||
        a64_label_bind(c, loop) != A64_OK ||
        a64_ret(c) != A64_OK) {
        a64_code_free(c);
        fprintf(stderr, "FAIL setup label resolution\n");
        return 1;
    }
    A64ExecSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.code = c;
    spec.entry = 0u;
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = a64_emit_executable(&spec, &buf, &len);
    if (rc != A64_OK || buf == NULL) {
        fprintf(stderr, "FAIL emit_label_resolution rc=%d\n", rc);
        a64_code_free(c);
        return 1;
    }
    /* Single PT_LOAD: 64 + 56 bytes headers, text starts at offset 120. */
    const uint8_t *text = buf + 120u;
    uint32_t bcond = (uint32_t)text[0] | ((uint32_t)text[1] << 8) |
                     ((uint32_t)text[2] << 16) | ((uint32_t)text[3] << 24);
    /* pc=0, target=8 => imm19 = 2 => 0x54000041 (cond NE=1). */
    if (bcond != 0x54000041u) {
        fprintf(stderr, "FAIL resolved b.ne got 0x%08x\n", (unsigned)bcond);
        failures++;
    }
    a64_buf_free(buf);
    a64_code_free(c);
    return failures == 0 ? 0 : 1;
}

static int cmd_hello(const char *message, int writable, const char *outfile)
{
    size_t len = strlen(message);
    A64Code *c = a64_code_new();
    if (c == NULL) {
        return 1;
    }
    int rc = A64_OK;
    if (len == 0u) {
        rc = a64_movz(c, A64_X0, 0u, 0u);
        if (rc == A64_OK) rc = a64_movz(c, A64_X8, 93u, 0u);
        if (rc == A64_OK) rc = a64_svc(c, 0u);
    } else {
        rc = a64_movz(c, A64_X0, 1u, 0u);
        if (rc == A64_OK) rc = a64_adrp_add_symbol(c, A64_X1, "msg");
        if (rc == A64_OK) rc = a64_mov_imm(c, A64_X2, (uint64_t)len);
        if (rc == A64_OK) rc = a64_movz(c, A64_X8, 64u, 0u);
        if (rc == A64_OK) rc = a64_svc(c, 0u);
        if (rc == A64_OK) rc = a64_movz(c, A64_X0, 0u, 0u);
        if (rc == A64_OK) rc = a64_movz(c, A64_X8, 93u, 0u);
        if (rc == A64_OK) rc = a64_svc(c, 0u);
    }
    if (rc != A64_OK) {
        fprintf(stderr, "hello build failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    A64Symbol syms[1];
    memset(syms, 0, sizeof syms);
    syms[0].name = "msg";
    syms[0].section = A64_SEC_DATA;
    syms[0].value = 0u;
    syms[0].size = (uint64_t)len;
    syms[0].binding = A64_BIND_LOCAL;
    syms[0].type = A64_TYPE_OBJECT;

    A64ExecSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.code = c;
    spec.data = (const uint8_t *)message;
    spec.data_len = len;
    spec.symbols = syms;
    spec.symbol_count = len == 0u ? 0u : 1u;
    spec.entry = 0u;
    spec.data_writable = writable;
    uint8_t *buf = NULL;
    size_t out_len = 0u;
    rc = a64_emit_executable(&spec, &buf, &out_len);
    if (rc != A64_OK) {
        fprintf(stderr, "hello emit failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    int bad = write_file(outfile, buf, out_len);
    a64_buf_free(buf);
    a64_code_free(c);
    return bad;
}

static int cmd_compute(const char *outfile)
{
    A64Code *c = a64_code_new();
    if (c == NULL) {
        return 1;
    }
    A64Label loop = 0u;
    int rc = A64_OK;
    if (rc == A64_OK) rc = a64_label_new(c, &loop);
    if (rc == A64_OK) rc = a64_stp_pre(c, A64_X29, A64_X30, A64_SP, -16);
    if (rc == A64_OK) rc = a64_add_imm(c, A64_X29, A64_SP, 0u, 0u);
    if (rc == A64_OK) rc = a64_movz(c, A64_X0, 0u, 0u);
    if (rc == A64_OK) rc = a64_movz(c, A64_X1, 1u, 0u);
    if (rc == A64_OK) rc = a64_movz(c, A64_X2, 10u, 0u);
    if (rc == A64_OK) rc = a64_label_bind(c, loop);
    if (rc == A64_OK) rc = a64_add_reg(c, A64_X0, A64_X0, A64_X1);
    if (rc == A64_OK) rc = a64_add_imm(c, A64_X1, A64_X1, 1u, 0u);
    if (rc == A64_OK) rc = a64_cmp_reg(c, A64_X1, A64_X2);
    if (rc == A64_OK) rc = a64_b_cond_label(c, A64_COND_LE, loop);
    if (rc == A64_OK) rc = a64_sub_imm(c, A64_SP, A64_SP, 16u, 0u);
    if (rc == A64_OK) rc = a64_str_imm(c, A64_X0, A64_SP, 0u);
    if (rc == A64_OK) rc = a64_ldur(c, A64_X3, A64_SP, 0);
    if (rc == A64_OK) rc = a64_ldr_imm(c, A64_X0, A64_SP, 0u);
    if (rc == A64_OK) rc = a64_add_imm(c, A64_SP, A64_SP, 16u, 0u);
    if (rc == A64_OK) rc = a64_ldp_post(c, A64_X29, A64_X30, A64_SP, 16);
    if (rc == A64_OK) rc = a64_movz(c, A64_X8, 93u, 0u);
    if (rc == A64_OK) rc = a64_svc(c, 0u);
    if (rc != A64_OK) {
        fprintf(stderr, "compute build failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    A64ExecSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.code = c;
    spec.entry = 0u;
    uint8_t *buf = NULL;
    size_t len = 0u;
    rc = a64_emit_executable(&spec, &buf, &len);
    if (rc != A64_OK) {
        fprintf(stderr, "compute emit failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    int bad = write_file(outfile, buf, len);
    a64_buf_free(buf);
    a64_code_free(c);
    return bad;
}

/* BSS-only executable: store/load through a BSS symbol, exit 42. */
static int cmd_bss(const char *outfile)
{
    A64Code *c = a64_code_new();
    if (c == NULL) {
        return 1;
    }
    int rc = A64_OK;
    if (rc == A64_OK) rc = a64_adrp_add_symbol(c, A64_X1, "buf");
    if (rc == A64_OK) rc = a64_movz(c, A64_X0, 42u, 0u);
    if (rc == A64_OK) rc = a64_str_imm(c, A64_X0, A64_X1, 0u);
    if (rc == A64_OK) rc = a64_ldr_imm(c, A64_X2, A64_X1, 0u);
    if (rc == A64_OK) rc = a64_mov_reg(c, A64_X0, A64_X2);
    if (rc == A64_OK) rc = a64_movz(c, A64_X8, 93u, 0u);
    if (rc == A64_OK) rc = a64_svc(c, 0u);
    if (rc != A64_OK) {
        fprintf(stderr, "bss build failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    A64Symbol sym;
    memset(&sym, 0, sizeof sym);
    sym.name = "buf";
    sym.section = A64_SEC_BSS;
    sym.value = 0u;
    sym.size = 8u;
    sym.binding = A64_BIND_LOCAL;
    sym.type = A64_TYPE_OBJECT;
    A64ExecSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.code = c;
    spec.bss_size = 16u;
    spec.symbols = &sym;
    spec.symbol_count = 1u;
    spec.entry = 0u;
    uint8_t *buf = NULL;
    size_t len = 0u;
    rc = a64_emit_executable(&spec, &buf, &len);
    if (rc != A64_OK) {
        fprintf(stderr, "bss emit failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    int bad = write_file(outfile, buf, len);
    a64_buf_free(buf);
    a64_code_free(c);
    return bad;
}

/* Scalar FP executable: (9.0 / 2.0) truncated toward zero, exit status 4. */
static int cmd_fp(const char *outfile)
{
    A64Code *c = a64_code_new();
    if (c == NULL) {
        return 1;
    }
    int rc = A64_OK;
    A64Label lt = 0u;
    if (rc == A64_OK) rc = a64_label_new(c, &lt);
    if (rc == A64_OK) rc = a64_mov_imm(c, A64_X0, UINT64_C(0x4022000000000000));
    if (rc == A64_OK) rc = a64_fmov_d_from_x(c, A64_D0, A64_X0);
    if (rc == A64_OK) rc = a64_mov_imm(c, A64_X1, UINT64_C(0x4000000000000000));
    if (rc == A64_OK) rc = a64_fmov_d_from_x(c, A64_D1, A64_X1);
    if (rc == A64_OK) rc = a64_fdiv(c, A64_D0, A64_D0, A64_D1);
    /* 4.5 -> 4; 4.0 < 4.5, so the branch is taken and the nops are skipped. */
    if (rc == A64_OK) rc = a64_fcvtzs_x(c, A64_X2, A64_D0);
    if (rc == A64_OK) rc = a64_scvtf_d(c, A64_D2, A64_X2);
    if (rc == A64_OK) rc = a64_fcmp(c, A64_D2, A64_D0);
    if (rc == A64_OK) rc = a64_b_cond_label(c, A64_COND_MI, lt);
    if (rc == A64_OK) rc = a64_movz(c, A64_X2, 0u, 0u);
    if (rc == A64_OK) rc = a64_label_bind(c, lt);
    if (rc == A64_OK) rc = a64_add_imm(c, A64_X0, A64_X2, 0u, 0u);
    if (rc == A64_OK) rc = a64_movz(c, A64_X8, 93u, 0u);
    if (rc == A64_OK) rc = a64_svc(c, 0u);
    if (rc != A64_OK) {
        fprintf(stderr, "fp build failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    A64ExecSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.code = c;
    spec.entry = 0u;
    uint8_t *buf = NULL;
    size_t len = 0u;
    rc = a64_emit_executable(&spec, &buf, &len);
    if (rc != A64_OK) {
        fprintf(stderr, "fp emit failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    int bad = write_file(outfile, buf, len);
    a64_buf_free(buf);
    a64_code_free(c);
    return bad;
}

/* Comprehensive sample used for object/assembly cross-checks. */
static int check_emitters(void)
{
    uint8_t *buf = NULL;
    size_t len = 0u;
    A64Code *c = a64_code_new();
    if (c == NULL) {
        return 1;
    }
    A64Label lab = 0u;
    TRY(a64_label_new(c, &lab));
    TRY(a64_nop(c));
    TRY(a64_label_bind(c, lab));
    TRY(a64_b_label(c, lab));

    A64ObjectSpec ospec;
    memset(&ospec, 0, sizeof ospec);
    ospec.code = c;
    expect_rc("object ok", a64_emit_object(&ospec, &buf, &len), A64_OK);
    a64_buf_free(buf);
    buf = NULL;

    A64Symbol badsym;
    memset(&badsym, 0, sizeof badsym);
    badsym.name = "x";
    badsym.section = A64_SEC_TEXT;
    badsym.value = 1000u;
    badsym.binding = A64_BIND_GLOBAL;
    badsym.type = A64_TYPE_FUNC;
    ospec.symbols = &badsym;
    ospec.symbol_count = 1u;
    expect_rc("object bad symbol range", a64_emit_object(&ospec, &buf, &len),
              A64_ERR_BAD_SYMBOL);

    A64Symbol dup[2];
    memset(dup, 0, sizeof dup);
    for (unsigned i = 0u; i < 2u; i++) {
        dup[i].name = "dup";
        dup[i].section = A64_SEC_ABS;
        dup[i].value = (uint64_t)i;
        dup[i].binding = A64_BIND_GLOBAL;
        dup[i].type = A64_TYPE_NOTYPE;
    }
    ospec.symbols = dup;
    ospec.symbol_count = 2u;
    expect_rc("object duplicate symbol", a64_emit_object(&ospec, &buf, &len),
              A64_ERR_BAD_SYMBOL);

    A64ExecSpec espec;
    memset(&espec, 0, sizeof espec);
    espec.code = c;
    espec.entry = 2u;
    expect_rc("exec unaligned entry", a64_emit_executable(&espec, &buf, &len),
              A64_ERR_INVALID);

    A64Code *c2 = a64_code_new();
    if (c2 == NULL) {
        a64_code_free(c);
        return 1;
    }
    TRY(a64_nop(c2));
    TRY(a64_b_symbol(c2, "missing"));
    memset(&ospec, 0, sizeof ospec);
    ospec.code = c2;
    expect_rc("object missing symbol", a64_emit_object(&ospec, &buf, &len),
              A64_ERR_BAD_SYMBOL);
    memset(&espec, 0, sizeof espec);
    espec.code = c2;
    expect_rc("exec missing symbol", a64_emit_executable(&espec, &buf, &len),
              A64_ERR_BAD_SYMBOL);
    a64_code_free(c2);

    A64Code *c3 = a64_code_new();
    if (c3 == NULL) {
        a64_code_free(c);
        return 1;
    }
    A64Label unbound = 0u;
    TRY(a64_label_new(c3, &unbound));
    TRY(a64_b_label(c3, unbound));
    memset(&ospec, 0, sizeof ospec);
    ospec.code = c3;
    expect_rc("object unbound label", a64_emit_object(&ospec, &buf, &len),
              A64_ERR_UNBOUND_LABEL);
    memset(&espec, 0, sizeof espec);
    espec.code = c3;
    expect_rc("exec unbound label", a64_emit_executable(&espec, &buf, &len),
              A64_ERR_UNBOUND_LABEL);
    a64_code_free(c3);

    A64Code *c4 = a64_code_new();
    if (c4 == NULL) {
        a64_code_free(c);
        return 1;
    }
    A64Label far = 0u;
    TRY(a64_label_new(c4, &far));
    TRY(a64_nop(c4));
    TRY(a64_label_bind(c4, far));
    TRY(a64_fixup_label(c4, 0u, A64_FIXUP_B26, far, INT64_C(1) << 30));
    memset(&ospec, 0, sizeof ospec);
    ospec.code = c4;
    expect_rc("object branch range", a64_emit_object(&ospec, &buf, &len),
              A64_ERR_RANGE);
    a64_code_free(c4);

    a64_code_free(c);
    return failures == 0 ? 0 : 1;
}

static int build_sample_code(A64Code *c)
{
    A64Label loop = A64_NO_LABEL;
    A64Label end = A64_NO_LABEL;
    TRY(a64_label_new(c, &loop));
    TRY(a64_label_new(c, &end));

    TRY(a64_movz(c, A64_X0, 0x1234u, 16u));
    TRY(a64_movk(c, A64_X0, 0xabcd, 0u));
    TRY(a64_movn(c, A64_X1, 0x55u, 0u));
    TRY(a64_mov_reg(c, A64_X2, A64_X0));
    TRY(a64_mov_imm(c, A64_X3, UINT64_C(0x123456789abcdef0)));
    TRY(a64_add_reg(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_add_shifted(c, A64_X0, A64_X1, A64_X2, A64_SHIFT_LSL, 3u));
    TRY(a64_add_imm(c, A64_X4, A64_SP, 16u, 0u));
    TRY(a64_add_imm(c, A64_X4, A64_SP, 1u, 12u));
    TRY(a64_sub_reg(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_sub_shifted(c, A64_X0, A64_X1, A64_X2, A64_SHIFT_ASR, 4u));
    TRY(a64_sub_imm(c, A64_X4, A64_SP, 16u, 0u));
    TRY(a64_neg(c, A64_X5, A64_X1));
    TRY(a64_and_reg(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_orr_reg(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_eor_reg(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_and_imm(c, A64_X0, A64_X1, UINT64_C(0xff)));
    TRY(a64_orr_imm(c, A64_X0, A64_X1, UINT64_C(0xff)));
    TRY(a64_eor_imm(c, A64_X0, A64_X1, UINT64_C(0xf0f0f0f0f0f0f0f0)));
    TRY(a64_not(c, A64_X6, A64_X1));
    TRY(a64_lsl_imm(c, A64_X0, A64_X1, 3u));
    TRY(a64_lsr_imm(c, A64_X0, A64_X1, 3u));
    TRY(a64_asr_imm(c, A64_X0, A64_X1, 3u));
    TRY(a64_lsl_reg(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_lsr_reg(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_asr_reg(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_mul(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_sdiv(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_udiv(c, A64_X0, A64_X1, A64_X2));
    TRY(a64_cmp_reg(c, A64_X0, A64_X1));
    TRY(a64_cmp_imm(c, A64_X0, 1u, 0u));
    TRY(a64_cmp_imm(c, A64_X0, 1u, 12u));
    TRY(a64_cset(c, A64_X0, A64_COND_EQ));
    TRY(a64_ldr_imm(c, A64_X0, A64_X1, 8u));
    TRY(a64_str_imm(c, A64_X0, A64_X1, 8u));
    TRY(a64_ldur(c, A64_X0, A64_X1, -8));
    TRY(a64_stur(c, A64_X0, A64_X1, -8));
    TRY(a64_ldp(c, A64_X0, A64_X1, A64_SP, 16));
    TRY(a64_stp(c, A64_X0, A64_X1, A64_SP, 16));
    TRY(a64_ldp_post(c, A64_X29, A64_X30, A64_SP, 32));
    TRY(a64_stp_pre(c, A64_X29, A64_X30, A64_SP, -32));
    TRY(a64_adrp_add_symbol(c, A64_X0, "msg"));
    TRY(a64_adrp_add_label(c, A64_X0, loop));
    TRY(a64_ldr_lo12_symbol(c, A64_X1, A64_X0, "msg"));
    TRY(a64_str_lo12_symbol(c, A64_X1, A64_X0, "msg"));
    TRY(a64_ldr_lo12_label(c, A64_X2, A64_X0, loop));
    TRY(a64_str_lo12_label(c, A64_X2, A64_X0, loop));
    TRY(a64_mov_abs_symbol(c, A64_X7, "msg"));
    TRY(a64_mov_abs_label(c, A64_X9, loop));
    TRY(a64_fadd(c, A64_D0, A64_D1, A64_D2));
    TRY(a64_fsub(c, A64_D1, A64_D2, A64_D3));
    TRY(a64_fmul(c, A64_D2, A64_D3, A64_D4));
    TRY(a64_fdiv(c, A64_D3, A64_D4, A64_D5));
    TRY(a64_fneg(c, A64_D4, A64_D5));
    TRY(a64_fcmp(c, A64_D5, A64_D6));
    TRY(a64_fcmp_zero(c, A64_D6));
    TRY(a64_fcsel(c, A64_D7, A64_D8, A64_D9, A64_COND_GE));
    TRY(a64_fmov_d_from_x(c, A64_D10, A64_X11));
    TRY(a64_fmov_x_from_d(c, A64_X12, A64_D13));
    TRY(a64_scvtf_d(c, A64_D14, A64_X15));
    TRY(a64_ucvtf_d(c, A64_D16, A64_X17));
    TRY(a64_fcvtzs_x(c, A64_X18, A64_D19));
    TRY(a64_fcvtzu_x(c, A64_X20, A64_D21));
    TRY(a64_fcvt_d_from_s(c, A64_D22, A64_S23));
    TRY(a64_fcvt_s_from_d(c, A64_S24, A64_D25));
    TRY(a64_ldr_d_imm(c, A64_D26, A64_X27, 16u));
    TRY(a64_str_d_imm(c, A64_D28, A64_X29, 24u));
    TRY(a64_ldur_d(c, A64_D30, A64_SP, -8));
    TRY(a64_stur_d(c, A64_D31, A64_X0, 8));
    TRY(a64_b_label(c, end));
    TRY(a64_bl_symbol(c, "ext_func"));
    TRY(a64_b_cond_label(c, A64_COND_EQ, loop));
    TRY(a64_b_cond_symbol(c, A64_COND_NE, "ext_func"));
    TRY(a64_cbz_label(c, A64_X0, loop));
    TRY(a64_cbnz_symbol(c, A64_X0, "ext_func"));
    TRY(a64_br(c, A64_X0));
    TRY(a64_blr(c, A64_X1));
    TRY(a64_ret(c));
    TRY(a64_ret_reg(c, A64_X0));
    TRY(a64_svc(c, 0u));
    TRY(a64_nop(c));
    TRY(a64_label_bind(c, loop));
    TRY(a64_nop(c));
    TRY(a64_label_bind(c, end));
    TRY(a64_nop(c));
    return 0;
}

static int cmd_sample(const char *objfile, const char *asmfile)
{
    static const uint8_t data[16] = {
        'a', 'r', 'm', '6', '4', ' ', 'h', 'i',
        '\n', 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    A64Code *c = a64_code_new();
    if (c == NULL) {
        return 1;
    }
    if (build_sample_code(c) != 0) {
        a64_code_free(c);
        return 1;
    }
    size_t code_len = a64_code_size(c);
    A64Symbol syms[5];
    memset(syms, 0, sizeof syms);
    syms[0].name = "_start";
    syms[0].section = A64_SEC_TEXT;
    syms[0].value = 0u;
    syms[0].size = (uint64_t)code_len;
    syms[0].binding = A64_BIND_GLOBAL;
    syms[0].type = A64_TYPE_FUNC;
    syms[1].name = "msg";
    syms[1].section = A64_SEC_DATA;
    syms[1].value = 0u;
    syms[1].size = 9u;
    syms[1].binding = A64_BIND_LOCAL;
    syms[1].type = A64_TYPE_OBJECT;
    syms[2].name = "bss_buf";
    syms[2].section = A64_SEC_BSS;
    syms[2].value = 0u;
    syms[2].size = 16u;
    syms[2].binding = A64_BIND_LOCAL;
    syms[2].type = A64_TYPE_OBJECT;
    syms[3].name = "global_data";
    syms[3].section = A64_SEC_DATA;
    syms[3].value = 8u;
    syms[3].size = 4u;
    syms[3].binding = A64_BIND_GLOBAL;
    syms[3].type = A64_TYPE_OBJECT;
    syms[4].name = "ext_func";
    syms[4].section = A64_SEC_UNDEF;
    syms[4].value = 0u;
    syms[4].size = 0u;
    syms[4].binding = A64_BIND_GLOBAL;
    syms[4].type = A64_TYPE_NOTYPE;

    A64ObjectSpec spec;
    memset(&spec, 0, sizeof spec);
    spec.code = c;
    spec.data = data;
    spec.data_len = sizeof data;
    spec.bss_size = 32u;
    spec.symbols = syms;
    spec.symbol_count = 5u;
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = a64_emit_object(&spec, &buf, &len);
    if (rc != A64_OK) {
        fprintf(stderr, "sample emit_object failed: %d\n", rc);
        a64_code_free(c);
        return 1;
    }
    char *text = a64_render_asm(c);
    if (text == NULL) {
        fprintf(stderr, "sample render_asm failed\n");
        a64_buf_free(buf);
        a64_code_free(c);
        return 1;
    }
    int bad = write_file(objfile, buf, len);
    if (!bad) {
        bad = write_file(asmfile, text, strlen(text));
    }
    a64_asm_free(text);
    a64_buf_free(buf);
    a64_code_free(c);
    return bad;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <command> ...\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "check") == 0) {
        if (check_encodings() != 0) {
            return 1;
        }
        if (check_label_resolution() != 0) {
            return 1;
        }
        if (check_emitters() != 0) {
            return 1;
        }
        printf("arm64 internal checks: OK\n");
        return 0;
    }
    if (strcmp(argv[1], "hello") == 0 && argc == 4) {
        return cmd_hello(argv[2], 0, argv[3]);
    }
    if (strcmp(argv[1], "hello_writable") == 0 && argc == 4) {
        return cmd_hello(argv[2], 1, argv[3]);
    }
    if (strcmp(argv[1], "compute") == 0 && argc == 3) {
        return cmd_compute(argv[2]);
    }
    if (strcmp(argv[1], "bss") == 0 && argc == 3) {
        return cmd_bss(argv[2]);
    }
    if (strcmp(argv[1], "fp") == 0 && argc == 3) {
        return cmd_fp(argv[2]);
    }
    if (strcmp(argv[1], "sample") == 0 && argc == 4) {
        return cmd_sample(argv[2], argv[3]);
    }
    fprintf(stderr, "bad command/args\n");
    return 2;
}
