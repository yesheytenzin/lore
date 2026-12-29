/*
 * x86_64_harness.c — C driver and self-tests for src/backend/x86_64.c.
 *
 * Modes:
 *   selftest
 *   emit-canon <asm-out> <obj-out>
 *   emit-all <asm-out> <obj-out>
 *   emit-reloc32 <obj-out>
 *   jit
 */
#include "backend/x86_64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define TRY(expr)                                                          \
    do {                                                                   \
        int try_rc_ = (expr);                                              \
        if (try_rc_ != X64_OK) {                                           \
            return try_rc_;                                                \
        }                                                                  \
    } while (0)

#define CHECK(expr)                                                        \
    do {                                                                   \
        int check_rc_ = (expr);                                            \
        if (check_rc_ != X64_OK) {                                         \
            fprintf(stderr, "%s:%d: %s -> %d\n", __FILE__, __LINE__,       \
                    #expr, check_rc_);                                     \
            return 1;                                                      \
        }                                                                  \
    } while (0)

static int write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        perror(path);
        return 1;
    }
    if (len > 0u && fwrite(data, 1u, len, f) != len) {
        perror(path);
        (void)fclose(f);
        return 1;
    }
    if (fclose(f) != 0) {
        perror(path);
        return 1;
    }
    return 0;
}

static int emit_to_files(X64Module *m, const char *asm_path,
                         const char *obj_path)
{
    char *text = NULL;
    size_t text_len = 0;
    CHECK(x64_emit_asm(m, &text, &text_len));
    int rc = write_file(asm_path, text, text_len);
    x64_free(text);
    if (rc != 0) {
        return rc;
    }
    uint8_t *obj = NULL;
    size_t obj_len = 0;
    CHECK(x64_emit_object(m, &obj, &obj_len));
    rc = write_file(obj_path, obj, obj_len);
    x64_free(obj);
    return rc;
}

static int define_func_to_here(X64Module *m, const char *name, size_t start,
                               X64SymBinding binding)
{
    size_t end = x64_text_offset(m);
    return x64_define_func(m, name, (uint64_t)start,
                           (uint64_t)(end - start), binding);
}

static int add_i64_le(X64Module *m, X64Section sec, int64_t v, size_t align,
                      int64_t *out_off)
{
    uint8_t bytes[8];
    uint64_t u = (uint64_t)v;
    for (unsigned i = 0; i < 8u; i++) {
        bytes[i] = (uint8_t)((u >> (8u * i)) & 0xffu);
    }
    int64_t off = x64_add_data(m, sec, bytes, sizeof bytes, align);
    if (off < 0) {
        return (int)off;
    }
    *out_off = off;
    return X64_OK;
}

/* ------------------------------------------------------------------ */
/* selftest: known instruction bytes and API error handling            */
/* ------------------------------------------------------------------ */

static int run_selftest(void)
{
    X64Module *m = x64_module_new();
    if (m == NULL) {
        fprintf(stderr, "module_new failed\n");
        return 1;
    }
    CHECK(x64_mov_rr(m, 64, X64_RAX, X64_RDI));
    CHECK(x64_mov_ri(m, 32, X64_RAX, 1));
    CHECK(x64_xor_rr(m, 32, X64_RAX, X64_RAX));
    CHECK(x64_add_ri(m, 64, X64_RAX, 3));
    CHECK(x64_push_r(m, X64_RBP));
    CHECK(x64_pop_r(m, X64_RBP));
    CHECK(x64_ret(m));
    CHECK(x64_syscall(m));
    static const uint8_t expected[] = {
        0x48, 0x89, 0xf8,
        0xb8, 0x01, 0x00, 0x00, 0x00,
        0x31, 0xc0,
        0x48, 0x83, 0xc0, 0x03,
        0x55,
        0x5d,
        0xc3,
        0x0f, 0x05
    };
    size_t text_len = 0;
    const uint8_t *text = x64_section_data(m, X64_SEC_TEXT, &text_len);
    if (text_len != sizeof expected || text == NULL ||
        memcmp(text, expected, sizeof expected) != 0) {
        fprintf(stderr, "known-byte selftest failed (len %zu)\n", text_len);
        x64_module_free(m);
        return 1;
    }

    /* Error paths. */
    if (x64_mov_rr(NULL, 64, X64_RAX, X64_RCX) != X64_ERR_INVALID) {
        fprintf(stderr, "expected invalid on NULL module\n");
        x64_module_free(m);
        return 1;
    }
    if (x64_mov_rr(m, 24, X64_RAX, X64_RCX) != X64_ERR_INVALID) {
        fprintf(stderr, "expected invalid width\n");
        x64_module_free(m);
        return 1;
    }
    if (x64_mov_ri(m, 8, X64_RAX, 300) != X64_ERR_RANGE) {
        fprintf(stderr, "expected range error for imm8\n");
        x64_module_free(m);
        return 1;
    }
    if (x64_add_ri(m, 64, X64_RAX, (int64_t)1 << 40) != X64_ERR_RANGE) {
        fprintf(stderr, "expected range error for imm64 alu\n");
        x64_module_free(m);
        return 1;
    }
    X64Mem bad = x64_mem_sib(X64_RDI, X64_RSP, 1u, 0);
    if (x64_mov_rm(m, 64, X64_RAX, bad) != X64_ERR_INVALID) {
        fprintf(stderr, "expected invalid index rsp\n");
        x64_module_free(m);
        return 1;
    }
    if (x64_add_data(m, X64_SEC_TEXT, "x", 1u, 1u) != X64_ERR_INVALID) {
        fprintf(stderr, "expected invalid add_data text\n");
        x64_module_free(m);
        return 1;
    }
    if (x64_add_data(m, X64_SEC_DATA, NULL, 1u, 1u) != X64_ERR_INVALID) {
        fprintf(stderr, "expected invalid null data\n");
        x64_module_free(m);
        return 1;
    }
    if (x64_add_data_reloc(m, "foo", 0, 2u) != X64_ERR_INVALID) {
        fprintf(stderr, "expected invalid reloc width\n");
        x64_module_free(m);
        return 1;
    }
    if (x64_define_symbol(m, "dup", X64_SEC_TEXT, 0, 0, X64_SYM_FUNC,
                          X64_BIND_GLOBAL) != X64_OK) {
        fprintf(stderr, "first define failed\n");
        x64_module_free(m);
        return 1;
    }
    if (x64_define_symbol(m, "dup", X64_SEC_TEXT, 0, 0, X64_SYM_FUNC,
                          X64_BIND_GLOBAL) != X64_ERR_DUPLICATE) {
        fprintf(stderr, "expected duplicate symbol error\n");
        x64_module_free(m);
        return 1;
    }
    x64_module_free(m);

    X64Module *u = x64_module_new();
    if (u == NULL) {
        fprintf(stderr, "module_new failed\n");
        return 1;
    }
    int lab = x64_label_new(u, "unbound");
    if (lab < 0) {
        fprintf(stderr, "label_new failed\n");
        x64_module_free(u);
        return 1;
    }
    CHECK(x64_jmp(u, lab));
    if (x64_finalize(u) != X64_ERR_UNBOUND_LABEL) {
        fprintf(stderr, "expected unbound label error\n");
        x64_module_free(u);
        return 1;
    }
    x64_module_free(u);

    printf("SELFTEST OK\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* canonical straight-line encoding probe                             */
/* ------------------------------------------------------------------ */

static int build_canon(X64Module *m)
{
    size_t start = x64_text_offset(m);
    TRY(x64_mov_rr(m, 64, X64_RAX, X64_RDI));
    TRY(x64_mov_rr(m, 64, X64_R8, X64_R9));
    TRY(x64_mov_rr(m, 32, X64_RCX, X64_RDX));
    TRY(x64_mov_rr(m, 16, X64_RSI, X64_RDI));
    TRY(x64_mov_rr(m, 8, X64_RSP, X64_RSI));
    TRY(x64_mov_rr(m, 8, X64_R8, X64_R15));
    TRY(x64_mov_ri(m, 8, X64_RSI, 0x7f));
    TRY(x64_mov_ri(m, 16, X64_RDX, 0xabcd));
    TRY(x64_mov_ri(m, 32, X64_RCX, 0x12345678));
    TRY(x64_mov_ri(m, 64, X64_R10, (int64_t)INT64_C(0x123456789abcdef0)));
    TRY(x64_mov_rm(m, 64, X64_RAX, x64_mem(X64_RBP, -16)));
    TRY(x64_mov_rm(m, 64, X64_RCX,
                   x64_mem_sib(X64_R12, X64_R13, 8u, 0x20)));
    TRY(x64_mov_rm(m, 32, X64_RDX, x64_mem(X64_RSP, 0)));
    TRY(x64_mov_rm(m, 8, X64_R9, x64_mem_sib(X64_RDI, X64_RSI, 1u, 0)));
    TRY(x64_mov_rm(m, 64, X64_R11, x64_mem_abs(0x12345678)));
    TRY(x64_mov_mr(m, 64, x64_mem(X64_RBP, -8), X64_RSI));
    TRY(x64_mov_mr(m, 16, x64_mem(X64_R12, 0), X64_R11));
    TRY(x64_mov_mr(m, 8, x64_mem(X64_R13, 4), X64_R10));
    TRY(x64_mov_mi(m, 64, x64_mem(X64_R12, 16), 0x12345678));
    TRY(x64_mov_mi(m, 32, x64_mem(X64_RSI, 0), 0x7f));
    TRY(x64_mov_mi(m, 16, x64_mem(X64_RDI, 0), 0x1234));
    TRY(x64_mov_mi(m, 8, x64_mem(X64_RAX, 0), 0x7f));
    TRY(x64_lea(m, 64, X64_RDX, x64_mem_sib(X64_R8, X64_R9, 4u, -8)));
    TRY(x64_lea(m, 32, X64_RCX, x64_mem(X64_RSP, 16)));
    TRY(x64_lea(m, 64, X64_RDX, x64_mem_sib(X64_REG_NONE, X64_RAX, 4u, 4)));

    TRY(x64_add_rr(m, 64, X64_RCX, X64_RDX));
    TRY(x64_add_ri(m, 64, X64_RCX, 0x12345678));
    TRY(x64_add_ri(m, 64, X64_RCX, -5));
    TRY(x64_add_rm(m, 64, X64_RCX, x64_mem(X64_RBP, 8)));
    TRY(x64_add_mr(m, 64, x64_mem(X64_RBP, 8), X64_RCX));
    TRY(x64_sub_rr(m, 32, X64_R8, X64_R9));
    TRY(x64_sub_ri(m, 16, X64_RDX, 7));
    TRY(x64_sub_rm(m, 64, X64_RDX, x64_mem(X64_R12, 0)));
    TRY(x64_sub_mr(m, 8, x64_mem(X64_RDI, 1), X64_RSI));
    TRY(x64_xor_rr(m, 32, X64_R8, X64_R9));
    TRY(x64_xor_ri(m, 32, X64_R10, 0x55));
    TRY(x64_xor_rm(m, 64, X64_RDX, x64_mem(X64_R13, 8)));
    TRY(x64_xor_mr(m, 16, x64_mem(X64_RAX, 2), X64_RCX));
    TRY(x64_and_rr(m, 64, X64_RDX, X64_RSI));
    TRY(x64_and_ri(m, 8, X64_RDI, 0x0f));
    TRY(x64_and_rm(m, 32, X64_RCX, x64_mem(X64_RBP, -4)));
    TRY(x64_and_mr(m, 64, x64_mem(X64_RSI, 8), X64_RDX));
    TRY(x64_or_rr(m, 64, X64_RDX, X64_RSI));
    TRY(x64_or_ri(m, 64, X64_RDX, 0x40000000));
    TRY(x64_or_rm(m, 8, X64_R8, x64_mem(X64_RDI, 0)));
    TRY(x64_or_mr(m, 32, x64_mem(X64_R12, 4), X64_R9));
    TRY(x64_cmp_rr(m, 64, X64_RDX, X64_RSI));
    TRY(x64_cmp_ri(m, 64, X64_RDX, 1000));
    TRY(x64_cmp_rm(m, 64, X64_RDX, x64_mem(X64_RSP, 8)));
    TRY(x64_cmp_mr(m, 64, x64_mem(X64_RSP, 8), X64_RDX));
    TRY(x64_test_rr(m, 64, X64_RDX, X64_RSI));
    TRY(x64_test_ri(m, 64, X64_RDX, 0x12345678));
    TRY(x64_test_rm(m, 64, X64_RDX, x64_mem(X64_RBP, 0)));
    TRY(x64_test_mr(m, 64, x64_mem(X64_RBP, 0), X64_RDX));
    TRY(x64_test_mi(m, 64, x64_mem(X64_RBP, 0), 0x1234));

    TRY(x64_imul_rr(m, 64, X64_RDX, X64_RSI));
    TRY(x64_imul_rm(m, 64, X64_R8, x64_mem(X64_R9, 8)));
    TRY(x64_imul_rri(m, 64, X64_RDX, X64_RSI, -3));
    TRY(x64_imul_rri(m, 64, X64_RDX, X64_RSI, 1000));
    TRY(x64_imul_rri(m, 32, X64_R8, X64_R9, 7));
    TRY(x64_imul_rmi(m, 64, X64_R10, x64_mem(X64_RBP, 16), -123));
    TRY(x64_imul_r(m, 64, X64_RDX));
    TRY(x64_imul_m(m, 64, x64_mem(X64_RBP, 0)));
    TRY(x64_idiv_r(m, 64, X64_RCX));
    TRY(x64_idiv_m(m, 64, x64_mem(X64_R12, 0)));
    TRY(x64_idiv_r(m, 32, X64_R8));
    TRY(x64_idiv_r(m, 8, X64_RDX));
    TRY(x64_neg_r(m, 64, X64_R8));
    TRY(x64_neg_m(m, 64, x64_mem(X64_R12, 0)));
    TRY(x64_not_r(m, 32, X64_RCX));
    TRY(x64_not_m(m, 8, x64_mem(X64_RDI, 0)));
    TRY(x64_cqo(m));
    TRY(x64_cdq(m));
    TRY(x64_setcc_r(m, X64_CC_E, X64_R9));
    TRY(x64_setcc_r(m, X64_CC_NE, X64_RSI));
    TRY(x64_setcc_r(m, X64_CC_G, X64_R8));
    TRY(x64_setcc_m(m, X64_CC_LE, x64_mem(X64_R13, 0)));

    TRY(x64_shl_ri(m, 64, X64_RDX, 1));
    TRY(x64_shl_ri(m, 64, X64_RDX, 3));
    TRY(x64_shl_ri(m, 8, X64_RSI, 2));
    TRY(x64_shl_mi(m, 64, x64_mem(X64_R12, 0), 5));
    TRY(x64_shl_r_cl(m, 64, X64_RDX));
    TRY(x64_shl_m_cl(m, 32, x64_mem(X64_RBP, 0)));
    TRY(x64_shr_ri(m, 64, X64_RDX, 1));
    TRY(x64_shr_ri(m, 16, X64_R10, 9));
    TRY(x64_shr_mi(m, 8, x64_mem(X64_RDI, 0), 3));
    TRY(x64_shr_r_cl(m, 32, X64_R9));
    TRY(x64_shr_m_cl(m, 64, x64_mem(X64_R12, 0)));

    TRY(x64_push_r(m, X64_RBP));
    TRY(x64_push_r(m, X64_R12));
    TRY(x64_pop_r(m, X64_R13));
    TRY(x64_pop_r(m, X64_RBX));
    TRY(x64_push_m(m, x64_mem(X64_RBP, -8)));
    TRY(x64_pop_m(m, x64_mem(X64_RSP, 8)));
    TRY(x64_jmp_r(m, X64_RAX));
    TRY(x64_jmp_m(m, x64_mem(X64_R12, 0)));
    TRY(x64_call_r(m, X64_R11));
    TRY(x64_call_m(m, x64_mem(X64_RBP, 8)));
    TRY(x64_nop(m));

    TRY(x64_addsd_rr(m, X64_XMM0, X64_XMM1));
    TRY(x64_addsd_rm(m, X64_XMM8, x64_mem(X64_R12, 8)));
    TRY(x64_subsd_rr(m, X64_XMM2, X64_XMM9));
    TRY(x64_subsd_rm(m, X64_XMM10, x64_mem(X64_RBP, 0)));
    TRY(x64_mulsd_rr(m, X64_XMM3, X64_XMM4));
    TRY(x64_mulsd_rm(m, X64_XMM11, x64_mem(X64_R13, 16)));
    TRY(x64_divsd_rr(m, X64_XMM5, X64_XMM6));
    TRY(x64_divsd_rm(m, X64_XMM12, x64_mem(X64_RSP, 0)));
    TRY(x64_ucomisd_rr(m, X64_XMM2, X64_XMM9));
    TRY(x64_ucomisd_rm(m, X64_XMM10, x64_mem(X64_RBP, 0)));
    TRY(x64_movsd_rr(m, X64_XMM3, X64_XMM4));
    TRY(x64_movsd_rm(m, X64_XMM5, x64_mem(X64_R13, 16)));
    TRY(x64_movsd_mr(m, x64_mem(X64_RSP, 8), X64_XMM11));
    TRY(x64_cvtsi2sd_r(m, X64_XMM6, X64_RDI, 64));
    TRY(x64_cvtsi2sd_r(m, X64_XMM7, X64_RSI, 32));
    TRY(x64_cvtsi2sd_m(m, X64_XMM8, x64_mem(X64_R12, 0), 64));
    TRY(x64_cvttsd2si_r(m, 64, X64_RAX, X64_XMM1));
    TRY(x64_cvttsd2si_r(m, 32, X64_R8, X64_XMM9));
    TRY(x64_cvttsd2si_m(m, 64, X64_RDX, x64_mem(X64_RBP, 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "canon", start, X64_BIND_GLOBAL));
    return X64_OK;
}

/* ------------------------------------------------------------------ */
/* Full runtime object: data, bss, relocations, ABI functions          */
/* ------------------------------------------------------------------ */

static int build_greeting_data(X64Module *m, int64_t *greeting_off,
                               int64_t *data_value_off,
                               int64_t *divisor_off)
{
    static const char greet[] = "hello from x86-64 backend\n";
    int64_t goff = x64_add_data(m, X64_SEC_RODATA, greet, sizeof greet, 1u);
    if (goff < 0) {
        return (int)goff;
    }
    *greeting_off = goff;
    TRY(x64_define_symbol(m, "greeting_text", X64_SEC_RODATA,
                          (uint64_t)goff, (uint64_t)sizeof greet,
                          X64_SYM_OBJECT, X64_BIND_LOCAL));
    int64_t dv = 0;
    TRY(add_i64_le(m, X64_SEC_DATA, INT64_C(123456789), 8u, &dv));
    *data_value_off = dv;
    TRY(x64_define_symbol(m, "data_value", X64_SEC_DATA, (uint64_t)dv, 8u,
                          X64_SYM_OBJECT, X64_BIND_GLOBAL));
    int64_t div_off = 0;
    TRY(add_i64_le(m, X64_SEC_DATA, 7, 8u, &div_off));
    *divisor_off = div_off;
    TRY(x64_define_symbol(m, "divisor", X64_SEC_DATA, (uint64_t)div_off, 8u,
                          X64_SYM_OBJECT, X64_BIND_LOCAL));
    int64_t ptr_off = x64_add_data_reloc(m, "greeting_text", 0, 8u);
    if (ptr_off < 0) {
        return (int)ptr_off;
    }
    TRY(x64_define_symbol(m, "greeting_ptr", X64_SEC_DATA,
                          (uint64_t)ptr_off, 8u, X64_SYM_OBJECT,
                          X64_BIND_GLOBAL));
    int64_t ctr_off = x64_add_bss(m, 8u, 8u);
    if (ctr_off < 0) {
        return (int)ctr_off;
    }
    TRY(x64_define_symbol(m, "counter", X64_SEC_BSS, (uint64_t)ctr_off, 8u,
                          X64_SYM_OBJECT, X64_BIND_GLOBAL));
    return X64_OK;
}

static int build_helper_and_calls(X64Module *m)
{
    int helper_label = x64_label_new(m, "local_helper_label");
    if (helper_label < 0) {
        return helper_label;
    }
    TRY(x64_label_bind(m, helper_label));
    size_t start = x64_text_offset(m);
    TRY(x64_lea(m, 64, X64_RAX,
                x64_mem_sib(X64_RDI, X64_RDI, 1u, 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "helper", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_push_r(m, X64_RBP));
    TRY(x64_mov_rr(m, 64, X64_RBP, X64_RSP));
    TRY(x64_call(m, helper_label));
    TRY(x64_add_ri(m, 64, X64_RAX, 1));
    TRY(x64_pop_r(m, X64_RBP));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "call_chain", start, X64_BIND_GLOBAL));

    TRY(x64_declare_extern(m, "extern_double", X64_SYM_FUNC));
    start = x64_text_offset(m);
    TRY(x64_push_r(m, X64_RBP));
    TRY(x64_mov_rr(m, 64, X64_RBP, X64_RSP));
    TRY(x64_call_sym(m, "extern_double"));
    TRY(x64_add_ri(m, 64, X64_RAX, 1));
    TRY(x64_pop_r(m, X64_RBP));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "extern_call", start, X64_BIND_GLOBAL));
    return X64_OK;
}

static int build_int_functions(X64Module *m)
{
    size_t start = x64_text_offset(m);
    TRY(x64_mov_rr(m, 64, X64_RAX, X64_RDI));
    TRY(x64_add_ri(m, 64, X64_RAX, 3));
    TRY(x64_imul_rr(m, 64, X64_RAX, X64_RSI));
    TRY(x64_mov_rr(m, 64, X64_RCX, X64_RDI));
    TRY(x64_xor_rr(m, 64, X64_RCX, X64_RSI));
    TRY(x64_sub_rr(m, 64, X64_RAX, X64_RCX));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "addmul", start, X64_BIND_GLOBAL));

    int l_loop = x64_label_new(m, "Lfact_loop");
    int l_done = x64_label_new(m, "Lfact_done");
    if (l_loop < 0 || l_done < 0) {
        return X64_ERR_NOMEM;
    }
    start = x64_text_offset(m);
    TRY(x64_mov_ri(m, 64, X64_RAX, 1));
    TRY(x64_cmp_ri(m, 64, X64_RDI, 1));
    TRY(x64_jcc(m, X64_CC_LE, l_done));
    TRY(x64_mov_rr(m, 64, X64_RCX, X64_RDI));
    TRY(x64_label_bind(m, l_loop));
    TRY(x64_imul_rr(m, 64, X64_RAX, X64_RCX));
    TRY(x64_sub_ri(m, 64, X64_RCX, 1));
    TRY(x64_cmp_ri(m, 64, X64_RCX, 1));
    TRY(x64_jcc(m, X64_CC_G, l_loop));
    TRY(x64_label_bind(m, l_done));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "fact", start, X64_BIND_GLOBAL));

    l_loop = x64_label_new(m, "Lsum_loop");
    l_done = x64_label_new(m, "Lsum_done");
    if (l_loop < 0 || l_done < 0) {
        return X64_ERR_NOMEM;
    }
    start = x64_text_offset(m);
    TRY(x64_xor_rr(m, 32, X64_RAX, X64_RAX));
    TRY(x64_test_rr(m, 64, X64_RDI, X64_RDI));
    TRY(x64_jcc(m, X64_CC_LE, l_done));
    TRY(x64_label_bind(m, l_loop));
    TRY(x64_add_rr(m, 64, X64_RAX, X64_RDI));
    TRY(x64_sub_ri(m, 64, X64_RDI, 1));
    TRY(x64_jcc(m, X64_CC_NE, l_loop));
    TRY(x64_label_bind(m, l_done));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "sum_to", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_xor_rr(m, 32, X64_RAX, X64_RAX));
    TRY(x64_cmp_rr(m, 64, X64_RDI, X64_RSI));
    TRY(x64_setcc_r(m, X64_CC_E, X64_RAX));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "eq", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_ri(m, 32, X64_RAX, 39));
    TRY(x64_syscall(m));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "raw_getpid", start, X64_BIND_GLOBAL));
    return X64_OK;
}

static int build_data_functions(X64Module *m)
{
    size_t start = x64_text_offset(m);
    TRY(x64_mov_rm(m, 64, X64_RAX, x64_mem_rip_sym("data_value", 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "global_read", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_rm(m, 64, X64_RAX, x64_mem_rip_sym("greeting_ptr", 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "get_greeting", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_rm(m, 64, X64_RAX, x64_mem_rip_sym("counter", 0)));
    TRY(x64_add_ri(m, 64, X64_RAX, 1));
    TRY(x64_mov_mr(m, 64, x64_mem_rip_sym("counter", 0), X64_RAX));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "bump_counter", start, X64_BIND_GLOBAL));
    return X64_OK;
}

static int build_sse_functions(X64Module *m)
{
    static const char *const names[4] = { "dadd", "dsub", "dmul", "ddiv" };
    for (int i = 0; i < 4; i++) {
        size_t start = x64_text_offset(m);
        if (i == 0) {
            TRY(x64_addsd_rr(m, X64_XMM0, X64_XMM1));
        } else if (i == 1) {
            TRY(x64_subsd_rr(m, X64_XMM0, X64_XMM1));
        } else if (i == 2) {
            TRY(x64_mulsd_rr(m, X64_XMM0, X64_XMM1));
        } else {
            TRY(x64_divsd_rr(m, X64_XMM0, X64_XMM1));
        }
        TRY(x64_ret(m));
        TRY(define_func_to_here(m, names[i], start, X64_BIND_GLOBAL));
    }
    size_t start = x64_text_offset(m);
    TRY(x64_cvtsi2sd_r(m, X64_XMM0, X64_RDI, 64));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "i2d", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_cvttsd2si_r(m, 64, X64_RAX, X64_XMM0));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "d2i", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_xor_rr(m, 32, X64_RAX, X64_RAX));
    TRY(x64_ucomisd_rr(m, X64_XMM0, X64_XMM1));
    TRY(x64_setcc_r(m, X64_CC_A, X64_RAX));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "dgt", start, X64_BIND_GLOBAL));
    return X64_OK;
}

static int build_bit_functions(X64Module *m)
{
    size_t start = x64_text_offset(m);
    TRY(x64_mov_rr(m, 64, X64_RAX, X64_RDI));
    TRY(x64_shl_ri(m, 64, X64_RAX, 3));
    TRY(x64_mov_rr(m, 64, X64_RCX, X64_RSI));
    TRY(x64_shr_ri(m, 64, X64_RCX, 2));
    TRY(x64_xor_rr(m, 64, X64_RAX, X64_RCX));
    TRY(x64_mov_rr(m, 64, X64_RDX, X64_RDI));
    TRY(x64_not_r(m, 64, X64_RDX));
    TRY(x64_add_rr(m, 64, X64_RAX, X64_RDX));
    TRY(x64_mov_rr(m, 64, X64_RDX, X64_RSI));
    TRY(x64_neg_r(m, 64, X64_RDX));
    TRY(x64_add_rr(m, 64, X64_RAX, X64_RDX));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "bitmix", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_rr(m, 64, X64_RCX, X64_RSI));
    TRY(x64_mov_rr(m, 64, X64_RAX, X64_RDI));
    TRY(x64_shl_r_cl(m, 64, X64_RAX));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "shl_cl", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_rr(m, 64, X64_RCX, X64_RSI));
    TRY(x64_shr_m_cl(m, 64, x64_mem(X64_RDI, 0)));
    TRY(x64_mov_rm(m, 64, X64_RAX, x64_mem(X64_RDI, 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "mem_shift", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_rm(m, 64, X64_RAX,
                   x64_mem_sib(X64_RDI, X64_RSI, 8u, 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "sum_index", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_rm(m, 64, X64_RAX, x64_mem(X64_RDI, 0)));
    TRY(x64_add_rm(m, 64, X64_RAX, x64_mem(X64_RDI, 8)));
    TRY(x64_add_rm(m, 64, X64_RAX, x64_mem(X64_RDI, 16)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "sum3", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_mi(m, 64, x64_mem(X64_RDI, 0), 0x11223344));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "store_imm", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_add_mr(m, 64, x64_mem(X64_RDI, 0), X64_RSI));
    TRY(x64_mov_rm(m, 64, X64_RAX, x64_mem(X64_RDI, 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "mem_add", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_rr(m, 64, X64_RAX, X64_RDI));
    TRY(x64_cqo(m));
    TRY(x64_mov_ri(m, 64, X64_RCX, 10));
    TRY(x64_idiv_r(m, 64, X64_RCX));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "div10", start, X64_BIND_GLOBAL));

    start = x64_text_offset(m);
    TRY(x64_mov_rr(m, 64, X64_RAX, X64_RDI));
    TRY(x64_cqo(m));
    TRY(x64_idiv_m(m, 64, x64_mem_rip_sym("divisor", 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "div_mem", start, X64_BIND_GLOBAL));
    return X64_OK;
}

static int build_probe(X64Module *m)
{
    size_t start = x64_text_offset(m);
    int probe_label = x64_label_new(m, "probe_local_data");
    if (probe_label < 0) {
        return probe_label;
    }
    TRY(x64_mov_ri(m, 8, X64_R8, 5));
    TRY(x64_mov_ri(m, 16, X64_R11, 0x1234));
    TRY(x64_mov_rm(m, 16, X64_R10, x64_mem(X64_RBP, -2)));
    TRY(x64_mov_mr(m, 32, x64_mem(X64_R9, 4), X64_R12));
    TRY(x64_lea(m, 64, X64_RAX, x64_mem_rip_label(probe_label, 4)));
    TRY(x64_add_rm(m, 16, X64_R9, x64_mem(X64_R10, 2)));
    TRY(x64_sub_rm(m, 8, X64_R8, x64_mem(X64_RDI, 1)));
    TRY(x64_xor_mr(m, 64, x64_mem(X64_R12, 0), X64_R13));
    TRY(x64_and_rm(m, 16, X64_R11, x64_mem(X64_R14, 4)));
    TRY(x64_or_mr(m, 8, x64_mem(X64_R15, 0), X64_RSI));
    TRY(x64_cmp_rm(m, 32, X64_R8, x64_mem(X64_R9, 8)));
    TRY(x64_test_mr(m, 16, x64_mem(X64_R10, 0), X64_R11));
    TRY(x64_imul_r(m, 32, X64_R9));
    TRY(x64_imul_m(m, 64, x64_mem(X64_RBX, 8)));
    TRY(x64_idiv_m(m, 16, x64_mem(X64_RCX, 2)));
    TRY(x64_neg_m(m, 32, x64_mem(X64_RDX, 4)));
    TRY(x64_not_m(m, 16, x64_mem(X64_R12, 6)));
    TRY(x64_shl_ri(m, 32, X64_R8, 0));
    TRY(x64_shr_ri(m, 8, X64_RSI, 1));
    TRY(x64_setcc_m(m, X64_CC_A, x64_mem(X64_RDI, 0)));
    TRY(x64_push_m(m, x64_mem(X64_RSP, 8)));
    TRY(x64_pop_m(m, x64_mem(X64_RSP, 16)));
    TRY(x64_jmp_sym(m, "helper"));
    for (int cc = 0; cc < 16; cc++) {
        int l = x64_label_new(m, NULL);
        if (l < 0) {
            return l;
        }
        TRY(x64_jcc(m, (X64CC)cc, l));
        TRY(x64_label_bind(m, l));
    }
    int jl = x64_label_new(m, "probe_jmp_target");
    if (jl < 0) {
        return jl;
    }
    TRY(x64_jmp(m, jl));
    TRY(x64_label_bind(m, jl));
    TRY(x64_call(m, jl));
    TRY(x64_cvtsi2sd_m(m, X64_XMM9, x64_mem(X64_RBX, 8), 32));
    TRY(x64_cvttsd2si_m(m, 32, X64_R9, x64_mem(X64_R12, 8)));
    TRY(x64_movsd_rm(m, X64_XMM10, x64_mem(X64_R13, 16)));
    TRY(x64_movsd_mr(m, x64_mem(X64_R14, 16), X64_XMM11));
    TRY(x64_addsd_rm(m, X64_XMM12, x64_mem(X64_R15, 8)));
    TRY(x64_subsd_rm(m, X64_XMM13, x64_mem(X64_RBX, 8)));
    TRY(x64_mulsd_rm(m, X64_XMM14, x64_mem(X64_RCX, 8)));
    TRY(x64_divsd_rm(m, X64_XMM15, x64_mem(X64_RDX, 8)));
    TRY(x64_ucomisd_rm(m, X64_XMM8, x64_mem(X64_RSI, 8)));
    TRY(x64_jmp_r(m, X64_R8));
    TRY(x64_call_r(m, X64_R9));
    TRY(x64_jmp_m(m, x64_mem(X64_R10, 0)));
    TRY(x64_call_m(m, x64_mem(X64_R11, 0)));
    TRY(x64_label_bind(m, probe_label));
    TRY(x64_nop(m));
    TRY(x64_cdq(m));
    TRY(x64_cqo(m));
    TRY(x64_syscall(m));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "probe_decode", start, X64_BIND_GLOBAL));
    return X64_OK;
}

static int build_all(X64Module *m)
{
    int64_t greeting_off = 0;
    int64_t dv_off = 0;
    int64_t div_off = 0;
    TRY(build_greeting_data(m, &greeting_off, &dv_off, &div_off));
    (void)greeting_off;
    (void)dv_off;
    (void)div_off;
    TRY(build_helper_and_calls(m));
    TRY(build_int_functions(m));
    TRY(build_data_functions(m));
    TRY(build_sse_functions(m));
    TRY(build_bit_functions(m));
    TRY(build_probe(m));
    return X64_OK;
}

/* ------------------------------------------------------------------ */
/* JIT execution of pure .text via W->X mprotect                      */
/* ------------------------------------------------------------------ */

static int run_jit(void)
{
    X64Module *m = x64_module_new();
    if (m == NULL) {
        fprintf(stderr, "module_new failed\n");
        return 1;
    }
    int l_loop = x64_label_new(m, "Ljit_loop");
    int l_done = x64_label_new(m, "Ljit_done");
    if (l_loop < 0 || l_done < 0) {
        fprintf(stderr, "label_new failed\n");
        x64_module_free(m);
        return 1;
    }
    size_t start = x64_text_offset(m);
    CHECK(x64_xor_rr(m, 32, X64_RAX, X64_RAX));
    CHECK(x64_test_rr(m, 64, X64_RDI, X64_RDI));
    CHECK(x64_jcc(m, X64_CC_LE, l_done));
    CHECK(x64_label_bind(m, l_loop));
    CHECK(x64_lea(m, 64, X64_RDX, x64_mem_sib(X64_RDI, X64_RDI, 1u, 0)));
    CHECK(x64_add_rr(m, 64, X64_RAX, X64_RDX));
    CHECK(x64_sub_ri(m, 64, X64_RDI, 1));
    CHECK(x64_jcc(m, X64_CC_G, l_loop));
    CHECK(x64_label_bind(m, l_done));
    CHECK(x64_add_ri(m, 64, X64_RAX, 3));
    CHECK(x64_ret(m));
    CHECK(define_func_to_here(m, "jitfunc", start, X64_BIND_GLOBAL));
    CHECK(x64_finalize(m));
    size_t len = 0;
    const uint8_t *text = x64_section_data(m, X64_SEC_TEXT, &len);
    if (text == NULL || len == 0u) {
        fprintf(stderr, "empty text\n");
        x64_module_free(m);
        return 1;
    }
    long page = 4096;
    void *mem = mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        perror("mmap");
        x64_module_free(m);
        return 1;
    }
    memcpy(mem, text, len);
    memset((uint8_t *)mem + len, 0xCC, (size_t)page - len);
    if (mprotect(mem, (size_t)page, PROT_READ | PROT_EXEC) != 0) {
        perror("mprotect");
        (void)munmap(mem, (size_t)page);
        x64_module_free(m);
        return 1;
    }
    long (*fn)(long) = NULL;
    if (sizeof fn != sizeof mem) {
        fprintf(stderr, "function pointer size mismatch\n");
        (void)munmap(mem, (size_t)page);
        x64_module_free(m);
        return 1;
    }
    memcpy(&fn, &mem, sizeof fn);
    long got = fn(10);
    (void)munmap(mem, (size_t)page);
    x64_module_free(m);
    if (got != 113) {
        fprintf(stderr, "jit result %ld, expected 113\n", got);
        return 1;
    }
    printf("JIT OK\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Small reloc32 object for .rela.data type inspection                 */
/* ------------------------------------------------------------------ */

static int build_reloc32(X64Module *m)
{
    static const char target[] = "target";
    int64_t toff = x64_add_data(m, X64_SEC_RODATA, target, sizeof target, 1u);
    if (toff < 0) {
        return (int)toff;
    }
    TRY(x64_define_symbol(m, "target", X64_SEC_RODATA, (uint64_t)toff,
                          (uint64_t)sizeof target, X64_SYM_OBJECT,
                          X64_BIND_LOCAL));
    int64_t doff = x64_add_data(m, X64_SEC_DATA, "abcd", 4u, 4u);
    if (doff < 0) {
        return (int)doff;
    }
    int64_t roff = x64_add_data_reloc(m, "target", 5, 4u);
    if (roff < 0) {
        return (int)roff;
    }
    TRY(x64_define_symbol(m, "ptr32", X64_SEC_DATA, (uint64_t)roff, 4u,
                          X64_SYM_OBJECT, X64_BIND_GLOBAL));
    size_t start = x64_text_offset(m);
    TRY(x64_mov_rm(m, 32, X64_RAX,
                   x64_mem_rip_sym("ptr32", 0)));
    TRY(x64_ret(m));
    TRY(define_func_to_here(m, "get_ptr32", start, X64_BIND_GLOBAL));
    return X64_OK;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <mode> [args]\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "selftest") == 0) {
        return run_selftest();
    }
    if (strcmp(argv[1], "jit") == 0) {
        return run_jit();
    }
    if (strcmp(argv[1], "emit-canon") == 0 && argc == 4) {
        X64Module *m = x64_module_new();
        if (m == NULL) {
            return 1;
        }
        int rc = build_canon(m);
        if (rc != X64_OK) {
            fprintf(stderr, "build_canon failed: %d\n", rc);
            x64_module_free(m);
            return 1;
        }
        rc = emit_to_files(m, argv[2], argv[3]);
        x64_module_free(m);
        return rc;
    }
    if (strcmp(argv[1], "emit-all") == 0 && argc == 4) {
        X64Module *m = x64_module_new();
        if (m == NULL) {
            return 1;
        }
        int rc = build_all(m);
        if (rc != X64_OK) {
            fprintf(stderr, "build_all failed: %d\n", rc);
            x64_module_free(m);
            return 1;
        }
        rc = emit_to_files(m, argv[2], argv[3]);
        x64_module_free(m);
        return rc;
    }
    if (strcmp(argv[1], "emit-reloc32") == 0 && argc == 3) {
        X64Module *m = x64_module_new();
        if (m == NULL) {
            return 1;
        }
        int rc = build_reloc32(m);
        if (rc != X64_OK) {
            fprintf(stderr, "build_reloc32 failed: %d\n", rc);
            x64_module_free(m);
            return 1;
        }
        uint8_t *obj = NULL;
        size_t obj_len = 0;
        CHECK(x64_emit_object(m, &obj, &obj_len));
        rc = write_file(argv[2], obj, obj_len);
        x64_free(obj);
        x64_module_free(m);
        return rc;
    }
    fprintf(stderr, "unknown mode or wrong args\n");
    return 2;
}
