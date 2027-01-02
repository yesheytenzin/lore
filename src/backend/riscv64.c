/* riscv64.c — RV64I encoder and fixup/relocation finalizer. */
#include "riscv64.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ELF relocation type numbers from the RISC-V ELF psABI. */
#define R_RISCV_JAL 17u
#define R_RISCV_HI20 26u
#define R_RISCV_LO12_I 27u

typedef struct Buf {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buf;

static void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int buf_reserve(Buf *b, size_t extra) {
    if (extra > (size_t)-1 - b->len) {
        return -1;
    }
    if (b->len + extra <= b->cap) {
        return 0;
    }
    size_t want = b->cap == 0 ? 256u : b->cap;
    while (want < b->len + extra) {
        if (want > (size_t)-1 / 2u) {
            return -1;
        }
        want *= 2u;
    }
    uint8_t *grown = (uint8_t *)realloc(b->data, want);
    if (grown == NULL) {
        return -1;
    }
    b->data = grown;
    b->cap = want;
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

static int buf_u8(Buf *b, uint8_t v) { return buf_append(b, &v, 1u); }

static int buf_u32le(Buf *b, uint32_t v) {
    uint8_t x[4];
    x[0] = (uint8_t)(v & 0xffu);
    x[1] = (uint8_t)((v >> 8) & 0xffu);
    x[2] = (uint8_t)((v >> 16) & 0xffu);
    x[3] = (uint8_t)((v >> 24) & 0xffu);
    return buf_append(b, x, 4u);
}

static int buf_str(Buf *b, const char *s) {
    return buf_append(b, s, strlen(s));
}

typedef enum {
    FIX_LABEL = 0,
    FIX_SYMBOL = 1
} FixTarget;

typedef struct Fix {
    size_t off;
    RvFixKind kind;
    FixTarget target;
    RvLabel label;
    char *symbol;
    int64_t addend;
} Fix;

struct RvCode {
    Buf code;
    Buf asm_text;
    size_t *label_off;
    size_t n_labels;
    size_t cap_labels;
    Fix *fixes;
    size_t n_fixes;
    size_t cap_fixes;
    int failed;
};

RvCode *rv_code_new(void) {
    RvCode *c = (RvCode *)calloc(1, sizeof(*c));
    if (c == NULL) {
        return NULL;
    }
    if (buf_str(&c->asm_text, ".text\n") != 0) {
        rv_code_free(c);
        return NULL;
    }
    return c;
}

void rv_code_free(RvCode *code) {
    if (code == NULL) {
        return;
    }
    buf_free(&code->code);
    buf_free(&code->asm_text);
    free(code->label_off);
    for (size_t i = 0; i < code->n_fixes; i++) {
        free(code->fixes[i].symbol);
    }
    free(code->fixes);
    free(code);
}

static int check_reg(RvReg r) { return (unsigned)r < 32u; }

static int check_imm12(RvReg rd, RvReg rs1, int32_t imm) {
    return check_reg(rd) && check_reg(rs1) && imm >= -2048 && imm <= 2047;
}

static int emit_word(RvCode *c, uint32_t word, const char *fmt, ...) {
    if (c == NULL || c->failed) {
        return RV_ERR_INVALID;
    }
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(line)) {
        c->failed = 1;
        return RV_ERR_TOO_LARGE;
    }
    if (buf_u32le(&c->code, word) != 0 ||
        buf_u8(&c->asm_text, '\t') != 0 ||
        buf_str(&c->asm_text, line) != 0 ||
        buf_u8(&c->asm_text, '\n') != 0) {
        c->failed = 1;
        return RV_ERR_NOMEM;
    }
    return RV_OK;
}

static uint32_t enc_r(unsigned funct7, RvReg rs2, RvReg rs1, unsigned funct3,
                      RvReg rd, unsigned opcode) {
    return ((funct7 & 0x7fu) << 25) | (((uint32_t)rs2 & 0x1fu) << 20) |
           (((uint32_t)rs1 & 0x1fu) << 15) | ((funct3 & 0x7u) << 12) |
           (((uint32_t)rd & 0x1fu) << 7) | (opcode & 0x7fu);
}

static uint32_t enc_i(int32_t imm, RvReg rs1, unsigned funct3, RvReg rd,
                      unsigned opcode) {
    return (((uint32_t)imm & 0xfffu) << 20) |
           (((uint32_t)rs1 & 0x1fu) << 15) | ((funct3 & 0x7u) << 12) |
           (((uint32_t)rd & 0x1fu) << 7) | (opcode & 0x7fu);
}

static uint32_t enc_s(int32_t imm, RvReg rs2, RvReg rs1, unsigned funct3,
                      unsigned opcode) {
    uint32_t u = (uint32_t)imm & 0xfffu;
    return ((u & 0xfe0u) << 20) | (((uint32_t)rs2 & 0x1fu) << 20) |
           (((uint32_t)rs1 & 0x1fu) << 15) | ((funct3 & 0x7u) << 12) |
           ((u & 0x1fu) << 7) | (opcode & 0x7fu);
}

static uint32_t enc_u(uint32_t imm20, RvReg rd, unsigned opcode) {
    return ((imm20 & 0xfffffu) << 12) | (((uint32_t)rd & 0x1fu) << 7) |
           (opcode & 0x7fu);
}

static uint32_t enc_b(unsigned funct3, RvReg rs1, RvReg rs2) {
    return (((uint32_t)rs2 & 0x1fu) << 20) | (((uint32_t)rs1 & 0x1fu) << 15) |
           ((funct3 & 0x7u) << 12) | 0x63u;
}

static uint32_t enc_j(RvReg rd) {
    return (((uint32_t)rd & 0x1fu) << 7) | 0x6fu;
}

static int add_fix(RvCode *c, size_t off, RvFixKind kind, FixTarget target,
                   RvLabel label, const char *symbol, int64_t addend) {
    if (c->n_fixes == c->cap_fixes) {
        size_t nc = c->cap_fixes == 0 ? 16u : c->cap_fixes * 2u;
        Fix *grown = (Fix *)realloc(c->fixes, nc * sizeof(Fix));
        if (grown == NULL) {
            c->failed = 1;
            return RV_ERR_NOMEM;
        }
        c->fixes = grown;
        c->cap_fixes = nc;
    }
    Fix *f = &c->fixes[c->n_fixes];
    memset(f, 0, sizeof(*f));
    f->off = off;
    f->kind = kind;
    f->target = target;
    f->label = label;
    f->addend = addend;
    if (target == FIX_SYMBOL) {
        size_t n = strlen(symbol) + 1u;
        f->symbol = (char *)malloc(n);
        if (f->symbol == NULL) {
            c->failed = 1;
            return RV_ERR_NOMEM;
        }
        memcpy(f->symbol, symbol, n);
    }
    c->n_fixes++;
    return RV_OK;
}

int rv_label_new(RvCode *code, RvLabel *out_label) {
    if (code == NULL || out_label == NULL) {
        return RV_ERR_INVALID;
    }
    if (code->n_labels == code->cap_labels) {
        size_t nc = code->cap_labels == 0 ? 16u : code->cap_labels * 2u;
        size_t *grown = (size_t *)realloc(code->label_off, nc * sizeof(size_t));
        if (grown == NULL) {
            code->failed = 1;
            return RV_ERR_NOMEM;
        }
        code->label_off = grown;
        code->cap_labels = nc;
    }
    code->label_off[code->n_labels] = SIZE_MAX;
    *out_label = (RvLabel)code->n_labels;
    code->n_labels++;
    return RV_OK;
}

int rv_label_bind(RvCode *code, RvLabel label) {
    if (code == NULL || label >= code->n_labels ||
        code->label_off[label] != SIZE_MAX) {
        return RV_ERR_BAD_LABEL;
    }
    code->label_off[label] = code->code.len;
    char line[64];
    int n = snprintf(line, sizeof(line), ".L%u:\n", (unsigned)label);
    if (n < 0 || (size_t)n >= sizeof(line) ||
        buf_str(&code->asm_text, line) != 0) {
        code->failed = 1;
        return RV_ERR_NOMEM;
    }
    return RV_OK;
}

size_t rv_code_size(const RvCode *code) {
    return code != NULL ? code->code.len : 0u;
}

const uint8_t *rv_code_data(const RvCode *code) {
    return code != NULL ? code->code.data : NULL;
}

const char *rv_code_asm(const RvCode *code) {
    if (code == NULL || code->asm_text.data == NULL) {
        return "";
    }
    return (const char *)code->asm_text.data;
}

int rv_asm_symbol(RvCode *code, const char *symbol) {
    if (code == NULL || symbol == NULL || symbol[0] == '\0') {
        return RV_ERR_INVALID;
    }
    if (buf_str(&code->asm_text, symbol) != 0 ||
        buf_str(&code->asm_text, ":\n") != 0) {
        code->failed = 1;
        return RV_ERR_NOMEM;
    }
    return RV_OK;
}

int rv_addi(RvCode *c, RvReg rd, RvReg rs1, int32_t imm) {
    if (!check_imm12(rd, rs1, imm)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(imm, rs1, 0u, rd, 0x13u), "addi x%u, x%u, %d",
                     (unsigned)rd, (unsigned)rs1, imm);
}

int rv_addiw(RvCode *c, RvReg rd, RvReg rs1, int32_t imm) {
    if (!check_imm12(rd, rs1, imm)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(imm, rs1, 0u, rd, 0x1bu), "addiw x%u, x%u, %d",
                     (unsigned)rd, (unsigned)rs1, imm);
}

int rv_slti(RvCode *c, RvReg rd, RvReg rs1, int32_t imm) {
    if (!check_imm12(rd, rs1, imm)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(imm, rs1, 2u, rd, 0x13u), "slti x%u, x%u, %d",
                     (unsigned)rd, (unsigned)rs1, imm);
}

int rv_sltiu(RvCode *c, RvReg rd, RvReg rs1, int32_t imm) {
    if (!check_imm12(rd, rs1, imm)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(imm, rs1, 3u, rd, 0x13u),
                     "sltiu x%u, x%u, %d", (unsigned)rd, (unsigned)rs1,
                     imm);
}

int rv_xori(RvCode *c, RvReg rd, RvReg rs1, int32_t imm) {
    if (!check_imm12(rd, rs1, imm)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(imm, rs1, 4u, rd, 0x13u), "xori x%u, x%u, %d",
                     (unsigned)rd, (unsigned)rs1, imm);
}

int rv_ori(RvCode *c, RvReg rd, RvReg rs1, int32_t imm) {
    if (!check_imm12(rd, rs1, imm)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(imm, rs1, 6u, rd, 0x13u), "ori x%u, x%u, %d",
                     (unsigned)rd, (unsigned)rs1, imm);
}

int rv_andi(RvCode *c, RvReg rd, RvReg rs1, int32_t imm) {
    if (!check_imm12(rd, rs1, imm)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(imm, rs1, 7u, rd, 0x13u), "andi x%u, x%u, %d",
                     (unsigned)rd, (unsigned)rs1, imm);
}

int rv_slli(RvCode *c, RvReg rd, RvReg rs1, unsigned shamt) {
    if (!check_reg(rd) || !check_reg(rs1) || shamt > 63u)
        return RV_ERR_INVALID;
    return emit_word(c, enc_i((int32_t)shamt, rs1, 1u, rd, 0x13u),
                     "slli x%u, x%u, %u", (unsigned)rd, (unsigned)rs1,
                     shamt);
}

int rv_srli(RvCode *c, RvReg rd, RvReg rs1, unsigned shamt) {
    if (!check_reg(rd) || !check_reg(rs1) || shamt > 63u)
        return RV_ERR_INVALID;
    return emit_word(c, enc_i((int32_t)shamt, rs1, 5u, rd, 0x13u),
                     "srli x%u, x%u, %u", (unsigned)rd, (unsigned)rs1,
                     shamt);
}

int rv_srai(RvCode *c, RvReg rd, RvReg rs1, unsigned shamt) {
    if (!check_reg(rd) || !check_reg(rs1) || shamt > 63u)
        return RV_ERR_INVALID;
    return emit_word(c, enc_i((int32_t)(0x400u | shamt), rs1, 5u, rd, 0x13u),
                     "srai x%u, x%u, %u", (unsigned)rd, (unsigned)rs1,
                     shamt);
}

static int emit_r(RvCode *c, const char *mn, uint32_t funct7, unsigned funct3,
                  RvReg rd, RvReg rs1, RvReg rs2) {
    if (!check_reg(rd) || !check_reg(rs1) || !check_reg(rs2))
        return RV_ERR_INVALID;
    return emit_word(c, enc_r(funct7, rs2, rs1, funct3, rd, 0x33u),
                     "%s x%u, x%u, x%u", mn, (unsigned)rd, (unsigned)rs1,
                     (unsigned)rs2);
}

int rv_add(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "add", 0u, 0u, rd, rs1, rs2);
}
int rv_sub(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "sub", 0x20u, 0u, rd, rs1, rs2);
}
int rv_sll(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "sll", 0u, 1u, rd, rs1, rs2);
}
int rv_slt(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "slt", 0u, 2u, rd, rs1, rs2);
}
int rv_sltu(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "sltu", 0u, 3u, rd, rs1, rs2);
}
int rv_xor(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "xor", 0u, 4u, rd, rs1, rs2);
}
int rv_srl(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "srl", 0u, 5u, rd, rs1, rs2);
}
int rv_sra(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "sra", 0x20u, 5u, rd, rs1, rs2);
}
int rv_or(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "or", 0u, 6u, rd, rs1, rs2);
}
int rv_and(RvCode *c, RvReg rd, RvReg rs1, RvReg rs2) {
    return emit_r(c, "and", 0u, 7u, rd, rs1, rs2);
}

static int emit_load(RvCode *c, const char *mn, unsigned funct3, RvReg rd,
                     RvReg rs1, int32_t off) {
    if (!check_imm12(rd, rs1, off)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(off, rs1, funct3, rd, 0x03u),
                     "%s x%u, %d(x%u)", mn, (unsigned)rd, off,
                     (unsigned)rs1);
}

int rv_lb(RvCode *c, RvReg rd, RvReg rs1, int32_t off) {
    return emit_load(c, "lb", 0u, rd, rs1, off);
}
int rv_lbu(RvCode *c, RvReg rd, RvReg rs1, int32_t off) {
    return emit_load(c, "lbu", 4u, rd, rs1, off);
}
int rv_lh(RvCode *c, RvReg rd, RvReg rs1, int32_t off) {
    return emit_load(c, "lh", 1u, rd, rs1, off);
}
int rv_lhu(RvCode *c, RvReg rd, RvReg rs1, int32_t off) {
    return emit_load(c, "lhu", 5u, rd, rs1, off);
}
int rv_lw(RvCode *c, RvReg rd, RvReg rs1, int32_t off) {
    return emit_load(c, "lw", 2u, rd, rs1, off);
}
int rv_lwu(RvCode *c, RvReg rd, RvReg rs1, int32_t off) {
    return emit_load(c, "lwu", 6u, rd, rs1, off);
}
int rv_ld(RvCode *c, RvReg rd, RvReg rs1, int32_t off) {
    return emit_load(c, "ld", 3u, rd, rs1, off);
}

static int emit_store(RvCode *c, const char *mn, unsigned funct3, RvReg rs2,
                      RvReg rs1, int32_t off) {
    if (!check_reg(rs2) || !check_reg(rs1) || off < -2048 || off > 2047)
        return RV_ERR_INVALID;
    return emit_word(c, enc_s(off, rs2, rs1, funct3, 0x23u),
                     "%s x%u, %d(x%u)", mn, (unsigned)rs2, off,
                     (unsigned)rs1);
}

int rv_sb(RvCode *c, RvReg rs2, RvReg rs1, int32_t off) {
    return emit_store(c, "sb", 0u, rs2, rs1, off);
}
int rv_sh(RvCode *c, RvReg rs2, RvReg rs1, int32_t off) {
    return emit_store(c, "sh", 1u, rs2, rs1, off);
}
int rv_sw(RvCode *c, RvReg rs2, RvReg rs1, int32_t off) {
    return emit_store(c, "sw", 2u, rs2, rs1, off);
}
int rv_sd(RvCode *c, RvReg rs2, RvReg rs1, int32_t off) {
    return emit_store(c, "sd", 3u, rs2, rs1, off);
}

static int check_freg(unsigned r) { return r < 32u; }

static int emit_fp_rr(RvCode *c, const char *mn, uint32_t funct7,
                      unsigned funct3, unsigned fd, RvReg rd, unsigned fs1,
                      unsigned fs2, const char *rmn) {
    if (!check_reg(rd) || !check_freg(fs1) || !check_freg(fs2) ||
        (!check_freg(fd) && rmn == NULL))
        return RV_ERR_INVALID;
    uint32_t dst = rmn != NULL ? (uint32_t)rd : (uint32_t)fd;
    uint32_t word = ((funct7 & 0x7fu) << 25) |
                    ((uint32_t)(fs2 & 0x1fu) << 20) |
                    ((uint32_t)(fs1 & 0x1fu) << 15) |
                    ((funct3 & 0x7u) << 12) |
                    ((dst & 0x1fu) << 7) | 0x53u;
    if (rmn != NULL) {
        return emit_word(c, word, "%s x%u, f%u, f%u", rmn, (unsigned)rd,
                         fs1, fs2);
    }
    return emit_word(c, word, "%s f%u, f%u, f%u", mn, fd, fs1, fs2);
}

int rv_fld(RvCode *c, unsigned fd, RvReg rs1, int32_t off) {
    if (!check_freg(fd) || !check_reg(rs1) || off < -2048 || off > 2047)
        return RV_ERR_INVALID;
    return emit_word(c, enc_i(off, rs1, 3u, (RvReg)fd, 0x07u),
                     "fld f%u, %d(x%u)", fd, off, (unsigned)rs1);
}
int rv_fsd(RvCode *c, unsigned fs, RvReg rs1, int32_t off) {
    if (!check_freg(fs) || !check_reg(rs1) || off < -2048 || off > 2047)
        return RV_ERR_INVALID;
    return emit_word(c, enc_s(off, (RvReg)fs, rs1, 3u, 0x27u),
                     "fsd f%u, %d(x%u)", fs, off, (unsigned)rs1);
}
int rv_fadd_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "fadd.d", 0x01u, 0u, fd, 0, fs1, fs2, NULL);
}
int rv_fsub_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "fsub.d", 0x05u, 0u, fd, 0, fs1, fs2, NULL);
}
int rv_fmul_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "fmul.d", 0x09u, 0u, fd, 0, fs1, fs2, NULL);
}
int rv_fdiv_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "fdiv.d", 0x0du, 0u, fd, 0, fs1, fs2, NULL);
}
int rv_fsgnj_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "fsgnj.d", 0x11u, 0u, fd, 0, fs1, fs2, NULL);
}
int rv_fsgnjn_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "fsgnjn.d", 0x11u, 1u, fd, 0, fs1, fs2, NULL);
}
int rv_fsgnjx_d(RvCode *c, unsigned fd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "fsgnjx.d", 0x11u, 2u, fd, 0, fs1, fs2, NULL);
}
int rv_feq_d(RvCode *c, RvReg rd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "", 0x51u, 2u, 0u, rd, fs1, fs2, "feq.d");
}
int rv_flt_d(RvCode *c, RvReg rd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "", 0x51u, 1u, 0u, rd, fs1, fs2, "flt.d");
}
int rv_fle_d(RvCode *c, RvReg rd, unsigned fs1, unsigned fs2) {
    return emit_fp_rr(c, "", 0x51u, 0u, 0u, rd, fs1, fs2, "fle.d");
}
static int emit_fp_cvt_f_i(RvCode *c, const char *mn, uint32_t funct7,
                           unsigned rs2, unsigned fd, RvReg rs1) {
    if (!check_freg(fd) || !check_reg(rs1)) return RV_ERR_INVALID;
    uint32_t word = ((funct7 & 0x7fu) << 25) |
                    ((rs2 & 0x1fu) << 20) |
                    ((uint32_t)rs1 << 15) | ((uint32_t)fd << 7) | 0x53u;
    return emit_word(c, word, "%s f%u, x%u", mn, fd, (unsigned)rs1);
}
static int emit_fp_cvt_i_f(RvCode *c, const char *mn, uint32_t funct7,
                           unsigned rs2, RvReg rd, unsigned fs1,
                           unsigned rm) {
    if (!check_reg(rd) || !check_freg(fs1)) return RV_ERR_INVALID;
    uint32_t word = ((funct7 & 0x7fu) << 25) |
                    ((rs2 & 0x1fu) << 20) |
                    ((fs1 & 0x1fu) << 15) |
                    ((rm & 0x7u) << 12) |
                    ((uint32_t)rd << 7) | 0x53u;
    return emit_word(c, word, "%s x%u, f%u", mn, (unsigned)rd, fs1);
}
int rv_fcvt_d_w(RvCode *c, unsigned fd, RvReg rs1) {
    return emit_fp_cvt_f_i(c, "fcvt.d.w", 0x69u, 0u, fd, rs1);
}
int rv_fcvt_d_wu(RvCode *c, unsigned fd, RvReg rs1) {
    return emit_fp_cvt_f_i(c, "fcvt.d.wu", 0x69u, 1u, fd, rs1);
}
int rv_fcvt_d_l(RvCode *c, unsigned fd, RvReg rs1) {
    return emit_fp_cvt_f_i(c, "fcvt.d.l", 0x69u, 2u, fd, rs1);
}
int rv_fcvt_d_lu(RvCode *c, unsigned fd, RvReg rs1) {
    return emit_fp_cvt_f_i(c, "fcvt.d.lu", 0x69u, 3u, fd, rs1);
}
int rv_fcvt_w_d(RvCode *c, RvReg rd, unsigned fs1) {
    return emit_fp_cvt_i_f(c, "fcvt.w.d", 0x61u, 0u, rd, fs1, 1u);
}
int rv_fcvt_wu_d(RvCode *c, RvReg rd, unsigned fs1) {
    return emit_fp_cvt_i_f(c, "fcvt.wu.d", 0x61u, 1u, rd, fs1, 1u);
}
int rv_fcvt_l_d(RvCode *c, RvReg rd, unsigned fs1) {
    return emit_fp_cvt_i_f(c, "fcvt.l.d", 0x61u, 2u, rd, fs1, 1u);
}
int rv_fcvt_lu_d(RvCode *c, RvReg rd, unsigned fs1) {
    return emit_fp_cvt_i_f(c, "fcvt.lu.d", 0x61u, 3u, rd, fs1, 1u);
}
int rv_fcvt_s_d(RvCode *c, unsigned fd, unsigned fs1) {
    if (!check_freg(fd) || !check_freg(fs1)) return RV_ERR_INVALID;
    uint32_t word = (0x20u << 25) | (1u << 20) |
                    ((fs1 & 0x1fu) << 15) | ((fd & 0x1fu) << 7) | 0x53u;
    return emit_word(c, word, "fcvt.s.d f%u, f%u", fd, fs1);
}
int rv_fcvt_d_s(RvCode *c, unsigned fd, unsigned fs1) {
    if (!check_freg(fd) || !check_freg(fs1)) return RV_ERR_INVALID;
    uint32_t word = (0x21u << 25) |
                    ((fs1 & 0x1fu) << 15) | ((fd & 0x1fu) << 7) | 0x53u;
    return emit_word(c, word, "fcvt.d.s f%u, f%u", fd, fs1);
}
int rv_fmv_x_d(RvCode *c, RvReg rd, unsigned fs1) {
    if (!check_reg(rd) || !check_freg(fs1)) return RV_ERR_INVALID;
    uint32_t word = (0x71u << 25) | ((fs1 & 0x1fu) << 15) |
                    ((uint32_t)rd << 7) | 0x53u;
    return emit_word(c, word, "fmv.x.d x%u, f%u", (unsigned)rd, fs1);
}
int rv_fmv_d_x(RvCode *c, unsigned fd, RvReg rs1) {
    if (!check_freg(fd) || !check_reg(rs1)) return RV_ERR_INVALID;
    uint32_t word = (0x79u << 25) | ((uint32_t)rs1 << 15) |
                    ((fd & 0x1fu) << 7) | 0x53u;
    return emit_word(c, word, "fmv.d.x f%u, x%u", fd, (unsigned)rs1);
}

static int emit_branch(RvCode *c, const char *mn, unsigned funct3,
                       RvReg rs1, RvReg rs2, RvLabel target) {
    if (!check_reg(rs1) || !check_reg(rs2) || target >= c->n_labels) {
        return RV_ERR_BAD_LABEL;
    }
    if (c->failed) return RV_ERR_INVALID;
    if (emit_word(c, enc_b(funct3, rs1, rs2), "%s x%u, x%u, .L%u", mn,
                  (unsigned)rs1, (unsigned)rs2, (unsigned)target) != RV_OK)
        return RV_ERR_NOMEM;
    return add_fix(c, c->code.len - 4u, RV_FIX_B, FIX_LABEL, target, NULL, 0);
}

int rv_beq(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target) {
    return emit_branch(c, "beq", 0u, rs1, rs2, target);
}
int rv_bne(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target) {
    return emit_branch(c, "bne", 1u, rs1, rs2, target);
}
int rv_blt(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target) {
    return emit_branch(c, "blt", 4u, rs1, rs2, target);
}
int rv_bge(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target) {
    return emit_branch(c, "bge", 5u, rs1, rs2, target);
}
int rv_bltu(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target) {
    return emit_branch(c, "bltu", 6u, rs1, rs2, target);
}
int rv_bgeu(RvCode *c, RvReg rs1, RvReg rs2, RvLabel target) {
    return emit_branch(c, "bgeu", 7u, rs1, rs2, target);
}

int rv_jal(RvCode *c, RvReg rd, RvLabel target) {
    if (!check_reg(rd) || target >= c->n_labels) {
        return RV_ERR_BAD_LABEL;
    }
    if (c->failed) return RV_ERR_INVALID;
    if (emit_word(c, enc_j(rd), "jal x%u, .L%u", (unsigned)rd,
                  (unsigned)target) != RV_OK)
        return RV_ERR_NOMEM;
    return add_fix(c, c->code.len - 4u, RV_FIX_J, FIX_LABEL, target, NULL, 0);
}

int rv_jalr(RvCode *c, RvReg rd, RvReg rs1, int32_t imm) {
    if (!check_imm12(rd, rs1, imm)) return RV_ERR_INVALID;
    return emit_word(c, enc_i(imm, rs1, 0u, rd, 0x67u),
                     "jalr x%u, %d(x%u)", (unsigned)rd, imm, (unsigned)rs1);
}

int rv_ecall(RvCode *c) {
    return emit_word(c, 0x00000073u, "ecall");
}

int rv_ebreak(RvCode *c) {
    return emit_word(c, 0x00100073u, "ebreak");
}

int rv_jal_symbol(RvCode *c, RvReg rd, const char *symbol, int64_t addend) {
    if (!check_reg(rd) || symbol == NULL || symbol[0] == '\0' || c->failed)
        return RV_ERR_INVALID;
    if (addend == 0) {
        if (emit_word(c, enc_j(rd), "jal x%u, %s", (unsigned)rd, symbol) !=
            RV_OK)
            return RV_ERR_NOMEM;
    } else {
        if (emit_word(c, enc_j(rd), "jal x%u, %s%+lld", (unsigned)rd, symbol,
                      (long long)addend) != RV_OK)
            return RV_ERR_NOMEM;
    }
    return add_fix(c, c->code.len - 4u, RV_FIX_J, FIX_SYMBOL, RV_NO_LABEL,
                   symbol, addend);
}

int rv_lui_symbol(RvCode *c, RvReg rd, const char *symbol) {
    if (!check_reg(rd) || symbol == NULL || symbol[0] == '\0' || c->failed)
        return RV_ERR_INVALID;
    if (emit_word(c, enc_u(0u, rd, 0x37u), "lui x%u, %%hi(%s)",
                  (unsigned)rd, symbol) != RV_OK)
        return RV_ERR_NOMEM;
    return add_fix(c, c->code.len - 4u, RV_FIX_HI20, FIX_SYMBOL, RV_NO_LABEL,
                   symbol, 0);
}

int rv_addi_symbol(RvCode *c, RvReg rd, RvReg rs1, const char *symbol) {
    if (!check_reg(rd) || !check_reg(rs1) || symbol == NULL ||
        symbol[0] == '\0' || c->failed)
        return RV_ERR_INVALID;
    if (emit_word(c, enc_i(0, rs1, 0u, rd, 0x13u), "addi x%u, x%u, %%lo(%s)",
                  (unsigned)rd, (unsigned)rs1, symbol) != RV_OK)
        return RV_ERR_NOMEM;
    return add_fix(c, c->code.len - 4u, RV_FIX_LO12_I, FIX_SYMBOL,
                   RV_NO_LABEL, symbol, 0);
}

int rv_mv(RvCode *c, RvReg rd, RvReg rs) {
    return rv_addi(c, rd, rs, 0);
}

int rv_nop(RvCode *c) { return rv_addi(c, RV_X0, RV_X0, 0); }

int rv_ret(RvCode *c) { return rv_jalr(c, RV_X0, RV_RA, 0); }

int rv_li(RvCode *c, RvReg rd, uint64_t value) {
    if (!check_reg(rd) || c == NULL || c->failed) {
        return RV_ERR_INVALID;
    }
    int64_t sv = (int64_t)value;
    if (sv >= -2048 && sv <= 2047) {
        return rv_addi(c, rd, RV_ZERO, (int32_t)sv);
    }
    /* Build from six chunks: top 9 bits then five 11-bit chunks.  Every addi
     * immediate is in [0, 2047] so no sign-extension surprises arise. */
    uint64_t top = (value >> 55) & 0x1ffu;
    int rc = rv_addi(c, rd, RV_ZERO, (int32_t)top);
    if (rc != RV_OK) return rc;
    for (int i = 4; i >= 0; i--) {
        unsigned shift = (unsigned)(i * 11);
        uint64_t chunk = (value >> shift) & 0x7ffu;
        rc = rv_slli(c, rd, rd, 11u);
        if (rc != RV_OK) return rc;
        if (chunk != 0u) {
            rc = rv_addi(c, rd, rd, (int32_t)chunk);
            if (rc != RV_OK) return rc;
        }
    }
    return RV_OK;
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint32_t get_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void set_err(char *err, size_t cap, const char *msg) {
    if (err != NULL && cap > 0) {
        (void)snprintf(err, cap, "%s", msg);
    }
}

static int patch_b(uint32_t *word, int64_t rel, char *err, size_t cap) {
    if ((rel & 1) != 0 || rel < -4096 || rel > 4094) {
        set_err(err, cap, "conditional branch target out of range");
        return RV_ERR_RANGE;
    }
    uint32_t imm = ((uint32_t)((rel >> 12) & 1) << 31) |
                   ((uint32_t)((rel >> 5) & 0x3f) << 25) |
                   ((uint32_t)((rel >> 1) & 0xf) << 8) |
                   ((uint32_t)((rel >> 11) & 1) << 7);
    *word = (*word & ~0xfe000f80u) | imm;
    return RV_OK;
}

static int patch_j(uint32_t *word, int64_t rel, char *err, size_t cap) {
    if ((rel & 1) != 0 || rel < -1048576 || rel > 1048574) {
        set_err(err, cap, "jal target out of range");
        return RV_ERR_RANGE;
    }
    uint32_t imm = ((uint32_t)((rel >> 20) & 1) << 31) |
                   ((uint32_t)((rel >> 1) & 0x3ff) << 21) |
                   ((uint32_t)((rel >> 11) & 1) << 20) |
                   ((uint32_t)((rel >> 12) & 0xff) << 12);
    *word = (*word & 0x00000fffu) | imm;
    return RV_OK;
}

static const RvSymVal *find_sym(const RvSymVal *syms, size_t n,
                                const char *name) {
    for (size_t i = 0; i < n; i++) {
        if (syms[i].name != NULL && strcmp(syms[i].name, name) == 0) {
            return &syms[i];
        }
    }
    return NULL;
}

static int add_reloc(RvReloc **list, size_t *n, size_t *cap, uint32_t type,
                     uint32_t offset, const char *symbol, int64_t addend) {
    if (*n == *cap) {
        size_t nc = *cap == 0 ? 16u : *cap * 2u;
        RvReloc *grown = (RvReloc *)realloc(*list, nc * sizeof(RvReloc));
        if (grown == NULL) return RV_ERR_NOMEM;
        *list = grown;
        *cap = nc;
    }
    char *copy = (char *)malloc(strlen(symbol) + 1u);
    if (copy == NULL) return RV_ERR_NOMEM;
    memcpy(copy, symbol, strlen(symbol) + 1u);
    RvReloc *r = &(*list)[(*n)++];
    r->type = type;
    r->offset = offset;
    r->symbol = copy;
    r->addend = addend;
    return RV_OK;
}

void rv_relocs_free(RvReloc *relocs, size_t n) {
    if (relocs == NULL) return;
    for (size_t i = 0; i < n; i++) free(relocs[i].symbol);
    free(relocs);
}

int rv_code_finalize(const RvCode *code, uint64_t code_vaddr,
                     const RvSymVal *syms, size_t n_syms, int for_object,
                     uint8_t **out_bytes, size_t *out_len,
                     RvReloc **out_relocs, size_t *out_nrelocs,
                     char *errbuf, size_t errcap) {
    if (code == NULL || out_bytes == NULL || out_len == NULL ||
        out_relocs == NULL || out_nrelocs == NULL) {
        return RV_ERR_INVALID;
    }
    *out_bytes = NULL;
    *out_len = 0;
    *out_relocs = NULL;
    *out_nrelocs = 0;
    if (code->failed) {
        set_err(errbuf, errcap, "code buffer is in a failed state");
        return RV_ERR_INVALID;
    }
    if ((code->code.len % 4u) != 0u) {
        set_err(errbuf, errcap, "code length is not a multiple of four");
        return RV_ERR_INVALID;
    }
    uint8_t *buf = (uint8_t *)malloc(code->code.len == 0 ? 1u
                                                          : code->code.len);
    if (buf == NULL) {
        set_err(errbuf, errcap, "out of memory");
        return RV_ERR_NOMEM;
    }
    if (code->code.len > 0) memcpy(buf, code->code.data, code->code.len);
    RvReloc *relocs = NULL;
    size_t nrel = 0, relcap = 0;
    for (size_t i = 0; i < code->n_fixes; i++) {
        const Fix *f = &code->fixes[i];
        if (f->off + 4u > code->code.len) {
            set_err(errbuf, errcap, "fixup offset outside code");
            free(buf);
            rv_relocs_free(relocs, nrel);
            return RV_ERR_INVALID;
        }
        uint32_t w = get_u32(buf + f->off);
        if (f->target == FIX_LABEL) {
            if (f->label >= code->n_labels ||
                code->label_off[f->label] == SIZE_MAX) {
                set_err(errbuf, errcap, "jump/branch to unbound label");
                free(buf);
                rv_relocs_free(relocs, nrel);
                return RV_ERR_UNBOUND_LABEL;
            }
            int64_t target = (int64_t)code->label_off[f->label];
            int64_t rel = target - (int64_t)f->off;
            int rc = f->kind == RV_FIX_B ? patch_b(&w, rel, errbuf, errcap)
                                         : patch_j(&w, rel, errbuf, errcap);
            if (rc != RV_OK) {
                free(buf);
                rv_relocs_free(relocs, nrel);
                return rc;
            }
            put_u32(buf + f->off, w);
            continue;
        }
        if (for_object) {
            uint32_t type;
            if (f->kind == RV_FIX_J) type = R_RISCV_JAL;
            else if (f->kind == RV_FIX_HI20) type = R_RISCV_HI20;
            else type = R_RISCV_LO12_I;
            int rc = add_reloc(&relocs, &nrel, &relcap, type,
                               (uint32_t)f->off, f->symbol, f->addend);
            if (rc != RV_OK) {
                set_err(errbuf, errcap, "out of memory emitting relocation");
                free(buf);
                rv_relocs_free(relocs, nrel);
                return rc;
            }
            continue;
        }
        const RvSymVal *sv = find_sym(syms, n_syms, f->symbol);
        if (sv == NULL) {
            set_err(errbuf, errcap, "reference to undefined symbol");
            free(buf);
            rv_relocs_free(relocs, nrel);
            return RV_ERR_BAD_SYMBOL;
        }
        uint64_t value = sv->value + (uint64_t)f->addend;
        int rc;
        switch (f->kind) {
            case RV_FIX_J: {
                int64_t rel = (int64_t)value -
                              (int64_t)(code_vaddr + (uint64_t)f->off);
                rc = patch_j(&w, rel, errbuf, errcap);
                if (rc == RV_OK) put_u32(buf + f->off, w);
                break;
            }
            case RV_FIX_HI20: {
                if (value > 0x7fffffffu) {
                    set_err(errbuf, errcap,
                            "absolute symbol address exceeds 32-bit signed range");
                    rc = RV_ERR_RANGE;
                    break;
                }
                uint64_t rounded = value + 0x800u;
                uint64_t hi = (rounded >> 12) & 0xfffffu;
                put_u32(buf + f->off, (w & 0x00000fffu) |
                                          ((uint32_t)hi << 12));
                rc = RV_OK;
                break;
            }
            case RV_FIX_LO12_I: {
                uint32_t lo = (uint32_t)(value & 0xfffu);
                put_u32(buf + f->off, (w & 0x000fffffu) | (lo << 20));
                rc = RV_OK;
                break;
            }
            default:
                set_err(errbuf, errcap, "unknown fixup kind");
                rc = RV_ERR_INVALID;
                break;
        }
        if (rc != RV_OK) {
            free(buf);
            rv_relocs_free(relocs, nrel);
            return rc;
        }
    }
    *out_bytes = buf;
    *out_len = code->code.len;
    *out_relocs = relocs;
    *out_nrelocs = nrel;
    return RV_OK;
}
